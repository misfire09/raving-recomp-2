#include "runtime/game_log.h"
#include "runtime/cpu_context.h"
#include "runtime/native_math.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <csignal>
#include <thread>
#endif

namespace nwii::runtime { extern CPUContext* g_ctx_ptr; }
namespace nwii::runtime::game_log {
namespace {
std::atomic<bool> stopped{false};
}

std::string game_state(CPUContext& ctx) {
    char text[96];
    std::snprintf(text, sizeof(text), "at %08X lr %08X callers", ctx.pc, ctx.lr);
    std::string all = text + guest_callers(ctx) + " level ";
    const uint32_t world = ctx.mmu.read32(0x8055fe98);
    if ((world >= 0x80000000u && world < 0x81700000u) || (world >= 0x90000000u && world < 0x93F00000u))
        for (uint32_t i = 0; i < 32; ++i) {
            const char c = (char)ctx.mmu.read8(world + 0x204 + i);
            if (c < 32 || c >= 127) break;
            all += c;
        }
    return all;
}

void game_stopped(CPUContext& ctx, const char* why) {
    stopped = true;
    std::printf("[Exit] THE GAME STOPPED ITSELF: %s, %s\n", why, game_state(ctx).c_str());
    std::fflush(stdout);
}
bool stopped_itself() { return stopped; }

void guard_stack() {
#ifdef _WIN32
    ULONG room = 64 << 10; // so a stack that ran out can still be reported
    SetThreadStackGuarantee(&room);
#endif
}

#ifndef _WIN32
bool start(const wchar_t*) { return false; }
#else
namespace {
constexpr LONGLONG kMost = 5 << 20;
constexpr DWORD kKept = 1 << 20; // of a full log, the newest part
HANDLE file = INVALID_HANDLE_VALUE, pipe_out = nullptr, all_written = nullptr;
constexpr char kMark = 1; // finish() sends it behind everything printed
std::string rest; // a line that has not ended yet

// C:\Users\<name>\ also with single, doubled or forward slashes.
void hide_names(std::string& s) {
    auto slash = [&](size_t i) { return i < s.size() && (s[i] == '\\' || s[i] == '/'); };
    for (size_t i = 0; i + 6 < s.size(); ++i) {
        if (!slash(i) || _strnicmp(s.c_str() + i + 1, "users", 5) || !slash(i + 6)) continue;
        size_t from = i + 6;
        while (slash(from)) ++from;
        size_t to = from;
        while (to < s.size() && !slash(to) && s[to] != '\n' && s[to] != '"' && s[to] != '\'') ++to;
        s.replace(from, to - from, "...");
        i = from;
    }
}

void write(const char* data, size_t size) {
    DWORD done;
    LARGE_INTEGER now{};
    GetFileSizeEx(file, &now);
    if (now.QuadPart + (LONGLONG)size > kMost) {
        static std::string tail;
        tail.resize(kKept);
        LARGE_INTEGER at{};
        at.QuadPart = now.QuadPart > kKept ? now.QuadPart - kKept : 0;
        DWORD got = 0;
        if (!SetFilePointerEx(file, at, nullptr, FILE_BEGIN) || !ReadFile(file, tail.data(), kKept, &got, nullptr)) got = 0;
        at.QuadPart = 0;
        SetFilePointerEx(file, at, nullptr, FILE_BEGIN);
        SetEndOfFile(file);
        static const char note[] = "[Log] Older lines were dropped here.\n";
        WriteFile(file, note, sizeof(note) - 1, &done, nullptr);
        WriteFile(file, tail.data(), got, &done, nullptr);
    }
    SetFilePointer(file, 0, nullptr, FILE_END);
    WriteFile(file, data, (DWORD)size, &done, nullptr);
}

void write_line(std::string line) { hide_names(line); write(line.data(), line.size()); }

void read_pipe() {
    static char part[1 << 16];
    DWORD got;
    while (ReadFile(pipe_out, part, sizeof(part), &got, nullptr) && got) {
        rest.append(part, got);
        if (const size_t mark = rest.find(kMark); mark != std::string::npos) {
            rest.erase(mark, 1);
            if (!rest.empty()) write_line(rest.back() == '\n' ? rest : rest + "\n");
            rest.clear();
            SetEvent(all_written);
            continue;
        }
        size_t end = rest.rfind('\n');
        end = end != std::string::npos ? end + 1 : rest.size() > 4096 ? rest.size() : 0;
        if (!end) continue;
        write_line(rest.substr(0, end));
        rest.erase(0, end);
    }
}

// What was printed is in the file afterwards.
void finish() {
    std::fflush(stdout);
    ResetEvent(all_written);
    if (_write(_fileno(stdout), &kMark, 1) == 1) WaitForSingleObject(all_written, 1000);
}

void report(const char* what, DWORD code, const void* at) {
    static std::atomic<bool> once{false};
    if (once.exchange(true)) return;
    finish();
    HMODULE module = nullptr;
    char name[MAX_PATH] = "?", text[MAX_PATH + 200];
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)at, &module))
        GetModuleFileNameA(module, name, sizeof(name));
    const char* const file_name = std::strrchr(name, '\\');
    const int n = std::snprintf(text, sizeof(text), "[Exit] CRASH: %s %08lX at %p, %s+0x%llX, thread %lu\n", what, code, at, file_name ? file_name + 1 : name,
                  (unsigned long long)((const char*)at - (const char*)module), GetCurrentThreadId());
    write(text, (size_t)n);
    if (g_ctx_ptr) write_line("[Exit] The game was " + game_state(*g_ctx_ptr) + "\n");
}

LONG WINAPI crashed(EXCEPTION_POINTERS* e) {
    report("exception", e->ExceptionRecord->ExceptionCode, e->ExceptionRecord->ExceptionAddress);
    return EXCEPTION_CONTINUE_SEARCH; // Windows makes its own report as before
}
void aborted(int) { report("abort", 0, (const void*)&aborted); }
}

bool start(const wchar_t* folder) {
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE), err = GetStdHandle(STD_ERROR_HANDLE);
    const DWORD kind = out && out != INVALID_HANDLE_VALUE ? GetFileType(out) : FILE_TYPE_UNKNOWN;
    if (!folder && (kind == FILE_TYPE_DISK || kind == FILE_TYPE_PIPE)) return false;
    std::wstring here = folder ? folder : L"";
    if (!folder) {
        wchar_t self[MAX_PATH * 2]{};
        GetModuleFileNameW(nullptr, self, MAX_PATH * 2 - 1);
        here = self;
        here.resize(here.find_last_of(L'\\') + 1);
    }
    const std::wstring now = here + L"game-log.txt";
    MoveFileExW(now.c_str(), (here + L"game-log-old.txt").c_str(), MOVEFILE_REPLACE_EXISTING);
    file = CreateFileW(now.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    int ends[2];
    if (_pipe(ends, 1 << 20, _O_BINARY | _O_NOINHERIT)) { CloseHandle(file); return false; }
    FILE* unused;
    if (_fileno(stdout) < 0) freopen_s(&unused, "NUL", "w", stdout); // a program without a console has no output to replace
    if (_fileno(stderr) < 0) freopen_s(&unused, "NUL", "w", stderr);
    std::fflush(stdout);
    if (_dup2(ends[1], _fileno(stdout)) || _dup2(ends[1], _fileno(stderr))) { CloseHandle(file); return false; }
    _close(ends[1]);
    // The program started anew for online play gets these, and keeps its own log.
    SetStdHandle(STD_OUTPUT_HANDLE, out);
    SetStdHandle(STD_ERROR_HANDLE, err);
    all_written = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    pipe_out = (HANDLE)_get_osfhandle(ends[0]);
    std::thread(read_pipe).detach();
    std::thread([] { for (;; Sleep(200)) std::fflush(stdout); }).detach();
    std::atexit(finish);
    SetUnhandledExceptionFilter(crashed);
    std::signal(SIGABRT, aborted);
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::printf("[Log] Started %04d-%02d-%02d %02d:%02d:%02d\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return true;
}
#endif
}
