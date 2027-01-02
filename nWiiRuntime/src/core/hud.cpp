#include "runtime/hud.h"
#include "runtime/ui.h"
#include <cmath>
#include <cstring>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace nwii::runtime::hud {
int PictureCounter::tick(uint64_t made, Clock::time_point now) {
    if (made < seen_) seen_ = 0;
    const bool fresh = made != seen_;
    seen_ = made;
    if (!started_) { started_ = true; since_ = now; pictures_ = 0; return shown_; }
    pictures_ += fresh;
    const double seconds = std::chrono::duration<double>(now - since_).count();
    if (seconds >= 0.5) { shown_ = (int)std::lround(pictures_ / seconds); pictures_ = 0; since_ = now; }
    return shown_;
}

const std::string& version() {
    static const std::string text = [] {
        std::string name = "Raving Recomp";
#ifdef _WIN32
        const HRSRC found = FindResourceA(nullptr, MAKEINTRESOURCEA(1), MAKEINTRESOURCEA(16)); // RT_VERSION
        const HGLOBAL loaded = found ? LoadResource(nullptr, found) : nullptr;
        const char* const p = loaded ? (const char*)LockResource(loaded) : nullptr;
        for (DWORD i = 0, n = p ? SizeofResource(nullptr, found) : 0; i + sizeof(VS_FIXEDFILEINFO) <= n; i += 4) {
            VS_FIXEDFILEINFO info;
            std::memcpy(&info, p + i, sizeof(info));
            if (info.dwSignature != 0xFEEF04BD) continue;
            name += " v" + std::to_string(HIWORD(info.dwFileVersionMS)) + "." + std::to_string(LOWORD(info.dwFileVersionMS));
            break;
        }
#endif
        return name;
    }();
    return text;
}

void draw(int pixels_wide, int pixels_high, int fps, bool title, int left, int bottom) {
    if ((fps < 0 && !title) || pixels_high <= 0) return;
    ui::Canvas& c = ui::canvas();
    c.begin(pixels_wide, pixels_high);
    auto label = [&](float x, float y, float size, const std::string& s) {
        c.box(x - 4, y - 2, ui::Canvas::measure(size, s) + 8, size + 4, {0, 0, 0, 0.45f});
        c.text(x, y, size, s, {1, 1, 1, 0.9f});
    };
    if (fps >= 0) label(10, 8, 14, std::to_string(fps) + " FPS");
    const float unit = 480.f / pixels_high;
    if (title) label(left * unit + 10, bottom * unit - 22, 12, version());
    c.end();
}
}
