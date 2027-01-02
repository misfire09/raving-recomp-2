#pragma once
// Leaves out OpenGL calls that would set what is already set. A crowd on screen is
// thousands of small draws, and the driver pays for each setting sent again.
// Include after glad, in renderer_gl.cpp only. Everything that file sets passes through
// here, so what reaches OpenGL stays exactly the same; code elsewhere may change settings
// between pictures, hence forget() at the start of each.
#include <glad/glad.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace nwii::runtime::gx {
bool g_plain_draws = false; // the old way, for comparing pictures in a test
namespace gl_filter {

inline std::array<int, 5> caps;
inline std::array<std::array<uint64_t, 4>, 9> settings;
inline std::array<bool, 9> known;
inline GLuint program = 0;
inline bool program_known = false;
struct Value { uint16_t size = 0; uint8_t bytes[128]; };
inline std::unordered_map<GLuint, std::vector<Value>> values; // a program keeps its own
inline std::vector<Value>* current = nullptr;

inline void forget() {
  caps.fill(-1);
  known.fill(false);
  program_known = false;
  current = nullptr;
}

inline bool same(int which, uint64_t a, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0) {
  const std::array<uint64_t, 4> now{a, b, c, d};
  if (!g_plain_draws && known[which] && settings[which] == now) return true;
  settings[which] = now;
  known[which] = true;
  return false;
}

inline void cap(GLenum name, int on) {
  const int i = name == GL_BLEND ? 0 : name == GL_CULL_FACE ? 1 : name == GL_DEPTH_TEST ? 2
      : name == GL_SCISSOR_TEST ? 3 : name == GL_COLOR_LOGIC_OP ? 4 : -1;
  if (i >= 0) {
    if (!g_plain_draws && caps[i] == on) return;
    caps[i] = on;
  }
  if (on) glad_glEnable(name); else glad_glDisable(name);
}

inline void use(GLuint p) {
  if (g_plain_draws || !program_known || program != p) glad_glUseProgram(p);
  program = p;
  program_known = true;
  current = &values[p];
}

// True when the current program already holds these bytes at this place.
inline bool held(GLint at, const void* data, size_t size) {
  if (at < 0 || g_plain_draws) {
    if (at >= 0 && current && (size_t)at < current->size()) (*current)[at].size = 0;
    return at < 0;
  }
  if (!current || at >= 1024 || size > sizeof(Value::bytes)) return false;
  if ((size_t)at >= current->size()) current->resize(at + 1);
  Value& v = (*current)[at];
  if (v.size == size && !std::memcmp(v.bytes, data, size)) return true;
  v.size = (uint16_t)size;
  std::memcpy(v.bytes, data, size);
  return false;
}

inline void uniform1i(GLint at, GLint a) { if (!held(at, &a, 4)) glad_glUniform1i(at, a); }
inline void uniform2f(GLint at, float a, float b) { const float v[] = {a, b}; if (!held(at, v, 8)) glad_glUniform2f(at, a, b); }
inline void uniform3f(GLint at, float a, float b, float c) { const float v[] = {a, b, c}; if (!held(at, v, 12)) glad_glUniform3f(at, a, b, c); }
inline void uniform4f(GLint at, float a, float b, float c, float d) { const float v[] = {a, b, c, d}; if (!held(at, v, 16)) glad_glUniform4f(at, a, b, c, d); }
inline void uniform1fv(GLint at, GLsizei n, const float* v) { if (!held(at, v, n * 4)) glad_glUniform1fv(at, n, v); }
inline void uniform2fv(GLint at, GLsizei n, const float* v) { if (!held(at, v, n * 8)) glad_glUniform2fv(at, n, v); }
inline void uniform3fv(GLint at, GLsizei n, const float* v) { if (!held(at, v, n * 12)) glad_glUniform3fv(at, n, v); }
inline void uniform4fv(GLint at, GLsizei n, const float* v) { if (!held(at, v, n * 16)) glad_glUniform4fv(at, n, v); }
inline void uniform1iv(GLint at, GLsizei n, const GLint* v) { if (!held(at, v, n * 4)) glad_glUniform1iv(at, n, v); }
inline void matrix4(GLint at, GLsizei n, GLboolean t, const float* v) { if (!held(at, v, n * 64)) glad_glUniformMatrix4fv(at, n, t, v); }

} // namespace gl_filter
} // namespace nwii::runtime::gx

#undef glEnable
#undef glDisable
#undef glDepthMask
#undef glDepthFunc
#undef glColorMask
#undef glBlendFunc
#undef glBlendEquation
#undef glLogicOp
#undef glCullFace
#undef glFrontFace
#undef glScissor
#undef glUseProgram
#undef glUniform1i
#undef glUniform2f
#undef glUniform3f
#undef glUniform4f
#undef glUniform1fv
#undef glUniform2fv
#undef glUniform3fv
#undef glUniform4fv
#undef glUniform1iv
#undef glUniformMatrix4fv
#define NWII_FILTER ::nwii::runtime::gx::gl_filter
#define glEnable(c) NWII_FILTER::cap(c, 1)
#define glDisable(c) NWII_FILTER::cap(c, 0)
#define glDepthMask(a) do { const GLboolean a_ = (a); if (!NWII_FILTER::same(0, a_)) glad_glDepthMask(a_); } while (0)
#define glDepthFunc(a) do { const GLenum a_ = (a); if (!NWII_FILTER::same(1, a_)) glad_glDepthFunc(a_); } while (0)
#define glColorMask(r, g, b, a) do { const GLboolean r_ = (r), g_ = (g), b_ = (b), a_ = (a); if (!NWII_FILTER::same(2, r_, g_, b_, a_)) glad_glColorMask(r_, g_, b_, a_); } while (0)
#define glBlendFunc(a, b) do { const GLenum a_ = (a), b_ = (b); if (!NWII_FILTER::same(3, a_, b_)) glad_glBlendFunc(a_, b_); } while (0)
#define glBlendEquation(a) do { const GLenum a_ = (a); if (!NWII_FILTER::same(4, a_)) glad_glBlendEquation(a_); } while (0)
#define glLogicOp(a) do { const GLenum a_ = (a); if (!NWII_FILTER::same(5, a_)) glad_glLogicOp(a_); } while (0)
#define glCullFace(a) do { const GLenum a_ = (a); if (!NWII_FILTER::same(6, a_)) glad_glCullFace(a_); } while (0)
#define glFrontFace(a) do { const GLenum a_ = (a); if (!NWII_FILTER::same(7, a_)) glad_glFrontFace(a_); } while (0)
#define glScissor(x, y, w, h) do { const GLint x_ = (x), y_ = (y); const GLsizei w_ = (w), h_ = (h); if (!NWII_FILTER::same(8, (uint32_t)x_, (uint32_t)y_, (uint32_t)w_, (uint32_t)h_)) glad_glScissor(x_, y_, w_, h_); } while (0)
#define glUseProgram(p) NWII_FILTER::use(p)
#define glUniform1i(...) NWII_FILTER::uniform1i(__VA_ARGS__)
#define glUniform2f(...) NWII_FILTER::uniform2f(__VA_ARGS__)
#define glUniform3f(...) NWII_FILTER::uniform3f(__VA_ARGS__)
#define glUniform4f(...) NWII_FILTER::uniform4f(__VA_ARGS__)
#define glUniform1fv(...) NWII_FILTER::uniform1fv(__VA_ARGS__)
#define glUniform2fv(...) NWII_FILTER::uniform2fv(__VA_ARGS__)
#define glUniform3fv(...) NWII_FILTER::uniform3fv(__VA_ARGS__)
#define glUniform4fv(...) NWII_FILTER::uniform4fv(__VA_ARGS__)
#define glUniform1iv(...) NWII_FILTER::uniform1iv(__VA_ARGS__)
#define glUniformMatrix4fv(...) NWII_FILTER::matrix4(__VA_ARGS__)
