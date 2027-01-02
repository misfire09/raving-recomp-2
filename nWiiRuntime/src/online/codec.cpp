#include "online/codec.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include "minih264e.h"
extern "C" {
#include "h264bsd_decoder.h"
}

namespace nwii::runtime::online {
namespace {
constexpr int W = kVideoWidth, H = kVideoHeight;
uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }
void* aligned(std::vector<uint8_t>& store, size_t size) {
    store.assign(size + 64, 0);
    return (void*)(((uintptr_t)store.data() + 63) & ~(uintptr_t)63);
}
}

struct VideoEncoder::State {
    std::vector<uint8_t> persist_store, scratch_store, picture_store;
    H264E_persist_t* persist = nullptr;
    H264E_scratch_t* scratch = nullptr;
    uint8_t* picture = nullptr;
};

VideoEncoder::VideoEncoder() : state_(std::make_unique<State>()) {
    H264E_create_param_t p;
    std::memset(&p, 0, sizeof(p));
    p.width = W; p.height = H;
    p.gop = 0;                      // key pictures only when asked for
    p.vbv_size_bytes = 200000;
    p.const_input_flag = 1;
    p.fine_rate_control_flag = 0;
    p.num_layers = 1;
    int persist = 0, scratch = 0;
    if (H264E_sizeof(&p, &persist, &scratch) != 0) return;
    state_->persist = (H264E_persist_t*)aligned(state_->persist_store, (size_t)persist);
    state_->scratch = (H264E_scratch_t*)aligned(state_->scratch_store, (size_t)scratch);
    state_->picture = (uint8_t*)aligned(state_->picture_store, W * H * 3 / 2);
    if (H264E_init(state_->persist, &p) != 0) state_->persist = nullptr;
}
VideoEncoder::~VideoEncoder() = default;

std::vector<uint8_t> VideoEncoder::encode(const uint8_t* bgra, bool key, int target_bytes) {
    if (!state_->persist) return {};
    uint8_t* const y = state_->picture;
    uint8_t* const cb = y + W * H;
    uint8_t* const cr = cb + W * H / 4;
    // Full-range BT.601, matching the decoder below.
    for (int row = 0; row < H; row += 2) {
        const uint8_t* a = bgra + (size_t)(H - 1 - row) * W * 4;
        const uint8_t* b = bgra + (size_t)(H - 2 - row) * W * 4;
        uint8_t* ya = y + row * W;
        uint8_t* yb = ya + W;
        uint8_t* u = cb + row / 2 * (W / 2);
        uint8_t* v = cr + row / 2 * (W / 2);
        for (int x = 0; x < W; x += 2, a += 8, b += 8) {
            auto luma = [](const uint8_t* p) { return (uint8_t)((29 * p[0] + 150 * p[1] + 77 * p[2] + 128) >> 8); };
            ya[x] = luma(a); ya[x + 1] = luma(a + 4);
            yb[x] = luma(b); yb[x + 1] = luma(b + 4);
            const int blue = a[0] + a[4] + b[0] + b[4], green = a[1] + a[5] + b[1] + b[5],
                      red = a[2] + a[6] + b[2] + b[6];
            u[x / 2] = clamp8(((128 * blue - 85 * green - 43 * red + 512) >> 10) + 128);
            v[x / 2] = clamp8(((128 * red - 107 * green - 21 * blue + 512) >> 10) + 128);
        }
    }
    H264E_io_yuv_t image;
    image.yuv[0] = y; image.yuv[1] = cb; image.yuv[2] = cr;
    image.stride[0] = W; image.stride[1] = image.stride[2] = W / 2;
    H264E_run_param_t run;
    std::memset(&run, 0, sizeof(run));
    run.encode_speed = 8;
    run.frame_type = key ? H264E_FRAME_TYPE_KEY : H264E_FRAME_TYPE_P;
    run.desired_frame_bytes = target_bytes;
    run.qp_min = 14; run.qp_max = 44;
    unsigned char* data = nullptr;
    int size = 0;
    if (H264E_encode(state_->persist, state_->scratch, &run, &image, &data, &size) != 0 || size <= 0) return {};
    return std::vector<uint8_t>(data, data + size);
}

struct VideoDecoder::State {
    storage_t* storage = nullptr;
    State() { open(); }
    ~State() { close(); }
    void open() {
        storage = h264bsdAlloc();
        if (storage && h264bsdInit(storage, 1) != 0) { h264bsdFree(storage); storage = nullptr; }
    }
    void close() {
        if (!storage) return;
        h264bsdShutdown(storage);
        h264bsdFree(storage);
        storage = nullptr;
    }
};
VideoDecoder::VideoDecoder() : state_(std::make_unique<State>()) {}
VideoDecoder::~VideoDecoder() = default;
void VideoDecoder::reset() { state_->close(); state_->open(); }

bool VideoDecoder::decode(std::vector<uint8_t> data, std::vector<uint8_t>& rgba) {
    if (!state_->storage || data.empty()) return false;
    uint32_t left = (uint32_t)data.size();
    data.resize(data.size() + 32); // the bit reader looks a little ahead
    uint8_t* at = data.data();
    bool got = false;
    for (int guard = 0; left > 0 && guard < 64; ++guard) {
        u32 used = 0;
        const u32 result = h264bsdDecode(state_->storage, at, left, 0, &used);
        if (result == H264BSD_PIC_RDY) {
            u32 id, idr, errors;
            const uint8_t* yuv = h264bsdNextOutputPicture(state_->storage, &id, &idr, &errors);
            if (yuv && h264bsdPicWidth(state_->storage) * 16 == (u32)W && h264bsdPicHeight(state_->storage) * 16 == (u32)H) {
                rgba.resize((size_t)W * H * 4);
                const uint8_t* cb = yuv + W * H;
                const uint8_t* cr = cb + W * H / 4;
                uint8_t* out = rgba.data();
                for (int y = 0; y < H; ++y)
                    for (int x = 0; x < W; ++x, out += 4) {
                        const int l = yuv[y * W + x] << 8, u = cb[y / 2 * (W / 2) + x / 2] - 128,
                                  v = cr[y / 2 * (W / 2) + x / 2] - 128;
                        out[0] = clamp8((l + 359 * v + 128) >> 8);
                        out[1] = clamp8((l - 88 * u - 183 * v + 128) >> 8);
                        out[2] = clamp8((l + 454 * u + 128) >> 8);
                        out[3] = 255;
                    }
                got = true;
            }
        } else if (result == H264BSD_ERROR || result == H264BSD_PARAM_SET_ERROR || result == H264BSD_MEMALLOC_ERROR) {
            return false;
        }
        if (used > left) return false;
        at += used; left -= used;
        if (!used && result == H264BSD_RDY) break;
    }
    return got;
}

namespace {
const int kSteps[89] = {7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,
    157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,
    2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,
    16818,18500,20350,22385,24623,27086,29794,32767};
const int kIndex[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
int apply(int code, int& value, int& index) {
    const int step = kSteps[index];
    int d = step >> 3;
    if (code & 4) d += step;
    if (code & 2) d += step >> 1;
    if (code & 1) d += step >> 2;
    value = std::clamp(code & 8 ? value - d : value + d, -32768, 32767);
    index = std::clamp(index + kIndex[code & 7], 0, 88);
    return value;
}
}

void encode_audio(const int16_t* stereo, uint8_t* out, int step_index[2]) {
    int value[2] = {stereo[0], stereo[1]};
    for (int c = 0; c < 2; ++c) {
        step_index[c] = std::clamp(step_index[c], 0, 88);
        out[c * 3] = (uint8_t)value[c]; out[c * 3 + 1] = (uint8_t)((uint16_t)value[c] >> 8);
        out[c * 3 + 2] = (uint8_t)step_index[c];
    }
    for (size_t i = 0; i < kAudioBlock; ++i) {
        int packed = 0;
        for (int c = 0; c < 2; ++c) {
            const int step = kSteps[step_index[c]];
            int diff = stereo[i * 2 + c] - value[c], code = 0;
            if (diff < 0) { code = 8; diff = -diff; }
            if (diff >= step) { code |= 4; diff -= step; }
            if (diff >= step >> 1) { code |= 2; diff -= step >> 1; }
            if (diff >= step >> 2) code |= 1;
            apply(code, value[c], step_index[c]);
            packed |= code << (c * 4);
        }
        out[6 + i] = (uint8_t)packed;
    }
}
bool decode_audio(const uint8_t* in, size_t size, int16_t* stereo) {
    if (size != kAudioBytes) return false;
    int value[2], index[2];
    for (int c = 0; c < 2; ++c) {
        value[c] = (int16_t)(in[c * 3] | in[c * 3 + 1] << 8);
        index[c] = in[c * 3 + 2];
        if (index[c] > 88) return false;
    }
    for (size_t i = 0; i < kAudioBlock; ++i)
        for (int c = 0; c < 2; ++c) stereo[i * 2 + c] = (int16_t)apply(in[6 + i] >> (c * 4) & 15, value[c], index[c]);
    return true;
}
}
