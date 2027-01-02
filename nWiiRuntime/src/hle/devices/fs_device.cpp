#include "runtime/devices.h"
#include "runtime/config.h"
#include <iostream>
#include <vector>
#include <string>
#include <cstring>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <utility>

namespace nwii::runtime::devices {

struct VNandFile {
    std::string path;
    std::vector<uint8_t> data;
    bool persistent = false;
};

static std::vector<VNandFile> g_vnand_files;
static bool g_vnand_init = false;

static std::vector<uint8_t> make_sysconf() {
    std::vector<uint8_t> sc(0x4000, 0xFF);
    sc[0]='S'; sc[1]='C'; sc[2]='v'; sc[3]='1'; sc[4]='5';
    sc[5] = 1;
    sc[6] = 0; sc[7] = 1;
    uint8_t key[] = "IPL.AR";
    uint8_t val[] = { 0, 4, 'N','T','S','C' };
    int off = 8;
    sc[off++] = 0x02;
    sc[off++] = (uint8_t)(sizeof(key)-1);
    for (auto c : key) if(c) sc[off++] = c;
    for (auto b : val) sc[off++] = b;
    return sc;
}

static std::vector<uint8_t> make_setting_txt() {
    const char* txt =
        "AREA=USA\r\n"
        "MODEL=RVL-001\r\n"
        "DVD=0\r\n"
        "MPCH=0x7FFE\r\n"
        "CODE=0\r\n"
        "SERNO=123456789\r\n"
        "VIDEO=NTSC\r\n"
        "GAME=US\r\n";
    return std::vector<uint8_t>(txt, txt + strlen(txt));
}

static void vnand_init() {
    if (g_vnand_init) return;
    g_vnand_init = true;
    g_vnand_files.push_back({"/shared2/sys/SYSCONF", make_sysconf()});
    g_vnand_files.push_back({"/title/00000001/00000002/data/setting.txt", make_setting_txt()});
    g_vnand_files.push_back({"/title/00000001/00000002/data/play_rec.dat", std::vector<uint8_t>(0x20, 0)});
    g_vnand_files.push_back({"/shared2/test2/dvderror.dat", std::vector<uint8_t>(4, 0)});
}

static constexpr int VNAND_FD_BASE = 20;
static constexpr int VNAND_FD_MAX  = 8;
struct VNandHandle { int file_idx = -1; uint32_t pos = 0; bool open = false; };
static VNandHandle g_vnand_handles[VNAND_FD_MAX];

namespace fs = std::filesystem;

// Keep game saves beside the extracted game data, outside the source and build trees.
static fs::path nand_root() {
#ifdef _WIN32
    if (const wchar_t* specified = _wgetenv(L"NWII_NAND_DIR")) { // folder names in any language
#else
    if (const char* specified = std::getenv("NWII_NAND_DIR")) {
#endif
        if (*specified) return fs::path(specified);
    }
    fs::path game_dir(Config::get().game_dir);
    if (!game_dir.empty()) return game_dir.parent_path() / "save-data";
    return fs::current_path() / "save-data";
}

static bool valid_nand_path(const std::string& path) {
    if (path.size() < 2 || path.size() >= 64 || path.front() != '/' ||
        path.rfind("/dev/", 0) == 0) return false;
    size_t begin = 1;
    while (begin < path.size()) {
        size_t end = path.find('/', begin);
        if (end == std::string::npos) end = path.size();
        std::string part = path.substr(begin, end - begin);
        if (part.empty() || part == "." || part == "..") return false;
        for (unsigned char c : part)
            if (c < 32 || c > 126 || c == ':' || c == '\\') return false;
        begin = end + 1;
    }
    return path.back() != '/';
}

static fs::path nand_host_path(const std::string& path) {
    return nand_root() / fs::path(path.substr(1));
}

static std::string guest_string(CPUContext& ctx, uint32_t addr, size_t limit) {
    std::string value;
    for (size_t i = 0; i < limit; ++i) {
        char c = (char)ctx.mmu.read8(addr + (uint32_t)i);
        if (!c) break;
        value.push_back(c);
    }
    return value;
}

static int find_file(const std::string& path) {
    for (int i = 0; i < (int)g_vnand_files.size(); ++i)
        if (g_vnand_files[i].path == path) return i;
    return -1;
}

static int load_file(const std::string& path) {
    int index = find_file(path);
    if (index >= 0) return index;
    if (!valid_nand_path(path)) return -1;
    fs::path host = nand_host_path(path);
    std::error_code error;
    if (!fs::is_regular_file(host, error)) return -1;
    uintmax_t length = fs::file_size(host, error);
    if (error || length > 64 * 1024 * 1024) return -1;
    std::ifstream in(host, std::ios::binary);
    if (!in) return -1;
    std::vector<uint8_t> data((size_t)length);
    if (length && !in.read(reinterpret_cast<char*>(data.data()), length)) return -1;
    g_vnand_files.push_back({path, std::move(data), true});
    return (int)g_vnand_files.size() - 1;
}

static bool persist_file(const VNandFile& file) {
    if (!file.persistent) return true;
    fs::path host = nand_host_path(file.path);
    std::error_code error;
    fs::create_directories(host.parent_path(), error);
    if (error) return false;
    std::ofstream out(host, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    if (!file.data.empty())
        out.write(reinterpret_cast<const char*>(file.data.data()), file.data.size());
    out.flush();
    return out.good();
}

class FSDevice : public IDevice {
public:
    const char* get_name() const override { return "/dev/fs"; }
    bool matches_path(const std::string& path) const override {

        if (path == "/dev/fs") return true;
        if (path.find("/dev/") == 0) return false; 
        return path.find("/") == 0;
    }
    
    int32_t open(CPUContext& ctx, const std::string& path, uint32_t mode) override {
        vnand_init();
        if (path == "/dev/fs") {
            std::error_code error;
            fs::create_directories(nand_root() / "nocopy", error);
            return error ? -103 : IPC_OK;
        }
        int index = load_file(path);
        if (index < 0) {
            std::cout << "[FS] open: no such file " << path << std::endl;
            return IPC_ENOENT;
        }
        for (int slot = 0; slot < VNAND_FD_MAX; ++slot) {
            if (!g_vnand_handles[slot].open) {
                g_vnand_handles[slot] = {index, 0, true};
                return VNAND_FD_BASE + slot;
            }
        }
        return -109;
    }
    
    int32_t close(CPUContext& ctx, uint32_t fd) override {
        int slot = fd - VNAND_FD_BASE;
        if (slot >= 0 && slot < VNAND_FD_MAX && g_vnand_handles[slot].open) {
            bool saved = persist_file(g_vnand_files[g_vnand_handles[slot].file_idx]);
            g_vnand_handles[slot].open = false;
            return saved ? IPC_OK : -103;
        }
        return IPC_OK;
    }
    
    int32_t read(CPUContext& ctx, uint32_t fd, uint32_t buf, uint32_t len) override {
        int slot = fd - VNAND_FD_BASE;
        if (slot >= 0 && slot < VNAND_FD_MAX && g_vnand_handles[slot].open) {
            auto& h = g_vnand_handles[slot];
            auto& f = g_vnand_files[h.file_idx];
            uint32_t avail = h.pos < f.data.size() ? (uint32_t)f.data.size() - h.pos : 0;
            uint32_t to_read = std::min(len, avail);

            uint32_t virt_ptr = buf;
            if (virt_ptr < 0x01800000 || (virt_ptr >= 0x10000000 && virt_ptr < 0x14000000))
                virt_ptr |= 0x80000000;
                
            if (virt_ptr >= 0x80000000 && virt_ptr < 0x94000000 && to_read > 0) {
                for (uint32_t i = 0; i < to_read; ++i) {
                    ctx.mmu.write8(virt_ptr + i, f.data[h.pos + i]);
                }
            }
            h.pos += to_read;
            return to_read;
        }
        return 0; 
    }
    
    int32_t write(CPUContext& ctx, uint32_t fd, uint32_t buf, uint32_t len) override {
        int slot = fd - VNAND_FD_BASE;
        if (slot >= 0 && slot < VNAND_FD_MAX && g_vnand_handles[slot].open) {
            auto& h = g_vnand_handles[slot];
            auto& f = g_vnand_files[h.file_idx];
            if ((uint64_t)h.pos + len > 64 * 1024 * 1024) return -108;
            if ((uint64_t)h.pos + len > f.data.size())
                f.data.resize((size_t)h.pos + len, 0);

            uint32_t virt_ptr = buf;
            if (virt_ptr < 0x01800000 || (virt_ptr >= 0x10000000 && virt_ptr < 0x14000000))
                virt_ptr |= 0x80000000;

            if (virt_ptr >= 0x80000000 && virt_ptr < 0x94000000 && len > 0) {
                for (uint32_t i = 0; i < len; ++i) {
                    f.data[h.pos + i] = ctx.mmu.read8(virt_ptr + i);
                }
            }
            h.pos += len;
            return persist_file(f) ? (int32_t)len : -103;
        }
        return 0;
    }

    int32_t seek(CPUContext& ctx, uint32_t fd, int32_t offset, int32_t whence) override {
        int slot = fd - VNAND_FD_BASE;
        if (slot >= 0 && slot < VNAND_FD_MAX && g_vnand_handles[slot].open) {
            auto& h = g_vnand_handles[slot];
            auto& f = g_vnand_files[h.file_idx];
            int64_t origin = whence == 0 ? 0 : whence == 1 ? h.pos :
                             whence == 2 ? (int64_t)f.data.size() : -1;
            int64_t position = origin + offset;
            if (origin < 0 || position < 0 || position > 64 * 1024 * 1024) return -101;
            h.pos = (uint32_t)position;
            return h.pos;
        }
        return IPC_EINVAL;
    }

    int32_t ioctl(CPUContext& ctx, const IpcRequest& req) override {
        vnand_init();
        const uint32_t command = req.ioctl_cmd;
        if (command == 0x0B) {
            int slot = (int)req.fd - VNAND_FD_BASE;
            if (slot < 0 || slot >= VNAND_FD_MAX || !g_vnand_handles[slot].open ||
                !req.out_buf || req.out_size < 8) return IPC_EINVAL;
            const auto& handle = g_vnand_handles[slot];
            ctx.mmu.write32(req.out_buf, (uint32_t)g_vnand_files[handle.file_idx].data.size());
            ctx.mmu.write32(req.out_buf + 4, handle.pos);
            return IPC_OK;
        }
        if (command == 0x02) {
            if (!req.out_buf || req.out_size < 28) return IPC_EINVAL;
            const uint32_t stats[7] = {0x4000, 0x7000, 0x1000, 0, 0, 0x7000, 0x1000};
            for (int i = 0; i < 7; ++i) ctx.mmu.write32(req.out_buf + 4 * i, stats[i]);
            return IPC_OK;
        }
        if (!req.in_buf) return IPC_EINVAL;
        const bool attr_layout = command == 0x03 || command == 0x05 || command == 0x09;
        std::string path = guest_string(ctx, req.in_buf + (attr_layout ? 6 : 0), 64);
        if (!valid_nand_path(path)) return IPC_EINVAL;
        fs::path host = nand_host_path(path);
        std::error_code error;
        if (command == 0x03) {
            if (fs::exists(host, error) || find_file(path) >= 0) return -105;
            fs::create_directories(host, error);
            return error ? -103 : IPC_OK;
        }
        if (command == 0x09) {
            if (fs::exists(host, error) || find_file(path) >= 0) return -105;
            fs::create_directories(host.parent_path(), error);
            if (error) return -103;
            std::ofstream out(host, std::ios::binary);
            if (!out) return -103;
            g_vnand_files.push_back({path, {}, true});
            std::cout << "[FS] created " << path << std::endl;
            return IPC_OK;
        }
        bool exists = find_file(path) >= 0 || fs::exists(host, error);
        if (!exists) return IPC_ENOENT;
        if (command == 0x05) return IPC_OK;
        if (command == 0x06) {
            if (!req.out_buf || req.out_size < 0x4A) return IPC_EINVAL;
            for (uint32_t i = 0; i < 0x4A; ++i) ctx.mmu.write8(req.out_buf + i, 0);
            for (size_t i = 0; i < path.size() && i < 63; ++i)
                ctx.mmu.write8(req.out_buf + 6 + (uint32_t)i, (uint8_t)path[i]);
            ctx.mmu.write8(req.out_buf + 0x46, 3);
            ctx.mmu.write8(req.out_buf + 0x47, 3);
            ctx.mmu.write8(req.out_buf + 0x48, 3);
            return IPC_OK;
        }
        if (command == 0x07) {
            int index = find_file(path);
            for (const auto& handle : g_vnand_handles)
                if (handle.open && handle.file_idx == index) return -111;
            bool removed = fs::remove(host, error);
            if (error || !removed) return -103;
            if (index >= 0) g_vnand_files[index] = {};
            return IPC_OK;
        }
        if (command == 0x08) {
            std::string destination = guest_string(ctx, req.in_buf + 64, 64);
            if (!valid_nand_path(destination)) return IPC_EINVAL;
            fs::path target = nand_host_path(destination);
            fs::create_directories(target.parent_path(), error);
            if (error) return -103;
            fs::rename(host, target, error);
            if (error) return -103;
            int index = find_file(path);
            if (index >= 0) g_vnand_files[index].path = destination;
            return IPC_OK;
        }
        return IPC_EINVAL;
    }

    int32_t ioctlv(CPUContext& ctx, const IpcRequest& req) override {
        vnand_init();
        if (req.ioctlv_vecs.empty() || req.arg_cnt_in < 1) return IPC_EINVAL;
        const auto& vectors = req.ioctlv_vecs;
        std::string path = guest_string(ctx, vectors[0].addr, std::min<uint32_t>(vectors[0].len, 64));
        if (path != "/" && !valid_nand_path(path)) {
            if (std::getenv("NWII_FS_DEBUG"))
                std::cout << "[FSDBG] invalid ioctlv=" << std::hex << req.ioctl_cmd
                          << std::dec << " path='" << path << "' input=("
                          << std::hex << vectors[0].addr << std::dec << ","
                          << vectors[0].len << ")" << std::endl;
            // Some title save probes use an uninitialized usage path. The
            // previous IOS layer reported empty usage and allowed creation.
            if (req.ioctl_cmd == 0x0C && req.arg_cnt_out >= 2 && vectors.size() >= 3 &&
                vectors[1].addr && vectors[2].addr) {
                ctx.mmu.write32(vectors[1].addr, 0);
                ctx.mmu.write32(vectors[2].addr, 0);
                return IPC_OK;
            }
            if (req.ioctl_cmd == 0x04 && path.empty() && req.arg_cnt_out == 1 &&
                vectors.size() >= 2 && vectors[1].addr) {
                ctx.mmu.write32(vectors[1].addr, 0);
                return IPC_OK;
            }
            return IPC_EINVAL;
        }
        fs::path host = path == "/" ? nand_root() : nand_host_path(path);
        if (std::getenv("NWII_FS_DEBUG")) {
            static unsigned reports = 0;
            static unsigned usage_reports = 0;
            const bool report = req.ioctl_cmd == 0x0C ? usage_reports++ < 12
                                                       : reports++ < 24;
            if (report) {
                std::cout << "[FSDBG] ioctlv=" << std::hex << req.ioctl_cmd << std::dec
                          << " path='" << path << "' host='" << host.string()
                          << "' in=" << req.arg_cnt_in << " out=" << req.arg_cnt_out;
                for (const auto& vector : vectors)
                    std::cout << " (" << std::hex << vector.addr << std::dec
                              << "," << vector.len << ")";
                std::cout << std::endl;
            }
        }
        std::error_code error;
        if (req.ioctl_cmd == 0x0C) {
            if (req.arg_cnt_out < 2 || vectors.size() < 3 ||
                !vectors[1].addr || !vectors[2].addr) return IPC_EINVAL;
            uint64_t bytes = 0;
            uint32_t inodes = 0;
            if (fs::exists(host, error)) {
                if (fs::is_regular_file(host, error)) {
                    bytes = fs::file_size(host, error);
                    inodes = 1;
                } else {
                    for (fs::recursive_directory_iterator it(host, fs::directory_options::skip_permission_denied, error), end;
                         it != end && !error; it.increment(error)) {
                        ++inodes;
                        if (it->is_regular_file(error)) bytes += it->file_size(error);
                    }
                }
            }
            ctx.mmu.write32(vectors[1].addr, (uint32_t)((bytes + 0x3FFF) / 0x4000));
            ctx.mmu.write32(vectors[2].addr, inodes);
            return IPC_OK;
        }
        if (req.ioctl_cmd == 0x04) {
            if (req.arg_cnt_out < 1 || !fs::is_directory(host, error)) return IPC_ENOENT;
            std::vector<std::string> names;
            for (const auto& entry : fs::directory_iterator(host, error))
                names.push_back(entry.path().filename().string());
            if (error) return -103;
            if (req.arg_cnt_out == 1) {
                if (vectors.size() < 2 || vectors[1].len < 4) return IPC_EINVAL;
                ctx.mmu.write32(vectors[1].addr, (uint32_t)names.size());
                return IPC_OK;
            }
            if (vectors.size() < 4 || vectors[3].len < 4) return IPC_EINVAL;
            uint32_t count = std::min<uint32_t>((uint32_t)names.size(), ctx.mmu.read32(vectors[1].addr));
            count = std::min<uint32_t>(count, vectors[2].len / 13);
            for (uint32_t i = 0; i < count; ++i) {
                for (uint32_t j = 0; j < 13; ++j)
                    ctx.mmu.write8(vectors[2].addr + i * 13 + j,
                                   j < names[i].size() ? (uint8_t)names[i][j] : 0);
            }
            ctx.mmu.write32(vectors[3].addr, count);
            return IPC_OK;
        }
        return IPC_EINVAL;
    }
};

std::unique_ptr<IDevice> create_fs_device() {
    return std::make_unique<FSDevice>();
}

} 
