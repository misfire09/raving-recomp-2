#include "runtime/movie_audio.h"
#include "runtime/config.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>

namespace nwii::runtime {
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
struct MovieAudio {
    std::mutex mutex;
    std::string pending;
    uint64_t source_size = 0;
    bool pending_changed = false;
    std::ifstream pcm;
    Clock::time_point last_frame{};
    bool playing = false;
    MovieVideoTiming timing{0, 25, 1};
};
MovieAudio& state() {
    static MovieAudio s;
    return s;
}
bool enabled() {
    static const bool value = [] {
        const char* v = std::getenv("NWII_DISABLE_MOVIE_AUDIO");
        return !v || std::strcmp(v, "1") != 0;
    }();
    return value;
}
uint32_t le32(const unsigned char* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
uint64_t le64(const unsigned char* p) {
    return uint64_t(le32(p)) | uint64_t(le32(p + 4)) << 32;
}
void stop(MovieAudio& s, const char* reason) {
    if (s.playing) std::cout << "[Movie audio] stopped (" << reason << ")\n";
    s.playing = false;
    if (s.pcm.is_open()) s.pcm.close();
    s.pcm.clear();
}
void start(MovieAudio& s) {
    stop(s, "movie changed");
    fs::path source = fs::u8path(s.pending);
    fs::path cache_dir;
    if (const char* dir = std::getenv("NWII_MOVIE_AUDIO_DIR"); dir && *dir)
        cache_dir = fs::u8path(dir);
    else
        cache_dir = fs::u8path(Config::get().game_dir).parent_path() / "bink-audio";
    fs::path cache = cache_dir / source.filename();
    cache += ".nwa";
    s.pcm.open(cache, std::ios::binary);
    std::array<unsigned char, 24> header{};
    if (!s.pcm.read(reinterpret_cast<char*>(header.data()), header.size()) ||
        std::memcmp(header.data(), "NWA1", 4) != 0 ||
        le32(header.data() + 4) != 32000 || le64(header.data() + 8) != s.source_size) {
        s.pcm.close();
        s.pcm.clear();
        return;
    }
    std::error_code ec;
    uint64_t frames = le64(header.data() + 16);
    auto size = fs::file_size(cache, ec);
    if (ec || size < header.size() || frames > (size - header.size()) / 4) {
        s.pcm.close();
        s.pcm.clear();
        return;
    }
    s.playing = true;
    std::cout << "[Movie audio] playing " << source.filename().string()
              << " (" << frames << " frames)\n";
}
}

void movie_disc_read(const std::string& path, uint64_t source_size,
                     uint32_t numerator, uint32_t denominator) {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.pending == path && s.source_size == source_size) return;
    s.pending = path;
    s.source_size = source_size;
    s.pending_changed = true;
    ++s.timing.epoch;
    // Bink stores its frame rate as a numerator and denominator in the header.
    if (numerator && denominator && numerator <= 1000000 && denominator <= 1000000 &&
        double(numerator) / denominator >= 1 && double(numerator) / denominator <= 120) {
        s.timing.numerator = numerator;
        s.timing.denominator = denominator;
    } else {
        s.timing.numerator = 25;
        s.timing.denominator = 1;
    }
}

MovieVideoTiming movie_video_frame() {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (enabled()) {
        s.last_frame = Clock::now();
        if (s.pending_changed) {
            s.pending_changed = false;
            start(s);
        }
    }
    return s.timing;
}

void movie_resume() {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.playing) s.last_frame = Clock::now();
}

void movie_stop() {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (enabled()) stop(s, "scene skipped");
    s.pending.clear();
    s.pending_changed = false;
    ++s.timing.epoch;
}

bool movie_audio_playing() {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.playing;
}
size_t movie_audio_mix(int16_t* samples, size_t frames, size_t guest_frames) {
    if (!enabled()) return guest_frames;
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.playing) return guest_frames;
    if (Clock::now() - s.last_frame > std::chrono::milliseconds(750)) {
        stop(s, "video ended");
        s.pending.clear();
        return guest_frames;
    }
    // The cached track supplies the complete movie soundtrack. The guest DMA
    // is still drained by the caller, but mixing it here duplicates the track.
    std::array<unsigned char, 4096> bytes{};
    size_t count = std::min(frames, bytes.size() / 4);
    s.pcm.read(reinterpret_cast<char*>(bytes.data()), count * 4);
    size_t got = size_t(s.pcm.gcount()) / 4;
    if (got < count) {
        stop(s, "track ended");
        s.pending.clear();
    }
    for (size_t i = 0; i < got * 2; ++i)
        samples[i] = static_cast<int16_t>(uint16_t(bytes[2*i]) | uint16_t(bytes[2*i+1]) << 8);
    return std::max(guest_frames, got);
}
}
