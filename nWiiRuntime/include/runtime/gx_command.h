#pragma once
#include <cstdint>
#include <vector>
#include <memory>

namespace nwii::runtime::gx {

// Marks an EFB copy (BP register 0x52) whose frame was dropped before drawing.
constexpr uint32_t kSkippedCopy = 0x80000000u;

enum class GXCommandType {
    BPRegister,
    CPRegister,
    XFRegister,
    DrawPrimitive
};

struct VertexData {
    float pos[3];
    float norm[3];
    // Original attributes remain available to regular texture generation.
    float raw_pos[3];
    float raw_norm[3];
    float color[4];
    float color1[4];
    float tex[8][2];

    bool has_pos = false;
    bool has_norm = false;
    // Position/normal already transformed to view space at decode time (using
    // the per-draw matrix snapshot); the renderer must not transform again.
    bool pre_xf = false;
    bool has_color = false;
    bool has_color1 = false;
    bool has_tex[8] = {false};

    uint8_t posMtxIdx = 0;
    uint8_t texMtxIdx[8] = {0};
};

// Everything besides the vertex bytes that a draw needs to be decoded. Shared by
// the draws that follow each other without a change.
struct DrawState;

// A draw as it was submitted. FifoParser::DecodeDraws() turns it into vertices.
struct DrawRaw {
    std::shared_ptr<const DrawState> state;
    std::shared_ptr<const std::vector<uint8_t>> memory; // keeps `bytes` alive
    const uint8_t* bytes = nullptr;
    uint32_t size = 0;
    uint16_t count = 0;
    uint8_t format = 0; // vertex format slot
    explicit operator bool() const { return state != nullptr; }
};

// Decoded vertices of one draw, inside a block that many draws share.
struct VertexSpan {
    const VertexData* first = nullptr;
    uint32_t count = 0;
    const VertexData* begin() const { return first; }
    const VertexData* end() const { return first + count; }
    size_t size() const { return count; }
    bool empty() const { return !count; }
    const VertexData& operator[](size_t i) const { return first[i]; }
};

struct GXCommand {
    GXCommandType type;

    uint16_t reg;
    uint32_t val;

    uint16_t length;


    uint8_t prim_type;
    VertexSpan vertices;
    std::shared_ptr<const void> vertex_memory;
    DrawRaw raw;

    std::vector<float> payload;
};

} 
