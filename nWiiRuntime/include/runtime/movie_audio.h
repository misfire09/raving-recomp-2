#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace nwii::runtime {
// The disc reader identifies movies and the renderer reports displayed frames.
struct MovieVideoTiming {
    uint64_t epoch;
    uint32_t numerator, denominator;
};
void movie_disc_read(const std::string& path, uint64_t source_size,
                     uint32_t numerator = 0, uint32_t denominator = 0);
MovieVideoTiming movie_video_frame();
void movie_stop();
// Carry on after the game was paused.
void movie_resume();
// Mix local 32 kHz stereo PCM into the host audio queue. Returns output frames.
size_t movie_audio_mix(int16_t* samples, size_t frames, size_t guest_frames);
bool movie_audio_playing();
}
