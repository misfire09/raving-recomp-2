#include "runtime/gx/tev_shader_gen.h"
#include <sstream>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <string>

namespace nwii::runtime::gx {

GeneratedShader GenerateTEVShader(const GXState& state, uint8_t prim_type) {
    GeneratedShader shader;

    

    

    
    std::stringstream vs;
    vs << "#version 330 core\n";

    
    
    vs << "layout(location = 0) in vec3 vertexPosition;\n";
    vs << "layout(location = 1) in vec4 vertexColor;\n";
    vs << "layout(location = 11) in vec4 vertexColor1;\n";
    vs << "layout(location = 3) in vec3 vertexNormal;\n";
    for (int i = 0; i < 8; ++i)
        vs << "layout(location = " << (i == 0 ? 2 : i + 3)
           << ") in vec3 vertexTex" << i << ";\n";

    vs << "out vec4 vColor0;\n";
    vs << "out vec4 vColor1;\n";
    for (int i = 0; i < 8; ++i)
        vs << "out vec3 vTex" << i << ";\n";

    vs << "uniform mat4 mvp;\n";
    // XF colour-channel state (0x100a-0x1011) and the 8 lights (0x600).
    vs << "uniform vec4 uMatColor[2];\n";
    vs << "uniform vec4 uAmbColor[2];\n";
    vs << "uniform int uChanCtrl[4];\n"; // 0,1 = colour chans; 2,3 = alpha chans
    vs << "uniform vec4 uLightCol[8];\n";
    vs << "uniform vec4 uLightPos[8];\n";
    vs << "uniform vec4 uLightDir[8];\n";
    vs << "uniform vec4 uLightCosAtt[8];\n";
    vs << "uniform vec4 uLightDistAtt[8];\n";

    // GX colour channel: the rasterised colour is NOT the vertex colour —
    // it is material (register or vertex) modulated by ambient + lights,
    // per XF channel control. Games animate the material register (fades,
    // the WARNING "press" blink); ignoring it makes those effects vanish.
    vs << R"(
float gx_light_factor(int ctrl, int i, vec3 pos, vec3 normal) {
    int diffusefunc = (ctrl >> 7) & 3;
    int attnfunc = (ctrl >> 9) & 3;
    vec3 ldir = uLightPos[i].xyz - pos;
    float distance2 = dot(ldir, ldir);
    float distance1 = sqrt(distance2);
    ldir = distance1 > 0.0 ? ldir / distance1 : normal;
    float attn = 1.0;
    if (attnfunc == 3) {
        float spot = max(0.0, dot(ldir, uLightDir[i].xyz));
        float denom = dot(uLightDistAtt[i].xyz, vec3(1.0, distance1, distance2));
        attn = denom != 0.0 ? max(0.0, dot(uLightCosAtt[i].xyz, vec3(1.0, spot, spot * spot))) / denom : 0.0;
    } else if (attnfunc == 1) {
        float spec = dot(normal, ldir) >= 0.0 ? max(0.0, dot(normal, uLightDir[i].xyz)) : 0.0;
        vec3 dist = uLightDistAtt[i].xyz;
        if (diffusefunc != 0 && length(dist) > 0.0) dist = normalize(dist);
        float denom = dot(dist, vec3(1.0, spec, spec * spec));
        attn = denom != 0.0 ? max(0.0, dot(uLightCosAtt[i].xyz, vec3(1.0, spec, spec * spec))) / denom : 0.0;
    }
    float ndl = diffusefunc == 0 ? 1.0 : dot(ldir, normal);
    if (diffusefunc != 0 && diffusefunc != 1) ndl = max(0.0, ndl);
    return attn * ndl;
}

vec4 dolphin_chan(int chan, vec3 pos, vec3 nrm, vec4 vcol) {
    int color_ctrl = uChanCtrl[chan];
    int alpha_ctrl = uChanCtrl[chan + 2];
    vec4 mat = vec4((color_ctrl & 1) != 0 ? vcol.rgb : uMatColor[chan].rgb,
                    (alpha_ctrl & 1) != 0 ? vcol.a : uMatColor[chan].a);
    vec4 ambient = vec4((color_ctrl & 2) == 0 ? vec3(1.0) :
                         ((color_ctrl & 0x40) != 0 ? vcol.rgb : uAmbColor[chan].rgb),
                        (alpha_ctrl & 2) == 0 ? 1.0 :
                         ((alpha_ctrl & 0x40) != 0 ? vcol.a : uAmbColor[chan].a));
    vec4 lacc = round(ambient * 255.0);
    vec3 normal = length(nrm) > 0.0 ? normalize(nrm) : vec3(0.0);
    for (int i = 0; i < 8; ++i) {
        int color_mask = ((color_ctrl >> 2) & 15) | (((color_ctrl >> 11) & 15) << 4);
        int alpha_mask = ((alpha_ctrl >> 2) & 15) | (((alpha_ctrl >> 11) & 15) << 4);
        if ((color_ctrl & 2) != 0 && (color_mask & (1 << i)) != 0) {
            float factor = gx_light_factor(color_ctrl, i, pos, normal);
            lacc.rgb += floor(factor * uLightCol[i].rgb * 255.0 + 0.5);
        }
        if ((alpha_ctrl & 2) != 0 && (alpha_mask & (1 << i)) != 0) {
            float factor = gx_light_factor(alpha_ctrl, i, pos, normal);
            lacc.a += floor(factor * uLightCol[i].a * 255.0 + 0.5);
        }
    }
    lacc = clamp(lacc, 0.0, 255.0);
    vec4 mat8 = round(mat * 255.0);
    return floor(mat8 * (lacc + floor(lacc / 128.0)) / 256.0) / 255.0;
}
)";

    vs << "void main() {\n";
    vs << "    gl_Position = mvp * vec4(vertexPosition, 1.0);\n";
    vs << "    vColor0 = dolphin_chan(0, vertexPosition, vertexNormal, vertexColor);\n";
    vs << "    vColor1 = dolphin_chan(1, vertexPosition, vertexNormal, vertexColor1);\n";
    for (int i = 0; i < 8; ++i)
        vs << "    vTex" << i << " = vertexTex" << i << ";\n";
    vs << "}\n";
    shader.vertex_source = vs.str();

    std::stringstream fs;
    fs << "#version 330 core\n";
    fs << "in vec4 vColor0;\n";
    fs << "in vec4 vColor1;\n";
    for (int i = 0; i < 8; ++i)
        fs << "in vec3 vTex" << i << ";\n";
    fs << "out vec4 FragColor;\n";
    
    for (int i = 0; i < 8; ++i) {
        fs << "uniform sampler2D uTex" << i << ";\n";
    }
    fs << "uniform vec2 uTexCoordScale[8];\n";
    fs << "uniform float uTexShrink[8];\n";
    fs << "uniform int uFogMode;\n";
    fs << "uniform vec4 uFogParams;\n";
    fs << "uniform vec3 uFogColor;\n";
    fs << "uniform vec2 uFogRangeInfo;\n";
    fs << "uniform float uFogRange[10];\n";
    fs << "uniform vec4 uTevColor[4];\n";
    fs << "uniform vec4 uTevKColor[4];\n";
    
    fs << "vec4 tevReg[4];\n"; 
    fs << "vec4 texColor;\n";
    fs << "vec4 rasColor;\n";
    // GX compare inputs use the low eight bits of the TEV input values.
    fs << "ivec3 tev8(vec3 v) { return ivec3(round(v * 255.0)) & ivec3(255); }\n";
    fs << "int tev8a(float v) { return int(round(v * 255.0)) & 255; }\n";
    // GX regular TEV arithmetic operates on 8-bit A/B/C and signed D.
    // Keep the intermediate result in integers, including the scale and rounding.
    fs << R"(
ivec3 tev11(vec3 v) { return ivec3(round(v * 255.0)); }
int tev11a(float v) { return int(round(v * 255.0)); }
ivec3 tevRegular(ivec3 a, ivec3 b, ivec3 c, ivec3 d, int bias, bool sub, int scale) {
    int shift = scale == 1 ? 1 : (scale == 2 ? 2 : 0);
    ivec3 lerpValue = (a << 8) + (b - a) * (c + (c >> 7));
    lerpValue = ((lerpValue << shift) + (scale == 3 ? 0 : (sub ? 127 : 128))) >> 8;
    ivec3 result = ((d + ivec3(bias)) << shift) + (sub ? -lerpValue : lerpValue);
    return scale == 3 ? result >> 1 : result;
}
int tevRegularA(int a, int b, int c, int d, int bias, bool sub, int scale) {
    int shift = scale == 1 ? 1 : (scale == 2 ? 2 : 0);
    int lerpValue = (a << 8) + (b - a) * (c + (c >> 7));
    lerpValue = ((lerpValue << shift) + (scale == 3 ? 0 : (sub ? 127 : 128))) >> 8;
    int result = ((d + bias) << shift) + (sub ? -lerpValue : lerpValue);
    return scale == 3 ? result >> 1 : result;
}
)";
    fs << "int tevpack(ivec3 v, int mode) { "
          "return v.r | (mode >= 1 ? v.g << 8 : 0) | (mode >= 2 ? v.b << 16 : 0); }\n";
    
    fs << "void main() {\n";
    fs << "    tevReg[0] = uTevColor[0];\n";
    fs << "    tevReg[1] = uTevColor[1];\n";
    fs << "    tevReg[2] = uTevColor[2];\n";
    fs << "    tevReg[3] = uTevColor[3];\n";
    
    uint8_t numTevs = state.numTevStages;
    if (numTevs == 0) numTevs = 1;
    
    for (int i = 0; i < numTevs; ++i) {
        const auto& stage = state.tevStages[i];
        fs << "    // TEV Stage " << i << "\n    {\n";

        if (stage.colorChan == 0) fs << "    rasColor = vColor0;\n";
        else if (stage.colorChan == 1) fs << "    rasColor = vColor1;\n";
        else fs << "    rasColor = vec4(0.0);\n";

        if (stage.texMap != 0xFF) {
            // GX scales coordinates in texels before sampling. A coordinate
            // can be shared by textures of different dimensions.
            fs << "    vec2 texSize = max(vec2(textureSize(uTex" << (int)stage.texMap << ", 0)) * uTexShrink[" << (int)stage.texMap << "], vec2(1.0));\n";
            fs << "    vec2 coordScale = mix(texSize, uTexCoordScale[" << (int)stage.texCoord
               << "], greaterThan(uTexCoordScale[" << (int)stage.texCoord << "], vec2(0.0)));\n";
            fs << "    texColor = textureProj(uTex" << (int)stage.texMap
               << ", vec3(vTex" << (int)stage.texCoord << ".xy * coordScale / texSize, vTex"
               << (int)stage.texCoord << ".z));\n";
        } else {
            fs << "    texColor = vec4(1.0);\n";
        }
        
        // Each stage selects independent raster and texture swap tables.
        auto swap_expr = [&](unsigned table) {
            uint32_t lo = state.bp[0xF6 + table * 2];
            uint32_t hi = state.bp[0xF7 + table * 2];
            const char* channels = "rgba";
            std::string result;
            for (unsigned c : {lo & 3u, (lo >> 2) & 3u, hi & 3u, (hi >> 2) & 3u})
                result += channels[c];
            return result;
        };
        uint32_t alpha_env = state.bp[0xC1 + 2 * i];
        fs << "    rasColor = rasColor." << swap_expr(alpha_env & 3) << ";\n";
        fs << "    texColor = texColor." << swap_expr((alpha_env >> 2) & 3) << ";\n";
        uint32_t ksel_reg = state.bp[0xF6 + (i / 2)];
        int kcsel = 0, kasel = 0;
        if ((i % 2) == 0) {
            kcsel = (ksel_reg >> 4) & 0x1F;
            kasel = (ksel_reg >> 9) & 0x1F;
        } else {
            kcsel = (ksel_reg >> 14) & 0x1F;
            kasel = (ksel_reg >> 19) & 0x1F;
        }
        
        auto get_konst_color = [&](int kc) -> std::string {
            if (kc <= 0x07) {
                
                char buf[32];
                std::snprintf(buf, sizeof(buf), "vec3(%.6f)", (8 - kc) / 8.0f);
                return std::string(buf);
            } else if (kc >= 0x0C && kc <= 0x0F) {
                return "uTevKColor[" + std::to_string(kc - 0x0C) + "].rgb";
            } else if (kc >= 0x10 && kc <= 0x1F) {
                int idx = (kc - 0x10) % 4;
                int comp = (kc - 0x10) / 4;
                const char* comps[] = {"r", "g", "b", "a"};
                return "vec3(uTevKColor[" + std::to_string(idx) + "]." + comps[comp] + ")";
            }
            return "vec3(0.0)";
        };

        auto get_konst_alpha = [&](int ka) -> std::string {
            if (ka <= 0x07) {
                
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%.6f", (8 - ka) / 8.0f);
                return std::string(buf);
            } else if (ka >= 0x10 && ka <= 0x1F) {
                int idx = (ka - 0x10) % 4;
                int comp = (ka - 0x10) / 4;
                const char* comps[] = {"r", "g", "b", "a"};
                return "uTevKColor[" + std::to_string(idx) + "]." + comps[comp];
            }
            return "0.0";
        };
        std::string kc_str = get_konst_color(kcsel);
        std::string ka_str = get_konst_alpha(kasel);
        
        fs << "    vec3 cIn[4];\n";
        auto map_color_input = [&](int in_idx, int arg) {
            switch(arg) {
                case 0: fs << "    cIn[" << in_idx << "] = tevReg[0].rgb;\n"; break;
                case 1: fs << "    cIn[" << in_idx << "] = vec3(tevReg[0].a);\n"; break;
                case 2: fs << "    cIn[" << in_idx << "] = tevReg[1].rgb;\n"; break;
                case 3: fs << "    cIn[" << in_idx << "] = vec3(tevReg[1].a);\n"; break;
                case 4: fs << "    cIn[" << in_idx << "] = tevReg[2].rgb;\n"; break;
                case 5: fs << "    cIn[" << in_idx << "] = vec3(tevReg[2].a);\n"; break;
                case 6: fs << "    cIn[" << in_idx << "] = tevReg[3].rgb;\n"; break;
                case 7: fs << "    cIn[" << in_idx << "] = vec3(tevReg[3].a);\n"; break;
                case 8: fs << "    cIn[" << in_idx << "] = texColor.rgb;\n"; break;
                case 9: fs << "    cIn[" << in_idx << "] = vec3(texColor.a);\n"; break;
                case 10: fs << "    cIn[" << in_idx << "] = rasColor.rgb;\n"; break;
                case 11: fs << "    cIn[" << in_idx << "] = vec3(rasColor.a);\n"; break;
                case 12: fs << "    cIn[" << in_idx << "] = vec3(1.0);\n"; break;
                case 13: fs << "    cIn[" << in_idx << "] = vec3(0.5);\n"; break;
                case 14: fs << "    cIn[" << in_idx << "] = " << kc_str << ";\n"; break; 
                case 15: fs << "    cIn[" << in_idx << "] = vec3(0.0);\n"; break;
                default: fs << "    cIn[" << in_idx << "] = vec3(0.0);\n"; break;
            }
        };
        map_color_input(0, stage.colorInA);
        map_color_input(1, stage.colorInB);
        map_color_input(2, stage.colorInC);
        map_color_input(3, stage.colorInD);
        
        fs << "    vec3 cOut;\n";
        if (stage.colorBias == 3) {
            // Compare modes use the scale bits for R8, GR16, BGR24 or RGB8.
            fs << "    ivec3 cA = tev8(cIn[0]), cB = tev8(cIn[1]), cC = tev8(cIn[2]);\n";
            const char* op = stage.colorOp ? "==" : ">";
            if (stage.colorScale == 3) {
                fs << "    vec3 cMatch = vec3(" << (stage.colorOp ? "equal" : "greaterThan")
                   << "(cA, cB));\n";
            } else {
                fs << "    vec3 cMatch = (tevpack(cA, " << (int)stage.colorScale << ") "
                   << op << " tevpack(cB, " << (int)stage.colorScale
                   << ")) ? vec3(1.0) : vec3(0.0);\n";
            }
            fs << "    cOut = cIn[3] + cMatch * (vec3(cC) / 255.0);\n";
        } else {
            int bias = stage.colorBias == 1 ? 128 : (stage.colorBias == 2 ? -128 : 0);
            fs << "    cOut = vec3(tevRegular(tev8(cIn[0]), tev8(cIn[1]), tev8(cIn[2]), "
               << "tev11(cIn[3]), " << bias << ", " << (stage.colorOp ? "true" : "false")
               << ", " << (int)stage.colorScale << ")) / 255.0;\n";
        }
        if (stage.colorClamp) fs << "    cOut = clamp(cOut, 0.0, 1.0);\n";
        else fs << "    cOut = clamp(cOut, -1024.0 / 255.0, 1023.0 / 255.0);\n";

        fs << "    tevReg[" << (int)stage.colorRegId << "].rgb = cOut;\n";
        
        fs << "    float aIn[4];\n";
        auto map_alpha_input = [&](int in_idx, int arg) {
            switch(arg) {
                case 0: fs << "    aIn[" << in_idx << "] = tevReg[0].a;\n"; break;
                case 1: fs << "    aIn[" << in_idx << "] = tevReg[1].a;\n"; break;
                case 2: fs << "    aIn[" << in_idx << "] = tevReg[2].a;\n"; break;
                case 3: fs << "    aIn[" << in_idx << "] = tevReg[3].a;\n"; break;
                case 4: fs << "    aIn[" << in_idx << "] = texColor.a;\n"; break;
                case 5: fs << "    aIn[" << in_idx << "] = rasColor.a;\n"; break;
                case 6: fs << "    aIn[" << in_idx << "] = " << ka_str << ";\n"; break; 
                case 7: fs << "    aIn[" << in_idx << "] = 0.0;\n"; break;
                default: fs << "    aIn[" << in_idx << "] = 0.0;\n"; break;
            }
        };
        map_alpha_input(0, stage.alphaInA);
        map_alpha_input(1, stage.alphaInB);
        map_alpha_input(2, stage.alphaInC);
        map_alpha_input(3, stage.alphaInD);
        
        fs << "    float aOut;\n";
        if (stage.alphaBias == 3) {
            const char* op = stage.alphaOp ? "==" : ">";
            if (stage.alphaScale == 3) {
                fs << "    aOut = aIn[3] + ((tev8a(aIn[0]) " << op
                   << " tev8a(aIn[1])) ? float(tev8a(aIn[2])) / 255.0 : 0.0);\n";
            } else {
                fs << "    aOut = aIn[3] + ((tevpack(tev8(cIn[0]), " << (int)stage.alphaScale
                   << ") " << op << " tevpack(tev8(cIn[1]), " << (int)stage.alphaScale
                   << ")) ? float(tev8a(aIn[2])) / 255.0 : 0.0);\n";
            }
        } else {
            int bias = stage.alphaBias == 1 ? 128 : (stage.alphaBias == 2 ? -128 : 0);
            fs << "    aOut = float(tevRegularA(tev8a(aIn[0]), tev8a(aIn[1]), tev8a(aIn[2]), "
               << "tev11a(aIn[3]), " << bias << ", " << (stage.alphaOp ? "true" : "false")
               << ", " << (int)stage.alphaScale << ")) / 255.0;\n";
        }
        if (stage.alphaClamp) fs << "    aOut = clamp(aOut, 0.0, 1.0);\n";
        else fs << "    aOut = clamp(aOut, -1024.0 / 255.0, 1023.0 / 255.0);\n";

        fs << "    tevReg[" << (int)stage.alphaRegId << "].a = aOut;\n    }\n";
    }
    
    const auto &last = state.tevStages[numTevs - 1];
    fs << "    FragColor = vec4(tevReg[" << (int)last.colorRegId
       << "].rgb, tevReg[" << (int)last.alphaRegId << "].a);\n";

    
    // GX fog is applied to the final TEV RGB, before blending.
    fs << R"(
    if (uFogMode != 0) {
        int zc = int(clamp(gl_FragCoord.z * 16777216.0, 0.0, 16777215.0));
        float ze;
        if ((uFogMode & 8) != 0) {
            ze = uFogParams.x * float(zc) / 16777216.0;
        } else {
            float divisor = uFogParams.z - float(zc >> int(uFogParams.w));
            ze = abs(divisor) > 0.0 ? uFogParams.x * 16777216.0 / divisor :
                 (uFogParams.x > 0.0 ? 1.0e20 : (uFogParams.x < 0.0 ? -1.0e20 : 0.0));
        }
        if (uFogRangeInfo.y > 0.0) {
            float offset = 2.0 * gl_FragCoord.x / uFogRangeInfo.y - 1.0 - uFogRangeInfo.x;
            float index = clamp(9.0 - abs(offset) * 9.0, 0.0, 9.0);
            int lo = int(index), hi = min(lo + 1, 9);
            float k = mix(uFogRange[lo], uFogRange[hi], fract(index));
            if (k > 0.0) ze *= sqrt(offset * offset + k * k) / k;
        }
        float fog = clamp(ze - uFogParams.y, 0.0, 1.0);
        int mode = uFogMode & 7;
        if (mode == 4) fog = 1.0 - exp2(-8.0 * fog);
        else if (mode == 5) fog = 1.0 - exp2(-8.0 * fog * fog);
        else if (mode == 6) fog = exp2(-8.0 * (1.0 - fog));
        else if (mode == 7) fog = exp2(-8.0 * (1.0 - fog) * (1.0 - fog));
        float f = round(fog * 256.0);
        FragColor.rgb = floor((round(FragColor.rgb * 255.0) * (256.0 - f) +
                               uFogColor * f) / 256.0) / 255.0;
    }
)";

    if (std::getenv("NWII_FLATCOLOR"))
        fs << "    FragColor = vec4(1.0, 0.0, 0.0, 1.0);\n";

    

    {
        const auto& at = state.alphaTest;
        auto cmp = [&](uint8_t comp, uint8_t ref) -> std::string {
            char rb[32];
            std::snprintf(rb, sizeof(rb), "%.6f", ref / 255.0f);
            std::string r(rb);
            switch (comp) {
                case 0: return "false";
                case 1: return "FragColor.a < " + r;
                case 2: return "FragColor.a == " + r;
                case 3: return "FragColor.a <= " + r;
                case 4: return "FragColor.a > " + r;
                case 5: return "FragColor.a != " + r;
                case 6: return "FragColor.a >= " + r;
                default: return "true";
            }
        };
        bool disabled = (at.comp0 == 7 && at.comp1 == 7 && at.logic == 0) ||
                        std::getenv("NWII_NOALPHATEST") != nullptr;
        if (!disabled) {
            std::string a = cmp(at.comp0, at.ref0);
            std::string b = cmp(at.comp1, at.ref1);
            std::string test;
            switch (at.logic) {
                case 0: test = "(" + a + ") && (" + b + ")"; break;
                case 1: test = "(" + a + ") || (" + b + ")"; break;
                case 2: test = "((" + a + ") != (" + b + "))"; break;
                default: test = "((" + a + ") == (" + b + "))"; break;
            }
            fs << "    if (!(" << test << ")) discard;\n";
        }
    }
    
    fs << "}\n";
    shader.fragment_source = fs.str();
    
    return shader;
}

GeneralSettings SettingsFor(const GXState& state) {
    GeneralSettings g;
    g.stages = state.numTevStages ? state.numTevStages : 1;
    for (int i = 0; i < g.stages && i < 16; ++i) {
        const auto& s = state.tevStages[i];
        const uint32_t ksel = state.bp[0xF6 + i / 2] >> ((i & 1) ? 14 : 4);
        const int packed[4] = {(int)state.bp[0xC0 + 2 * i], (int)state.bp[0xC1 + 2 * i],
                               s.texMap | s.texCoord << 8 | s.colorChan << 16, (int)(ksel & 0x3FF)};
        std::memcpy(g.stage[i], packed, sizeof(packed));
    }
    for (int i = 0; i < 4; ++i) {
        const uint32_t lo = state.bp[0xF6 + i * 2], hi = state.bp[0xF7 + i * 2];
        const int from[4] = {int(lo & 3), int((lo >> 2) & 3), int(hi & 3), int((hi >> 2) & 3)};
        std::memcpy(g.swap[i], from, sizeof(from));
    }
    const auto& at = state.alphaTest;
    static const bool no_test = std::getenv("NWII_NOALPHATEST") != nullptr;
    if (!no_test) { g.alpha_test[0] = at.comp0; g.alpha_test[1] = at.comp1; g.alpha_test[2] = at.logic; }
    // Rounded as the exact shaders have it in their text.
    for (int i = 0; i < 2; ++i) {
        char text[32];
        std::snprintf(text, sizeof(text), "%.6f", (i ? at.ref1 : at.ref0) / 255.0f);
        g.alpha_ref[i] = (float)std::atof(text);
    }
    return g;
}

GeneratedShader GenerateGeneralShader() {
    // Everything around the stages is taken from an exact shader, so it cannot differ.
    static GXState plain{};
    plain.numTevStages = 1;
    plain.alphaTest = AlphaTest{};
    GeneratedShader shader = GenerateTEVShader(plain, 0x90);
    const std::string& exact = shader.fragment_source;
    const std::string before = exact.substr(0, exact.find("void main() {\n"));
    const std::string after = exact.substr(exact.find("    if (uFogMode != 0) {"));

    std::stringstream fs;
    fs << before << R"(
uniform int uStages;
uniform ivec4 uStage[16]; // colour and alpha settings, texture | coordinate << 8 | colour << 16, constants
uniform ivec4 uSwap[4];
uniform ivec4 uAlphaTest;
uniform vec2 uAlphaRef;
vec4 sampled(int map, vec3 at, vec2 given) {
    vec2 size, scale;
    switch (map) {
)";
    for (int i = 0; i < 8; ++i)
        fs << "    case " << i << ": size = max(vec2(textureSize(uTex" << i << ", 0)) * uTexShrink[" << i
           << "], vec2(1.0)); scale = mix(size, given, greaterThan(given, vec2(0.0)));\n"
           << "        return textureProj(uTex" << i << ", vec3(at.xy * scale / size, at.z));\n";
    fs << R"(    }
    return vec4(1.0);
}
vec3 constantColor(int k) {
    if (k <= 7) return vec3(float(8 - k) / 8.0);
    if (k >= 16) return vec3(uTevKColor[(k - 16) & 3][(k - 16) >> 2]);
    return k >= 12 ? uTevKColor[k - 12].rgb : vec3(0.0);
}
float constantAlpha(int k) {
    if (k <= 7) return float(8 - k) / 8.0;
    return k >= 16 ? uTevKColor[(k - 16) & 3][(k - 16) >> 2] : 0.0;
}
vec3 colorInput(int n, vec3 constant) {
    if (n < 8) return (n & 1) != 0 ? vec3(tevReg[n >> 1].a) : tevReg[n >> 1].rgb;
    switch (n) {
    case 8: return texColor.rgb;
    case 9: return vec3(texColor.a);
    case 10: return rasColor.rgb;
    case 11: return vec3(rasColor.a);
    case 12: return vec3(1.0);
    case 13: return vec3(0.5);
    case 14: return constant;
    }
    return vec3(0.0);
}
float alphaInput(int n, float constant) {
    if (n < 4) return tevReg[n].a;
    return n == 4 ? texColor.a : n == 5 ? rasColor.a : n == 6 ? constant : 0.0;
}
bool passes(int how, float ref) {
    switch (how) {
    case 0: return false;
    case 1: return FragColor.a < ref;
    case 2: return FragColor.a == ref;
    case 3: return FragColor.a <= ref;
    case 4: return FragColor.a > ref;
    case 5: return FragColor.a != ref;
    case 6: return FragColor.a >= ref;
    }
    return true;
}
void main() {
    vec3 coords[8] = vec3[8](vTex0, vTex1, vTex2, vTex3, vTex4, vTex5, vTex6, vTex7);
    for (int i = 0; i < 4; ++i) tevReg[i] = uTevColor[i];
    int lastC = 0, lastA = 0;
    for (int i = 0; i < uStages; ++i) {
        int c = uStage[i].x, a = uStage[i].y, order = uStage[i].z, constants = uStage[i].w;
        int channel = order >> 16;
        vec4 ras = channel == 0 ? vColor0 : channel == 1 ? vColor1 : vec4(0.0);
        int coord = (order >> 8) & 7;
        vec4 tex = sampled(order & 255, coords[coord], uTexCoordScale[coord]);
        ivec4 w = uSwap[a & 3];
        rasColor = vec4(ras[w.x], ras[w.y], ras[w.z], ras[w.w]);
        w = uSwap[(a >> 2) & 3];
        texColor = vec4(tex[w.x], tex[w.y], tex[w.z], tex[w.w]);
        vec3 kc = constantColor(constants & 31);
        float ka = constantAlpha(constants >> 5);

        vec3 cA = colorInput((c >> 12) & 15, kc), cB = colorInput((c >> 8) & 15, kc);
        vec3 cC = colorInput((c >> 4) & 15, kc), cD = colorInput(c & 15, kc), cOut;
        int bias = (c >> 16) & 3, scale = (c >> 20) & 3;
        bool op = (c & 0x40000) != 0;
        if (bias == 3) {
            ivec3 x = tev8(cA), y = tev8(cB);
            vec3 match;
            if (scale == 3) match = op ? vec3(equal(x, y)) : vec3(greaterThan(x, y));
            else {
                int p = tevpack(x, scale), q = tevpack(y, scale);
                match = (op ? p == q : p > q) ? vec3(1.0) : vec3(0.0);
            }
            cOut = cD + match * (vec3(tev8(cC)) / 255.0);
        } else {
            cOut = vec3(tevRegular(tev8(cA), tev8(cB), tev8(cC), tev11(cD),
                                   bias == 1 ? 128 : bias == 2 ? -128 : 0, op, scale)) / 255.0;
        }
        cOut = (c & 0x80000) != 0 ? clamp(cOut, 0.0, 1.0) : clamp(cOut, -1024.0 / 255.0, 1023.0 / 255.0);
        lastC = (c >> 22) & 3;
        tevReg[lastC].rgb = cOut;

        float aA = alphaInput((a >> 13) & 7, ka), aB = alphaInput((a >> 10) & 7, ka);
        float aC = alphaInput((a >> 7) & 7, ka), aD = alphaInput((a >> 4) & 7, ka), aOut;
        bias = (a >> 16) & 3; scale = (a >> 20) & 3; op = (a & 0x40000) != 0;
        if (bias == 3) {
            int p = scale == 3 ? tev8a(aA) : tevpack(tev8(cA), scale);
            int q = scale == 3 ? tev8a(aB) : tevpack(tev8(cB), scale);
            aOut = aD + ((op ? p == q : p > q) ? float(tev8a(aC)) / 255.0 : 0.0);
        } else {
            aOut = float(tevRegularA(tev8a(aA), tev8a(aB), tev8a(aC), tev11a(aD),
                                     bias == 1 ? 128 : bias == 2 ? -128 : 0, op, scale)) / 255.0;
        }
        aOut = (a & 0x80000) != 0 ? clamp(aOut, 0.0, 1.0) : clamp(aOut, -1024.0 / 255.0, 1023.0 / 255.0);
        lastA = (a >> 22) & 3;
        tevReg[lastA].a = aOut;
    }
    FragColor = vec4(tevReg[lastC].rgb, tevReg[lastA].a);
)" << after.substr(0, after.rfind('}')) << R"(
    bool p = passes(uAlphaTest.x, uAlphaRef.x), q = passes(uAlphaTest.y, uAlphaRef.y);
    if (!(uAlphaTest.z == 0 ? p && q : uAlphaTest.z == 1 ? p || q : uAlphaTest.z == 2 ? p != q : p == q)) discard;
}
)";
    shader.fragment_source = fs.str();
    return shader;
}

}
