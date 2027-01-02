#include "runtime/program_cache.h"
#include <SDL.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

namespace nwii::runtime::program_cache {
namespace {
constexpr GLenum kRetrievableHint = 0x8257, kBinaryLength = 0x8741, kFormatCount = 0x87FE;
using GetBinary = void(APIENTRY*)(GLuint, GLsizei, GLsizei*, GLenum*, void*);
using SetBinary = void(APIENTRY*)(GLuint, GLenum, const void*, GLsizei);
using SetParameter = void(APIENTRY*)(GLuint, GLenum, GLint);
GetBinary get_binary;
SetBinary set_binary;
SetParameter set_parameter;
std::filesystem::path folder_path;

struct Header { char magic[4]; uint32_t format; uint64_t key, check, size; };

uint64_t fnv(const void* data, size_t size, uint64_t h = 1469598103934665603ull) {
    const auto* p = (const unsigned char*)data;
    while (size--) h = (h ^ *p++) * 1099511628211ull;
    return h;
}

std::filesystem::path file_for(uint64_t key) {
    char name[32];
    std::snprintf(name, sizeof(name), "%016llx.bin", (unsigned long long)key);
    return folder_path / name;
}

bool available() {
    static const bool ok = [] {
        if (folder_path.empty() || !SDL_GL_ExtensionSupported("GL_ARB_get_program_binary")) return false;
        get_binary = (GetBinary)SDL_GL_GetProcAddress("glGetProgramBinary");
        set_binary = (SetBinary)SDL_GL_GetProcAddress("glProgramBinary");
        set_parameter = (SetParameter)SDL_GL_GetProcAddress("glProgramParameteri");
        GLint formats = 0;
        glGetIntegerv(kFormatCount, &formats);
        return get_binary && set_binary && set_parameter && formats > 0;
    }();
    return ok;
}

// A saved program only suits the graphics card and driver that made it.
uint64_t key_for(const char* vs, const char* fs) {
    uint64_t key = fnv(fs, std::strlen(fs), fnv(vs, std::strlen(vs) + 1));
    for (GLenum name : {GL_VENDOR, GL_RENDERER, GL_VERSION})
        if (const char* text = (const char*)glGetString(name)) key = fnv(text, std::strlen(text), key);
    return key;
}

GLuint from_binary(uint32_t format, const std::vector<char>& data) {
    const GLuint program = glCreateProgram();
    set_binary(program, format, data.data(), (GLsizei)data.size());
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked) return program;
    glDeleteProgram(program);
    while (glGetError() != GL_NO_ERROR) {}
    return 0;
}

GLuint load(uint64_t key) {
    uint32_t format = 0;
    std::vector<char> data;
    return read_file(key, format, data) ? from_binary(format, data) : 0;
}

bool binary_of(GLuint program, uint32_t& format, std::vector<char>& data) {
    GLint size = 0;
    if (program) glGetProgramiv(program, kBinaryLength, &size);
    if (size <= 0) return false;
    data.resize((size_t)size);
    GLenum made = 0;
    GLsizei written = 0;
    get_binary(program, size, &written, &made, data.data());
    data.resize((size_t)written);
    format = made;
    return written > 0;
}

// The text: both shaders with a zero byte between them.
std::filesystem::path text_file(const std::string& text) {
    return file_for(fnv(text.data(), text.size())).replace_extension(".src");
}

void write_text(const std::string& text) {
    std::error_code error;
    const auto file = text_file(text);
    if (std::filesystem::exists(file, error)) return;
    std::ofstream(file, std::ios::binary).write(text.data(), (std::streamsize)text.size());
}

struct Save { uint64_t key; uint32_t format; std::vector<char> data; std::string text; };
// Never taken down: the program may end while the thread still runs.
std::thread& worker = *new std::thread;
std::mutex mutex;
std::condition_variable wake;
std::atomic<bool> stopping{false}, done{false};
std::vector<Save>& saves = *new std::vector<Save>;
std::vector<std::string>& asked = *new std::vector<std::string>; // wanted now, before all else
std::atomic<int> waiting{0};     // of those, how many are not built yet
std::atomic<unsigned> answers{0}; // goes up with each shader that becomes ready
std::unordered_map<uint64_t, GLuint>& ready = *new std::unordered_map<uint64_t, GLuint>;
std::set<uint64_t>& fetched = *new std::set<uint64_t>; // the drawing thread has these already
SDL_Window* own_window = nullptr;
SDL_GLContext own_context = nullptr;
SDL_GLContext building = nullptr; // shares nothing with the game, see make()

void store(const Save& s) {
    if (!s.data.empty()) write_file(s.key, s.format, s.data);
    write_text(s.text);
}

void write_waiting(std::unique_lock<std::mutex>& lock) {
    while (!saves.empty()) {
        const auto some = std::move(saves);
        saves.clear();
        lock.unlock();
        for (const Save& s : some) store(s);
        lock.lock();
    }
}

void work(GLuint (*build)(const char*, const char*)) {
    // Normal priority: on a busy PC a low one could hold up the drawing inside the driver.
    if (SDL_GL_MakeCurrent(own_window, own_context)) { done = true; return; }
    const auto start = std::chrono::steady_clock::now();
    // Drivers finish a shader when it is first drawn with, so draw once, out of sight.
    GLuint picture = 0, target = 0, depth = 0, array = 0;
    glGenTextures(1, &picture);
    glBindTexture(GL_TEXTURE_2D, picture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &target);
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, picture, 0);
    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, 16, 16);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    glGenVertexArrays(1, &array);
    glBindVertexArray(array);

    int loaded = 0, built = 0;
    auto wanted = [](uint64_t key) { std::lock_guard<std::mutex> lock(mutex); return !fetched.count(key) && !ready.count(key); };
    auto keep = [&](uint64_t key, GLuint program) {
        glUseProgram(program);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glFinish();
        std::lock_guard<std::mutex> lock(mutex);
        ready[key] = program;
        ++answers;
    };
    auto make = [&](const std::string& text) {
        const char *vs = text.c_str(), *fs = vs + std::strlen(vs) + 1;
        const uint64_t key = key_for(vs, fs);
        if (const GLuint program = load(key)) { keep(key, program); return; }
        // The driver holds up the drawing of every context that shares its shaders with the
        // one building, until it is done. So build where nothing is shared, and bring the result.
        Save s{key, 0, {}, text};
        const bool apart = building && !SDL_GL_MakeCurrent(own_window, building);
        GLuint program = build(vs, fs);
        const bool stored = binary_of(program, s.format, s.data);
        if (stored) store(s);
        if (apart) {
            glDeleteProgram(program);
            SDL_GL_MakeCurrent(own_window, own_context);
            program = stored ? from_binary(s.format, s.data) : build(vs, fs);
        }
        if (program) { keep(key, program); ++built; }
    };
    // What the game is waiting for goes first.
    auto answer = [&] {
        while (!stopping) {
            std::string text;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (asked.empty()) return;
                text = std::move(asked.front());
                asked.erase(asked.begin());
            }
            make(text);
            --waiting;
        }
    };
    answer();
    std::vector<std::filesystem::path> files;
    std::error_code error;
    for (std::filesystem::directory_iterator i(folder_path, error), end; !error && i != end; i.increment(error)) files.push_back(i->path());
    for (const auto& file : files) {
        answer();
        if (stopping) break;
        if (file.extension() != ".bin") continue;
        const uint64_t key = std::strtoull(file.stem().string().c_str(), nullptr, 16);
        if (!wanted(key)) continue;
        if (const GLuint program = load(key)) { keep(key, program); ++loaded; }
    }
    for (const auto& file : files) {
        answer();
        if (stopping) break;
        if (file.extension() != ".src") continue;
        std::ifstream in(file, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), {});
        const size_t cut = text.find('\0');
        if (cut == std::string::npos || text_file(text) != file) continue; // damaged
        if (wanted(key_for(text.c_str(), text.c_str() + cut + 1))) make(text);
    }
    std::printf("[Shaders] readied %d saved and %d rebuilt in %lld ms, beside the game\n", loaded, built,
                (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
    done = true;
    while (true) {
        answer();
        std::unique_lock<std::mutex> lock(mutex);
        write_waiting(lock);
        if (stopping) break;
        if (asked.empty()) wake.wait(lock);
    }
    SDL_GL_MakeCurrent(own_window, nullptr); // its picture and buffers go with the context
}
}

void prepare_all(SDL_Window* window, GLuint (*build)(const char*, const char*)) {
    if (worker.joinable() || !available()) return;
    SDL_GLContext mine = SDL_GL_GetCurrentContext();
    own_window = SDL_CreateWindow("", 0, 0, 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
    if (own_window) own_context = SDL_GL_CreateContext(own_window);
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
    if (own_context) building = SDL_GL_CreateContext(own_window);
    SDL_GL_MakeCurrent(window, mine);
    if (!own_context) { stop(); return; }
    stopping = done = false;
    worker = std::thread(work, build);
}

void stop() {
    if (worker.joinable()) {
        { std::lock_guard<std::mutex> lock(mutex); stopping = true; }
        wake.notify_all();
        worker.join();
    }
    if (building) SDL_GL_DeleteContext(building);
    if (own_context) SDL_GL_DeleteContext(own_context);
    if (own_window) SDL_DestroyWindow(own_window);
    own_context = building = nullptr;
    own_window = nullptr;
}

int prepared() { std::lock_guard<std::mutex> lock(mutex); return (int)ready.size(); }
bool finished() { return done; }

void set_folder(const std::string& folder) {
    folder_path = std::filesystem::u8path(folder);
    std::error_code error;
    if (!folder.empty()) std::filesystem::create_directories(folder_path, error);
    if (error) folder_path.clear();
}

bool read_file(uint64_t key, uint32_t& format, std::vector<char>& data) {
    std::ifstream in(file_for(key), std::ios::binary);
    Header h;
    if (!in.read((char*)&h, sizeof(h)) || std::memcmp(h.magic, "RRP1", 4) || h.key != key || h.size > (64u << 20)) return false;
    data.resize((size_t)h.size);
    if (!in.read(data.data(), (std::streamsize)h.size) || fnv(data.data(), data.size()) != h.check) return false;
    format = h.format;
    return true;
}

void write_file(uint64_t key, uint32_t format, const std::vector<char>& data) {
    const Header h{{'R', 'R', 'P', '1'}, format, key, fnv(data.data(), data.size()), data.size()};
    std::ofstream out(file_for(key), std::ios::binary | std::ios::trunc);
    out.write((const char*)&h, sizeof(h));
    out.write(data.data(), (std::streamsize)data.size());
}

void prepare_link(GLuint program) {
    if (available()) set_parameter(program, kRetrievableHint, GL_TRUE);
}

GLuint get(const char* vs, const char* fs, GLuint (*build)(const char*, const char*)) {
    if (!available()) return build(vs, fs);
    Save s{key_for(vs, fs), 0, {}, std::string(vs) + '\0' + fs};
    GLuint program = 0;
    {
        std::lock_guard<std::mutex> lock(mutex);
        fetched.insert(s.key);
        if (const auto found = ready.find(s.key); found != ready.end()) {
            program = found->second;
            ready.erase(found);
        }
    }
    if (!program) program = load(s.key);
    if (!program) {
        program = build(vs, fs);
        binary_of(program, s.format, s.data);
    }
    if (!program) return 0;
    if (!worker.joinable()) { store(s); return program; }
    { std::lock_guard<std::mutex> lock(mutex); saves.push_back(std::move(s)); }
    wake.notify_all();
    return program;
}

bool running() { return worker.joinable(); }

GLuint fetch(uint64_t key) {
    // Taking a finished shader into use while the other thread builds the next one stops
    // the picture inside the driver, for up to a fifth of a second. The stand-in can wait.
    if (waiting) return 0;
    static unsigned seen = ~0u; // nothing new since everybody last looked: no need to lock
    static std::set<uint64_t> missing;
    const unsigned now = answers;
    if (now != seen) { missing.clear(); seen = now; }
    if (missing.count(key)) return 0;
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = ready.find(key);
    if (found == ready.end()) { missing.insert(key); return 0; }
    const GLuint program = found->second;
    ready.erase(found);
    fetched.insert(key);
    return program;
}

GLuint ask(const char* vs, const char* fs, GLuint (*build)(const char*, const char*), uint64_t& key) {
    if (!running()) { key = 0; return get(vs, fs, build); }
    key = key_for(vs, fs);
    if (const GLuint program = fetch(key)) {
        // Those saved by earlier versions came without their text.
        { std::lock_guard<std::mutex> lock(mutex); saves.push_back({key, 0, {}, std::string(vs) + '\0' + fs}); }
        wake.notify_all();
        return program;
    }
    { std::lock_guard<std::mutex> lock(mutex); fetched.insert(key); ++waiting; asked.push_back(std::string(vs) + '\0' + fs); }
    wake.notify_all();
    return 0;
}
}
