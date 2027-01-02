// The Snake Charmer shows each player a 3D Wii Remote whose A, 1 and 2 buttons
// light up. Only those three are drawn here, enlarged into round badges, one
// above the other in the space of the Remote. button_art supplies their faces.
#include "runtime/motion_actions.h"
#include "runtime/button_art.h"
#include "runtime/cpu_context.h"
#include <bit>
#include <cmath>

namespace nwii::runtime {
namespace {
struct Corner { float point[3], uv[2], new_point[3], new_uv[2]; };
// Corners of the A, 1 and 2 buttons in the model, and where they go. The new
// texture points are three cells of a 2x2 sheet: A top left, 1 top right, 2 below.
constexpr Corner kCorners[] = {
    {{-0.026563365f, 0.30264008f, 0.055507056f}, {0.54864424f, 0.56939566f}, {-0.071047928f, 0.3540766f, 0.06f}, {0.060047908f, 0.61164104f}},
    {{-0.017010095f, 0.29572526f, 0.056879781f}, {0.67424119f, 0.47355902f}, {-0.032013748f, 0.32578855f, 0.06f}, {0.17765089f, 0.52641421f}},
    {{-0.0054466147f, 0.29557595f, 0.058665294f}, {0.82948726f, 0.47355902f}, {0.016192868f, 0.32584675f, 0.06f}, {0.32288877f, 0.52658955f}},
    {{0.0037381386f, 0.30226496f, 0.060361505f}, {0.95508409f, 0.56939512f}, {0.055158631f, 0.35422897f, 0.06f}, {0.44028562f, 0.6121001f}},
    {{0.0070432839f, 0.31324163f, 0.06136987f}, {1.0030578f, 0.72446251f}, {0.069999943f, 0.40009417f, 0.06f}, {0.48499983f, 0.75028371f}},
    {{0.0031832599f, 0.32430041f, 0.061152086f}, {0.95508415f, 0.87952924f}, {0.055047928f, 0.4459234f, 0.06f}, {0.43995209f, 0.88835896f}},
    {{-0.006388492f, 0.33120468f, 0.059649203f}, {0.82948732f, 0.97536552f}, {0.016013748f, 0.47421145f, 0.06f}, {0.32234911f, 0.97358579f}},
    {{-0.018006461f, 0.33132258f, 0.057503488f}, {0.67424119f, 0.97536552f}, {-0.032192868f, 0.47415325f, 0.06f}, {0.17711123f, 0.97341045f}},
    {{-0.027206412f, 0.32462472f, 0.055714797f}, {0.54864436f, 0.8795296f}, {-0.071158631f, 0.44577103f, 0.06f}, {0.059714382f, 0.8878999f}},
    {{-0.030466441f, 0.31367388f, 0.05500938f}, {0.50067061f, 0.72446251f}, {-0.085999943f, 0.39990583f, 0.06f}, {0.015000171f, 0.74971629f}},
    {{-0.018460533f, 0.11659528f, 0.050313309f}, {-0.043144807f, 0.73141927f}, {-0.081604517f, 0.20918576f, 0.06f}, {0.5282428f, 0.67222632f}},
    {{-0.012645939f, 0.10951975f, 0.050160926f}, {0.046452187f, 0.6262638f}, {-0.047791256f, 0.16791307f, 0.06f}, {0.63011609f, 0.54787913f}},
    {{-0.0039792405f, 0.1077081f, 0.050068211f}, {0.18372278f, 0.60242718f}, {0.0046407763f, 0.15803111f, 0.06f}, {0.78808439f, 0.51810653f}},
    {{0.0035064602f, 0.11201763f, 0.050183032f}, {0.30443648f, 0.67106253f}, {0.051158048f, 0.18416374f, 0.06f}, {0.92823258f, 0.59683947f}},
    {{0.0063195419f, 0.12043677f, 0.050508339f}, {0.35211003f, 0.80005455f}, {0.069994612f, 0.23408323f, 0.06f}, {0.98498377f, 0.74723792f}},
    {{0.0031254273f, 0.12901813f, 0.050807185f}, {0.30443639f, 0.92904651f}, {0.05233663f, 0.28443168f, 0.06f}, {0.93178344f, 0.89892878f}},
    {{-0.004598401f, 0.13373877f, 0.050853241f}, {0.18372278f, 0.99768192f}, {0.0064464683f, 0.3116505f, 0.06f}, {0.79352462f, 0.98093421f}},
    {{-0.013225802f, 0.13239516f, 0.05068006f}, {0.046452254f, 0.97384536f}, {-0.046203357f, 0.3030037f, 0.06f}, {0.63490014f, 0.95488295f}},
    {{-0.018698653f, 0.12562548f, 0.050474193f}, {-0.043144774f, 0.86868989f}, {-0.080977406f, 0.26253721f, 0.06f}, {0.53013217f, 0.83296468f}},
    {{-0.017412936f, 0.076618835f, 0.049569476f}, {0.2065194f, 0.73244005f}, {-0.081617796f, 0.044223651f, 0.06f}, {0.028202795f, 0.17234049f}},
    {{-0.011642044f, 0.06952446f, 0.049213819f}, {0.29675105f, 0.6271739f}, {-0.047825786f, 0.0029335644f, 0.06f}, {0.13001206f, 0.047940867f}},
    {{-0.0030400762f, 0.067685276f, 0.048821963f}, {0.43499407f, 0.60331208f}, {0.0046011519f, -0.006975392f, 0.06f}, {0.28796501f, 0.01808696f}},
    {{0.0043911757f, 0.071971498f, 0.04868101f}, {0.5565629f, 0.67201984f}, {0.051131871f, 0.019133293f, 0.06f}, {0.42815371f, 0.096747742f}},
    {{0.0071860882f, 0.080382414f, 0.048912507f}, {0.6045742f, 0.8011477f}, {0.06999413f, 0.069043076f, 0.06f}, {0.48498231f, 0.24711696f}},
    {{0.0040177465f, 0.088974521f, 0.04932417f}, {0.55656284f, 0.93027568f}, {0.052362069f, 0.11940061f, 0.06f}, {0.43186008f, 0.39883518f}},
    {{-0.0036492161f, 0.09371984f, 0.049638022f}, {0.43499407f, 0.99898332f}, {0.0064859252f, 0.14664306f, 0.06f}, {0.29364349f, 0.48091177f}},
    {{-0.012214752f, 0.092403278f, 0.049761731f}, {0.2967512f, 0.97512144f}, {-0.046168344f, 0.13802336f, 0.06f}, {0.13500563f, 0.45494217f}},
    {{-0.017648662f, 0.085650377f, 0.049742032f}, {0.20651945f, 0.86985552f}, {-0.080963221f, 0.097574778f, 0.06f}, {0.030174912f, 0.33307786f}},
};

float read_float(CPUContext& ctx, uint32_t at) { return std::bit_cast<float>(ctx.mmu.read32(at)); }

// Moves every vector that matches a corner. Matching by value keeps this right
// if the game reorders its lists on loading, and makes a second run do nothing.
template <int N>
void move(CPUContext& ctx, uint32_t list, uint32_t count, const float (Corner::*from)[N], const float (Corner::*to)[N]) {
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t at = list + i * 4 * N;
        float v[N];
        for (int k = 0; k < N; ++k) v[k] = read_float(ctx, at + 4 * k);
        for (const Corner& c : kCorners) {
            bool same = true;
            for (int k = 0; k < N; ++k) same &= std::fabs(v[k] - (c.*from)[k]) < 1e-5f;
            if (!same) continue;
            for (int k = 0; k < N; ++k) ctx.mmu.write32(at + 4 * k, std::bit_cast<uint32_t>((c.*to)[k]));
            break;
        }
    }
}
} // namespace

bool flute_element(CPUContext& ctx) {
    if (button_art::g_style.load() != button_art::kFlute) return false;
    const uint32_t geometry = ctx.gpr[3], multi = ctx.gpr[4], element = ctx.gpr[5];
    const uint32_t points = ctx.mmu.read32(geometry + 8), uvs = ctx.mmu.read32(geometry + 24);
    if (points != 408 || uvs != 272) return false; // no other model in this level has these numbers
    const uint32_t part = ctx.mmu.read32(element + 4);
    if (part < 4) { // the Remote itself
        ctx.pc = ctx.lr;
        return true;
    }
    move<3>(ctx, ctx.mmu.read32(geometry + 12), points, &Corner::point, &Corner::new_point);
    move<2>(ctx, ctx.mmu.read32(geometry + 28), uvs, &Corner::uv, &Corner::new_uv);
    if (!multi || ctx.mmu.read32(ctx.mmu.read32(multi)) != 4 || part >= ctx.mmu.read32(multi + 8)) return false;
    const uint32_t list = ctx.mmu.read32(multi + 12), shell = ctx.mmu.read32(list), button = ctx.mmu.read32(list + 4 * part);
    if (!shell || !button || ctx.mmu.read32(ctx.mmu.read32(button)) != 5) return false;
    // As bright as the white shell was.
    ctx.mmu.write32(button + 8, ctx.mmu.read32(shell + 8));
    ctx.mmu.write32(button + 12, ctx.mmu.read32(shell + 12));
    // The four layers are the button's states: label, lit, wrong, right. The last
    // three were plain colours, so give them the label's texture points and blending.
    // 0x800 is the game's own switch for the layer.
    uint32_t layer = ctx.mmu.read32(button + 32);
    for (int i = 0; i < 4 && layer && layer != 0xFFFFFFFFu; ++i, layer = ctx.mmu.read32(layer + 16))
        ctx.mmu.write32(layer + 4, (ctx.mmu.read32(layer + 4) & 0x800) | 0x2007);
    return false;
}

void flute_flash(CPUContext& ctx) {
    if (button_art::g_style.load() != button_art::kFlute) return;
    // Where the script flashes for each button, and where the badges are. The
    // model is shown at four times its size.
    constexpr float kFlash[3][3] = {{-.045f, 1.25f, 4 * .40f}, {-.025f, .465f, 4 * .235f}, {-.02f, .315f, 4 * .07f}};
    const uint32_t v = ctx.gpr[5];
    const float x = read_float(ctx, v), y = read_float(ctx, v + 4), z = read_float(ctx, v + 8);
    for (const auto& f : kFlash)
        if (std::fabs(x - f[0]) < 1e-4f && std::fabs(y - f[1]) < 1e-4f && std::fabs(z - .27f) < 1e-4f) {
            ctx.mmu.write32(v, std::bit_cast<uint32_t>(4 * -.008f));
            ctx.mmu.write32(v + 4, std::bit_cast<uint32_t>(f[2]));
            return;
        }
}
} // namespace nwii::runtime
