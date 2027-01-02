#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace nwii::runtime::online {
constexpr int kVideoWidth = 640, kVideoHeight = 480;

// H.264 baseline, one picture in and one picture out with no added delay.
class VideoEncoder {
public:
    VideoEncoder();
    ~VideoEncoder();
    // `bgra` holds rows from the bottom up, as OpenGL returns them.
    std::vector<uint8_t> encode(const uint8_t* bgra, bool key, int target_bytes);
private:
    struct State;
    std::unique_ptr<State> state_;
};

class VideoDecoder {
public:
    VideoDecoder();
    ~VideoDecoder();
    // Returns false if the data did not hold a whole picture. `rgba` holds rows
    // from the top down.
    bool decode(std::vector<uint8_t> data, std::vector<uint8_t>& rgba);
    void reset();
private:
    struct State;
    std::unique_ptr<State> state_;
};

// Stereo sound at a quarter of its size. Every block stands alone, so a lost
// one does not affect the next.
constexpr size_t kAudioBlock = 320; // 10 ms at 32 kHz
constexpr size_t kAudioBytes = 6 + kAudioBlock;
void encode_audio(const int16_t* stereo, uint8_t* out, int step_index[2]);
bool decode_audio(const uint8_t* in, size_t size, int16_t* stereo);
}
