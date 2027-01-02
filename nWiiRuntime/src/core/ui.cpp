#include "runtime/ui.h"
#include "runtime/ui_font.h"
#include <glad/glad.h>
#include <cstdio>
#include <vector>

namespace nwii::runtime::ui {
namespace {
GLuint program = 0, vao = 0, vbo = 0, atlas = 0, stream = 0;
struct Saved {
    GLint program, vao, buffer, active, texture, sampler, unpack, unpack_buffer, viewport[4], draw_fb;
    GLint src_rgb, dst_rgb, src_a, dst_a, eq_rgb, eq_a;
    GLboolean blend, depth, cull, scissor, logic, stencil, mask[4];
} saved;

GLuint compile(GLenum type, const char* source) {
    const GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &source, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[512]; glGetShaderInfoLog(s, sizeof(log), nullptr, log); std::printf("[UI] %s\n", log); }
    return s;
}
GLuint make_texture(GLint format, int w, int h, GLenum layout, const void* data) {
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, format, w, h, 0, layout, GL_UNSIGNED_BYTE, data);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}
void create() {
    program = glCreateProgram();
    const GLuint v = compile(GL_VERTEX_SHADER,
        "#version 330 core\nlayout(location=0) in vec2 p; layout(location=1) in vec2 t; layout(location=2) in vec4 c;\n"
        "out vec2 uv; out vec4 col; void main() { uv = t; col = c; gl_Position = vec4(p, 0, 1); }");
    const GLuint f = compile(GL_FRAGMENT_SHADER,
        "#version 330 core\nin vec2 uv; in vec4 col; out vec4 o; uniform sampler2D s; uniform int kind;\n"
        "void main() { if (kind == 0) o = col; else if (kind == 1) o = vec4(col.rgb, col.a * texture(s, uv).r);\n"
        "else o = vec4(texture(s, uv).rgb, 1); }");
    glAttachShader(program, v); glAttachShader(program, f);
    glLinkProgram(program);
    glDeleteShader(v); glDeleteShader(f);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "s"), 0);
    glGenVertexArrays(1, &vao); glGenBuffers(1, &vbo);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    for (int i = 0; i < 3; ++i) glEnableVertexAttribArray(i);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 32, (void*)0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 32, (void*)8);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 32, (void*)16);
    std::vector<uint8_t> pixels;
    pixels.reserve((size_t)kAtlasWidth * kAtlasHeight);
    for (size_t i = 0; i < sizeof(kAtlas); ++i)
        if (kAtlas[i]) pixels.push_back(kAtlas[i]);
        else pixels.insert(pixels.end(), kAtlas[++i], 0);
    pixels.resize((size_t)kAtlasWidth * kAtlasHeight);
    atlas = make_texture(GL_R8, kAtlasWidth, kAtlasHeight, GL_RED, pixels.data());
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
}
}

void Canvas::begin(int w, int h) {
    pw_ = w > 0 ? w : 1; ph_ = h > 0 ? h : 1;
    width_ = 480.f * pw_ / ph_;
    glGetIntegerv(GL_CURRENT_PROGRAM, &saved.program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &saved.vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &saved.buffer);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &saved.active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &saved.texture);
    glGetIntegerv(GL_SAMPLER_BINDING, &saved.sampler);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &saved.unpack);
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &saved.unpack_buffer);
    glGetIntegerv(GL_VIEWPORT, saved.viewport);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &saved.draw_fb);
    glGetIntegerv(GL_BLEND_SRC_RGB, &saved.src_rgb); glGetIntegerv(GL_BLEND_DST_RGB, &saved.dst_rgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &saved.src_a); glGetIntegerv(GL_BLEND_DST_ALPHA, &saved.dst_a);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &saved.eq_rgb); glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &saved.eq_a);
    saved.blend = glIsEnabled(GL_BLEND); saved.depth = glIsEnabled(GL_DEPTH_TEST); saved.cull = glIsEnabled(GL_CULL_FACE);
    saved.scissor = glIsEnabled(GL_SCISSOR_TEST); saved.logic = glIsEnabled(GL_COLOR_LOGIC_OP); saved.stencil = glIsEnabled(GL_STENCIL_TEST);
    glGetBooleanv(GL_COLOR_WRITEMASK, saved.mask);

    glBindSampler(0, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    if (!program) create();
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glViewport(0, 0, pw_, ph_);
    glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_SCISSOR_TEST);
    glDisable(GL_COLOR_LOGIC_OP); glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(program);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
}

void Canvas::end() {
    auto put = [](GLenum what, GLboolean on) { on ? glEnable(what) : glDisable(what); };
    put(GL_BLEND, saved.blend); put(GL_DEPTH_TEST, saved.depth); put(GL_CULL_FACE, saved.cull);
    put(GL_SCISSOR_TEST, saved.scissor); put(GL_COLOR_LOGIC_OP, saved.logic); put(GL_STENCIL_TEST, saved.stencil);
    glColorMask(saved.mask[0], saved.mask[1], saved.mask[2], saved.mask[3]);
    glBlendFuncSeparate(saved.src_rgb, saved.dst_rgb, saved.src_a, saved.dst_a);
    glBlendEquationSeparate(saved.eq_rgb, saved.eq_a);
    glViewport(saved.viewport[0], saved.viewport[1], saved.viewport[2], saved.viewport[3]);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)saved.draw_fb);
    glPixelStorei(GL_UNPACK_ALIGNMENT, saved.unpack);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)saved.unpack_buffer);
    glBindTexture(GL_TEXTURE_2D, (GLuint)saved.texture);
    glBindSampler(0, (GLuint)saved.sampler);
    glActiveTexture((GLenum)saved.active);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)saved.buffer);
    glBindVertexArray((GLuint)saved.vao);
    glUseProgram((GLuint)saved.program);
}

namespace {
void submit(const std::vector<float>& data, int kind, GLuint texture) {
    if (data.empty()) return;
    static const GLint where = glGetUniformLocation(program, "kind");
    glUniform1i(where, kind);
    glBindTexture(GL_TEXTURE_2D, texture);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(data.size() * 4), data.data(), GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(data.size() / 8));
}
void add(std::vector<float>& d, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, Color c) {
    const float p[6][4] = {{x0, y0, u0, v0}, {x1, y0, u1, v0}, {x1, y1, u1, v1}, {x0, y0, u0, v0}, {x1, y1, u1, v1}, {x0, y1, u0, v1}};
    for (auto& v : p) for (float f : {v[0], v[1], v[2], v[3], c.r, c.g, c.b, c.a}) d.push_back(f);
}
}

void Canvas::box(float x, float y, float w, float h, Color c) {
    std::vector<float> d;
    auto X = [&](float v) { return v / width_ * 2 - 1; };
    auto Y = [&](float v) { return 1 - v / 240.f; };
    add(d, X(x), Y(y), X(x + w), Y(y + h), 0, 0, 0, 0, c);
    submit(d, 0, 0);
}

float Canvas::measure(float size, const std::string& s) {
    int w = 0;
    for (char c : s) w += kGlyphs[c >= 32 && c < 127 ? c - 32 : '?' - 32].w;
    return w * size / kGlyphHeight;
}

float Canvas::text(float x, float y, float size, const std::string& s, Color c) {
    std::vector<float> d;
    // Start on a whole pixel, which keeps small text sharp.
    const float unit = ph_ / 480.f, scale = size / kGlyphHeight;
    x = (float)(int)(x * unit + 0.5f) / unit; y = (float)(int)(y * unit + 0.5f) / unit;
    const float start = x;
    for (char ch : s) {
        const Glyph& g = kGlyphs[ch >= 32 && ch < 127 ? ch - 32 : '?' - 32];
        add(d, x / width_ * 2 - 1, 1 - y / 240.f, (x + g.w * scale) / width_ * 2 - 1, 1 - (y + size) / 240.f,
            (float)g.x / kAtlasWidth, (float)g.y / kAtlasHeight, (float)(g.x + g.w) / kAtlasWidth,
            (float)(g.y + kGlyphHeight) / kAtlasHeight, c);
        x += g.w * scale;
    }
    submit(d, 1, atlas);
    return x - start;
}

void Canvas::picture(const uint8_t* rgba, bool changed, int x, int y, int w, int h) {
    if (!stream) stream = make_texture(GL_RGBA8, 640, 480, GL_RGBA, nullptr);
    glBindTexture(GL_TEXTURE_2D, stream);
    if (changed && rgba) glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 640, 480, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    std::vector<float> d;
    add(d, x * 2.f / pw_ - 1, 1 - y * 2.f / ph_, (x + w) * 2.f / pw_ - 1, 1 - (y + h) * 2.f / ph_, 0, 0, 1, 1, {1, 1, 1, 1});
    submit(d, 2, stream);
}

Canvas& canvas() { static Canvas c; return c; }
}
