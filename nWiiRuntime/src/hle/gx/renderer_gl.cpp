#include "runtime/cpu_context.h"
#include "runtime/movie_audio.h"
#include "runtime/gx/fifo_parser.h"
#include "runtime/gx/renderer.h"
#include "runtime/gx/tev_shader_gen.h"
#include "runtime/gx/texcoord.h"
#include "runtime/gx_state.h"
#include "runtime/texture_cache_gl.h"
#include "runtime/button_art.h"
#include "runtime/program_cache.h"
#include "runtime/widescreen.h"
#include <cstdio>
#include <cstdlib>
static bool nwii_video_commands_enabled() { static const bool enabled = std::getenv("NWII_VIDEO_COMMANDS") != nullptr; return enabled; }
static bool nwii_video_draws_enabled() { static const bool enabled = std::getenv("NWII_VIDEO_DRAWS") != nullptr; return enabled; }
static bool nwii_tev_video_trace_enabled() { static const bool enabled = std::getenv("NWII_TEV_VIDEO_TRACE") != nullptr; return enabled; }
#include <cstring>
#include <glad/glad.h>
#include <string>
#include <unordered_map>
#include <vector>
#include <array>
#include <algorithm>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <SDL.h>
#include "gl_filter.h"

namespace nwii::runtime {
extern MMU *g_mmu;
extern CPUContext *g_ctx_ptr;
} // namespace nwii::runtime

void GX_GetClearColor(unsigned char rgba[4]);

namespace nwii::runtime::gx {

// The picture is drawn this many times larger than the Wii's 640x480.
int g_picture_scale = 1;
#define PS g_picture_scale

// Keep the GPU image made by GXCopyDisp alive after the EFB is cleared.
// VI may switch between multiple guest display buffers.
struct DisplayCopy { GLuint texture = 0, framebuffer = 0; uint32_t address = 0; int width = 0, height = 0; bool skipped = false; };
static std::array<DisplayCopy, 8> s_display_copies{};
static size_t s_latest_display = 0, s_next_display = 0;
static unsigned s_draws_since_display = 0;

struct PixelSummary { size_t nonblack = 0; uint32_t hash = 2166136261u; };
static PixelSummary SummarizePixels(const std::vector<unsigned char>& pixels) {
  PixelSummary result;
  for (size_t i = 0; i < pixels.size(); i += 4) {
    if (pixels[i] | pixels[i+1] | pixels[i+2]) ++result.nonblack;
    for (int c = 0; c < 3; ++c) result.hash = (result.hash ^ pixels[i+c]) * 16777619u;
  }
  return result;
}

static void SaveDisplayCopy(uint32_t address, unsigned x, unsigned y, unsigned w, unsigned h) {
  if (!address || !w || !h || x + w > 640 || y + h > 480) return;
  const unsigned bottom = (480 - y - h) * PS;
  x *= PS; y *= PS; w *= PS; h *= PS;
  size_t index = s_display_copies.size();
  for (size_t i = 0; i < s_display_copies.size(); ++i)
    if (s_display_copies[i].address == address) { index = i; break; }
  if (index == s_display_copies.size()) {
    index = s_next_display;
    s_next_display = (s_next_display + 1) % s_display_copies.size();
  }
  auto& copy = s_display_copies[index];
  if (!copy.texture) glGenTextures(1, &copy.texture);
  if (!copy.framebuffer) glGenFramebuffers(1, &copy.framebuffer);
  bool allocate = copy.width != (int)w || copy.height != (int)h || !copy.address;
  GLint texture = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
  static const bool pixel_trace = std::getenv("NWII_PIXEL_TRACE") != nullptr;
  static unsigned copy_number = 0;
  unsigned number = copy_number++;
  bool sample = pixel_trace && (number < 6 || (number % 120 == 0 && number <= 2400));
  std::vector<unsigned char> source;
  if (sample) {
    source.resize((size_t)w * h * 4);
    glReadPixels(x, bottom, w, h, GL_RGBA, GL_UNSIGNED_BYTE, source.data());
  }
  glBindTexture(GL_TEXTURE_2D, copy.texture);
  if (allocate) {
    glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, x, bottom, w, h, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  } else {
    // Reuse storage for repeated copies into the same display buffer.
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, x, bottom, w, h);
  }
  glBindTexture(GL_TEXTURE_2D, (GLuint)texture);
  bool complete = true;
  if (allocate || sample) {
    GLint read_fb = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fb);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, copy.framebuffer);
    if (allocate) {
      glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, copy.texture, 0);
      complete = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    }
    if (sample && complete) {
      std::vector<unsigned char> copied(source.size());
      glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, copied.data());
      auto a = SummarizePixels(source), b = SummarizePixels(copied);
      fprintf(stderr, "[Pixel trace] copy=%u addr=%08x size=%ux%u draws=%u source=%zu/%08x copied=%zu/%08x\n",
              number, address, w, h, s_draws_since_display, a.nonblack, a.hash, b.nonblack, b.hash);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_fb);
  }
  if (!complete) return;
  s_draws_since_display = 0;
  copy.address = address; copy.width = (int)w; copy.height = (int)h; copy.skipped = false;
  s_latest_display = index;
  static const bool trace = std::getenv("NWII_DISPLAY_TRACE") != nullptr;
  static unsigned count = 0;
  if (trace && (count++ < 12 || count % 300 == 0))
    fprintf(stderr, "[Display copy] addr=%08x size=%ux%u\n", address, w, h);
}

bool GetDisplayCopy(uint32_t address, uint32_t* framebuffer, int* width, int* height) {
  const DisplayCopy* copy = nullptr;
  uint32_t physical = address & 0x3fffffffu;
  for (const auto& item : s_display_copies)
    if (item.address && item.address == physical) { copy = &item; break; }
  // A buffer whose frame was dropped still holds an older picture: show the newest one.
  if (!copy || copy->skipped) copy = &s_display_copies[s_latest_display];
  if (!copy->address) return false;
  static const bool trace = std::getenv("NWII_PIXEL_TRACE") != nullptr;
  static uint32_t last_requested = 0xffffffffu, last_selected = 0xffffffffu;
  static unsigned presents = 0;
  if (trace && (presents++ < 12 || ((physical != last_requested || copy->address != last_selected) && presents <= 120))) {
    fprintf(stderr, "[Present trace] requested=%08x selected=%08x latest=%08x\n",
            physical, copy->address, s_display_copies[s_latest_display].address);
    last_requested = physical; last_selected = copy->address;
  }
  *framebuffer = copy->framebuffer; *width = copy->width; *height = copy->height;
  return true;
}

static bool gx_trace() {
  static bool t = std::getenv("NWII_GXTRACE") != nullptr;
  return t;
}

struct GLShader {
  GLuint id;
  GLint uTex[8];
  GLint uTexMtx[8];
  GLint uTevKColor;
  GLint uTevColor;
  GLint uTexCoordScale;
  GLint uTexShrink;
  GLint uProjMtx;
  GLint uMatColor, uAmbColor, uChanCtrl;
  GLint uLightCol, uLightPos, uLightDir, uLightCosAtt, uLightDistAtt;
  GLint uFogMode, uFogParams, uFogColor, uFogRangeInfo, uFogRange;
  uint64_t awaited; // still being built; until then the general shader draws
};
static std::unordered_map<uint64_t, GLShader> s_shader_cache;
// How much larger than the game thinks each unit's texture is, inverted.
static float s_texture_shrink[8] = {1, 1, 1, 1, 1, 1, 1, 1};
static std::unordered_map<GLuint, int> s_copy_scale;

uint64_t g_stat_hash0 = 0;
uint64_t g_stat_shaders = 0;

struct BatchVertex {
  float x, y, z;
  float r, g, b, a;
  float r1, g1, b1, a1;
  float tex[8][3];
  float nx, ny, nz;
};

static std::vector<BatchVertex> s_batch;
static std::vector<uint32_t> s_indices;
static GLuint s_ibo = 0;
static float s_proj[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
static GLuint s_vao = 0, s_vbo = 0;
static GLShader s_active_shader = {0};

static GLuint CompileShader(const char *vs, const char *fs) {
  GLuint v = glCreateShader(GL_VERTEX_SHADER);
  glShaderSource(v, 1, &vs, nullptr);
  glCompileShader(v);

  GLuint f = glCreateShader(GL_FRAGMENT_SHADER);
  glShaderSource(f, 1, &fs, nullptr);
  glCompileShader(f);

  auto check_shader = [](GLuint shader, const char *label) {
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
      char log[8192] = {};
      glGetShaderInfoLog(shader, sizeof(log) - 1, nullptr, log);
      fprintf(stderr, "[GL] %s shader compilation failed: %s\n", label, log);
    }
    return ok == GL_TRUE;
  };
  bool vertex_ok = check_shader(v, "vertex");
  bool fragment_ok = check_shader(f, "fragment");
  if (!vertex_ok || !fragment_ok) {
    glDeleteShader(v);
    glDeleteShader(f);
    return 0;
  }

  GLuint p = glCreateProgram();
  glAttachShader(p, v);
  glAttachShader(p, f);
  program_cache::prepare_link(p);
  glLinkProgram(p);
  GLint linked = GL_FALSE;
  glGetProgramiv(p, GL_LINK_STATUS, &linked);
  if (!linked) {
    char log[8192] = {};
    glGetProgramInfoLog(p, sizeof(log) - 1, nullptr, log);
    fprintf(stderr, "[GL] shader link failed: %s\n", log);
    glDeleteProgram(p);
    p = 0;
  }

  glDeleteShader(v);
  glDeleteShader(f);
  return p;
}

static bool GeneralReady();
void PrepareSavedShaders(void* window) {
  program_cache::prepare_all((SDL_Window*)window, CompileShader);
  GeneralReady(); // asked for first
}

// Optional single-frame readback. The trigger file is supplied by the test launcher.
static bool s_audit_active = false;
static unsigned s_audit_draw = 0;
static std::vector<unsigned char> s_audit_previous, s_audit_pixels;
// Save the actual bound texture for a small set of draws in a triggered audit.
// This is diagnostic only and leaves the active texture unit unchanged.
static void AuditBoundTextures(unsigned draw) {
  const char* dir = std::getenv("NWII_TEXTURE_AUDIT_DIR");
  if (!dir) return;
  switch (draw) {
    case 1: case 6: case 8: case 12: case 14: case 18: case 24:
    case 30: case 32: case 45: case 60: case 80: case 100: case 125:
    case 145: case 147: case 150: case 155: case 159: case 160:
    case 165: case 166: case 167: break;
    default: return;
  }
  GLint previous = GL_TEXTURE0;
  glGetIntegerv(GL_ACTIVE_TEXTURE, &previous);
  unsigned maps = 0;
  for (unsigned i = 0; i < g_state.numTevStages && i < 16; ++i) {
    unsigned map = g_state.tevStages[i].texMap;
    if (map < 8) maps |= 1u << map;
  }
  for (unsigned map = 0; map < 8; ++map) {
    if (!(maps & (1u << map))) continue;
    glActiveTexture(GL_TEXTURE0 + map);
    GLint id = 0, width = 0, height = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &id);
    if (!id) continue;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
    if (width <= 0 || height <= 0 || width > 1024 || height > 1024) continue;
    std::vector<unsigned char> pixels((size_t)width * height * 4);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    char filename[1024];
    const auto& tex = g_state.texStages[map];
    std::snprintf(filename, sizeof(filename), "%s/draw-%03u-map-%u-%08x.tga",
                  dir, draw, map, tex.base_addr);
    if (FILE* f = std::fopen(filename, "wb")) {
      unsigned char header[18] = {};
      header[2] = 2; header[12] = width & 255; header[13] = width >> 8;
      header[14] = height & 255; header[15] = height >> 8;
      header[16] = 32; header[17] = 0x28;
      for (size_t p = 0; p < pixels.size(); p += 4) std::swap(pixels[p], pixels[p+2]);
      std::fwrite(header, 1, sizeof(header), f);
      std::fwrite(pixels.data(), 1, pixels.size(), f);
      std::fclose(f);
      fprintf(stderr, "[Texture audit] draw=%u map=%u gl=%d size=%dx%d addr=%08x fmt=%u tlut=%x/%u\n",
              draw, map, id, width, height, tex.base_addr, (unsigned)tex.format,
              tex.tlut_offset, (unsigned)tex.tlut_format);
    }
  }
  glActiveTexture((GLenum)previous);
}

// Capture the inputs of a short range of draws only when explicitly requested.
static void AuditColorInputs(unsigned draw) {
  const char* dir = std::getenv("NWII_COLOR_PROBE_DIR");
  if (!dir) return;
  const auto& first = g_state.tevStages[0];
  const bool target = first.texMap < 8 &&
      (g_state.texStages[first.texMap].base_addr == 0x11dd28a0 ||
       g_state.texStages[first.texMap].base_addr == 0x11e62900);
  if (!target && (draw < 160 || draw > 172)) return;
  auto write_file = [&](const char* suffix, const void* data, size_t size) {
    char name[1024];
    int n = std::snprintf(name, sizeof(name), "%s/draw-%03u-%s", dir, draw, suffix);
    if (n < 0 || size_t(n) >= sizeof(name)) return;
    if (FILE* file = std::fopen(name, "wb")) {
      std::fwrite(data, 1, size, file);
      std::fclose(file);
    }
  };
  const auto& stage = g_state.tevStages[0];
  if (stage.texMap < 8) {
    const auto& tex = g_state.texStages[stage.texMap];
    if (tex.format == 9 && tex.width == 8 && tex.height == 8 && nwii::runtime::g_ctx_ptr) {
      auto& mmu = nwii::runtime::g_ctx_ptr->mmu;
      uint32_t addr = tex.base_addr & 0x3fffffffu;
      bool valid = (addr < mmu.mem1.size() && 64 <= mmu.mem1.size() - addr) ||
          (addr >= 0x10000000u && addr - 0x10000000u < mmu.mem2.size() &&
           64 <= mmu.mem2.size() - (addr - 0x10000000u));
      if (valid) {
        if (const uint8_t* pixels = mmu.get_ptr(tex.base_addr))
          write_file("indices.bin", pixels, 64);
      }
      if (tex.tlut_offset + 512 <= sizeof(g_state.tlutMem))
        write_file("palette.bin", &g_state.tlutMem[tex.tlut_offset], 512);
      GLint previous = GL_TEXTURE0, id = 0;
      glGetIntegerv(GL_ACTIVE_TEXTURE, &previous);
      glActiveTexture(GL_TEXTURE0 + stage.texMap);
      glGetIntegerv(GL_TEXTURE_BINDING_2D, &id);
      if (id) {
        GLint w = 0, h = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
        if (w == 8 && h == 8) {
          unsigned char rgba[8 * 8 * 4];
          glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
          write_file("gl-rgba.bin", rgba, sizeof(rgba));
        }
      }
      glActiveTexture((GLenum)previous);
      fprintf(stderr, "[Color probe] draw=%u addr=%08x tlut=%x format=%u gl=%d vertices=%zu\n",
              draw, tex.base_addr, tex.tlut_offset, unsigned(tex.tlut_format), id, s_batch.size());
    }
  }
  char name[1024];
  int n = std::snprintf(name, sizeof(name), "%s/draw-%03u-vertices.csv", dir, draw);
  if (n >= 0 && size_t(n) < sizeof(name)) {
    if (FILE* file = std::fopen(name, "wb")) {
      std::fprintf(file, "x,y,z,u,v,r,g,b,a,r1,g1,b1,a1\n");
      for (const auto& v : s_batch)
        std::fprintf(file, "%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g\n",
                     v.x, v.y, v.z, v.tex[0][0], v.tex[0][1], v.r, v.g, v.b, v.a,
                     v.r1, v.g1, v.b1, v.a1);
      std::fclose(file);
    }
  }
}

// Optional snapshots of the existing audit readback. No extra GPU readback is needed.
static void SaveAuditSnapshot(unsigned draw, const std::vector<unsigned char>& pixels, size_t introduced) {
  const char* dir = std::getenv("NWII_DRAW_AUDIT_IMAGE_DIR");
  if (!dir || pixels.size() != 640 * 480 * 4) return;
  if (std::getenv("NWII_DRAW_AUDIT_MENU")) {
    if (draw % 32 != 0 && introduced < 20000) return;
  } else {
    switch (draw) {
      case 159: case 160: case 163: case 164: case 165: case 167: break;
      default: return;
    }
  }
  char filename[1024];
  int n = std::snprintf(filename, sizeof(filename), "%s/draw-%03u.tga", dir, draw);
  if (n < 0 || (size_t)n >= sizeof(filename)) return;
  FILE* f = std::fopen(filename, "wb");
  if (!f) return;
  unsigned char header[18] = {};
  header[2] = 2; header[12] = 640 & 255; header[13] = 640 >> 8;
  header[14] = 480 & 255; header[15] = 480 >> 8;
  header[16] = 32; header[17] = 0x28;
  std::fwrite(header, 1, sizeof(header), f);
  std::vector<unsigned char> row(640 * 4);
  for (int y = 479; y >= 0; --y) {
    const unsigned char* src = &pixels[(size_t)y * 640 * 4];
    for (unsigned x = 0; x < 640; ++x) {
      row[x*4] = src[x*4+2]; row[x*4+1] = src[x*4+1];
      row[x*4+2] = src[x*4]; row[x*4+3] = src[x*4+3];
    }
    std::fwrite(row.data(), 1, row.size(), f);
  }
  std::fclose(f);
  fprintf(stderr, "[Draw audit image] draw=%u saved\n", draw);
}

// Lightweight, opt-in menu trace. Only three frames are sampled after a trigger.
static bool s_menu_trace = false, s_menu_trace_done = false;
static unsigned s_menu_frame = 0, s_menu_draw = 0, s_menu_copies = 0;
static bool s_menu_image_saved = false;

static void SaveMenuCheckpoint(unsigned draw);

static void TraceMenuDraw() {
  if (!s_menu_trace) return;
  const unsigned draw = s_menu_draw++;
  if (s_menu_frame == 0 && (draw == 128 || draw == 144 || draw == 152 ||
      draw == 153 || draw == 154 || draw == 155 || draw == 156 || draw == 160 || draw == 162 || draw == 164 || draw == 165 ||
      draw == 168 || draw == 174 || draw == 177 || draw == 178 ||
      draw == 188 || draw == 192 || draw == 194)) SaveMenuCheckpoint(draw);
  if (draw < 120 || draw > 214 || s_batch.empty()) return;
  if (s_menu_frame != 0 && draw != 168 && draw != 188) return;
  const auto& stage = g_state.tevStages[0];
  const unsigned coord = stage.texCoord;
  const auto& tex = g_state.texStages[stage.texMap < 8 ? stage.texMap : 0];
  const auto& first = s_batch.front();
  const auto& middle = s_batch[s_batch.size() / 2];
  const auto& last = s_batch.back();
  float umin = first.tex[0][0], umax = umin;
  float vmin = first.tex[0][1], vmax = vmin;
  for (const auto& v : s_batch) {
    umin = std::min(umin, v.tex[0][0]); umax = std::max(umax, v.tex[0][0]);
    vmin = std::min(vmin, v.tex[0][1]); vmax = std::max(vmax, v.tex[0][1]);
  }
  const unsigned efb = nwii::runtime::hle::TextureCache::get().find_efb_texture(tex.base_addr) != 0;
  fprintf(stderr, "[Menu state] frame=%u draw=%u genmode=%06x xfcolors=%u xftex=%u chan=%u stages=%u scales=%06x/%06x\n",
          s_menu_frame, draw, g_state.bp[0], g_state.xf[9] & 3, g_state.xf[0x3f] & 15,
          unsigned(stage.colorChan), unsigned(g_state.numTevStages), g_state.bp[0x30], g_state.bp[0x31]);
  if (s_menu_frame == 0 && (draw == 168 || draw == 188) && coord < 8) {
    unsigned idx = g_state.xf[0x50 + coord] & 63;
    fprintf(stderr, "[Menu post] draw=%u index=%u rows=%u/%u/%u values=",
            draw, idx, g_state.postMatrixRows[idx], g_state.postMatrixRows[(idx+1)&63],
            g_state.postMatrixRows[(idx+2)&63]);
    for (unsigned r = 0; r < 3; ++r)
      for (unsigned c = 0; c < 4; ++c)
        fprintf(stderr, "%s%.5g", r || c ? "," : "", g_state.postMatrices[((idx+r)&63)*4+c]);
    fprintf(stderr, "\n");
  }
  fprintf(stderr, "[Menu trace] frame=%u draw=%u verts=%zu tev=%u map=%u coord=%u tex=%08x/%ux%u/f%u efb=%u gen=%08x post=%08x dual=%08x blend=%06x z=%06x colorenv=%06x uv=%.4f/%.4f/%.4f/%.4f pos=%.3f,%.3f/%.3f,%.3f/%.3f,%.3f\n",
          s_menu_frame, draw, s_batch.size(), unsigned(g_state.numTevStages),
          unsigned(stage.texMap), coord, tex.base_addr, tex.width, tex.height,
          unsigned(tex.format), efb, coord < 8 ? g_state.xf[0x40 + coord] : 0,
          coord < 8 ? g_state.xf[0x50 + coord] : 0, g_state.xf[0x12],
          g_state.bp[0x41], g_state.bp[0x40], g_state.bp[0xC0],
          umin, umax, vmin, vmax, first.x, first.y, middle.x, middle.y, last.x, last.y);
}

static void SaveMenuCheckpoint(unsigned draw) {
  GLint read_fb = 0, draw_fb = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fb);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fb);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)draw_fb);
  std::vector<unsigned char> pixels(640 * 480 * 4);
  glReadPixels(0, 0, 640, 480, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
  glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_fb);
  SaveAuditSnapshot((draw + 3) * 32, pixels, 0);
  fprintf(stderr, "[Menu checkpoint] draw=%u image=%u\n", draw, (draw + 3) * 32);
}

static void SaveMenuTraceImage() {
  if (!s_menu_trace || s_menu_image_saved) return;
  s_menu_image_saved = true;
  GLint read_fb = 0, draw_fb = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fb);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fb);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)draw_fb);
  std::vector<unsigned char> pixels(640 * 480 * 4);
  glReadPixels(0, 0, 640, 480, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
  glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_fb);
  SaveAuditSnapshot(s_menu_frame * 32, pixels, 0);
}

static void AuditDraw() {
  TraceMenuDraw();
  if (!s_audit_active || s_audit_draw >= 256) return;
  GLint read_fb = 0, draw_fb = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fb);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fb);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)draw_fb);
  s_audit_pixels.resize(640 * 480 * 4);
  glReadPixels(0, 0, 640, 480, GL_RGBA, GL_UNSIGNED_BYTE, s_audit_pixels.data());
  glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_fb);
  size_t changed = 0;
  unsigned bins[4096] = {};
  for (size_t i = 0; i < s_audit_pixels.size(); i += 4) {
    const auto* p = &s_audit_pixels[i];
    if (s_audit_previous.size() != s_audit_pixels.size() ||
        std::memcmp(p, &s_audit_previous[i], 3) != 0) ++changed;
    ++bins[((p[0] >> 4) << 8) | ((p[1] >> 4) << 4) | (p[2] >> 4)];
  }
  unsigned dominant = 0;
  for (unsigned i = 1; i < 4096; ++i) if (bins[i] > bins[dominant]) dominant = i;
  fprintf(stderr, "[Draw audit] draw=%u verts=%zu changed=%zu dominant=%03x/%u shader=%u tev=%u tex=%08x blend=%06x z=%06x\n",
          s_audit_draw++, s_batch.size(), changed, dominant, bins[dominant],
          s_active_shader.id, (unsigned)g_state.numTevStages, g_state.texStages[0].base_addr,
          g_state.bp[0x41], g_state.bp[0x40]);
  AuditBoundTextures(s_audit_draw - 1);
  AuditColorInputs(s_audit_draw - 1);
  if (!s_batch.empty()) {
    float min_u = s_batch[0].tex[0][0], max_u = min_u;
    float min_v = s_batch[0].tex[0][1], max_v = min_v;
    for (const auto& v : s_batch) {
      min_u = std::min(min_u, v.tex[0][0]); max_u = std::max(max_u, v.tex[0][0]);
      min_v = std::min(min_v, v.tex[0][1]); max_v = std::max(max_v, v.tex[0][1]);
    }
    fprintf(stderr, "[Draw audit pipeline] draw=%u gen=%06x indcount=%u cull=%u uv0=%.4f/%.4f/%.4f/%.4f ind=",
            s_audit_draw - 1, g_state.bp[0], (g_state.bp[0] >> 16) & 7,
            (g_state.bp[0] >> 14) & 3, min_u, max_u, min_v, max_v);
    for (unsigned i = 0; i < g_state.numTevStages && i < 16; ++i)
      fprintf(stderr, "%s%06x", i ? "/" : "", g_state.bp[0x10 + i]);
    fprintf(stderr, "\n");
  }
  if (!s_batch.empty()) {
    const auto& v = s_batch[0];
    fprintf(stderr, "[Draw audit colors] draw=%u col0=%.3f/%.3f/%.3f/%.3f col1=%.3f/%.3f/%.3f/%.3f\n",
            s_audit_draw - 1, v.r, v.g, v.b, v.a, v.r1, v.g1, v.b1, v.a1);
  }
  if (g_state.bp[0x41] == 0x00523d && s_audit_previous.size() == s_audit_pixels.size()) {
    size_t match = 0, channels = 0;
    unsigned long long error = 0;
    for (size_t i = 0; i < s_audit_pixels.size(); i += 4) {
      for (size_t c = 0; c < 3; ++c) {
        int expected = std::min(255, 2 * int(s_audit_previous[i+c]));
        int delta = std::abs(int(s_audit_pixels[i+c]) - expected);
        ++channels; error += delta;
        if (delta <= 2) ++match;
      }
    }
    fprintf(stderr, "[Draw audit gain] draw=%u doubled_matches=%zu/%zu abs_error=%llu\n",
            s_audit_draw - 1, match, channels, error);
  }
  fprintf(stderr, "[Draw audit lighting] draw=%u mat=%08x/%08x amb=%08x/%08x ctrl=%08x/%08x/%08x/%08x\n",
          s_audit_draw - 1, g_state.xf[0x00C], g_state.xf[0x00D],
          g_state.xf[0x00A], g_state.xf[0x00B], g_state.xf[0x00E],
          g_state.xf[0x00F], g_state.xf[0x010], g_state.xf[0x011]);
  fprintf(stderr, "[Draw audit state] draw=%u alpha=%06x constantalpha=%06x colorenv=%06x fog=%06x/%06x/%06x/%06x/%06x\n",
          s_audit_draw - 1, g_state.bp[0xF3], g_state.bp[0x42], g_state.bp[0xC0],
          g_state.bp[0xEE], g_state.bp[0xEF], g_state.bp[0xF0],
          g_state.bp[0xF1], g_state.bp[0xF2]);
  // Track abrupt increases in strongly chromatic pixels across this frame.
  // The metric also counts legitimate colors and is a diagnostic aid only.
  auto saturated = [](const unsigned char* p) {
    int hi = std::max({int(p[0]), int(p[1]), int(p[2])});
    int lo = std::min({int(p[0]), int(p[1]), int(p[2])});
    return hi >= 180 && hi - lo >= 120;
  };
  size_t vivid = 0, introduced = 0;
  for (size_t i = 0; i < s_audit_pixels.size(); i += 4) {
    if (!saturated(&s_audit_pixels[i])) continue;
    ++vivid;
    if (s_audit_previous.size() != s_audit_pixels.size() || !saturated(&s_audit_previous[i]))
      ++introduced;
  }
  SaveAuditSnapshot(s_audit_draw - 1, s_audit_pixels, introduced);
  fprintf(stderr, "[Draw audit color] draw=%u vivid=%zu introduced=%zu alphaenv=%06x swaps=",
          s_audit_draw - 1, vivid, introduced, g_state.bp[0xC1]);
  for (unsigned i = 0; i < 8; ++i) fprintf(stderr, "%s%x", i ? "/" : "", g_state.bp[0xF6+i] & 15);
  fprintf(stderr, " scale=%04x/%04x\n", g_state.bp[0x30] & 0xffff, g_state.bp[0x31] & 0xffff);
  // Include the GX texture and TEV inputs for the same sampled draw.
  fprintf(stderr, "[Draw audit stages] draw=%u efbformat=%u", s_audit_draw - 1, g_state.bp[0x43] & 7);
  for (unsigned i = 0; i < g_state.numTevStages && i < 16; ++i) {
    const auto& stage = g_state.tevStages[i];
    fprintf(stderr, " s%u(map=%u,coord=%u,chan=%u,gen=%08x,col=%u/%u/%u/%u,alpha=%u/%u/%u/%u)",
            i, (unsigned)stage.texMap, (unsigned)stage.texCoord, (unsigned)stage.colorChan,
            g_state.xf[0x40 + stage.texCoord], (unsigned)stage.colorInA,
            (unsigned)stage.colorInB, (unsigned)stage.colorInC, (unsigned)stage.colorInD,
            (unsigned)stage.alphaInA, (unsigned)stage.alphaInB, (unsigned)stage.alphaInC, (unsigned)stage.alphaInD);
    if (stage.texMap < 8) {
      const auto& tex = g_state.texStages[stage.texMap];
      fprintf(stderr, "[%08x %ux%u f%u efb=%u]", tex.base_addr, tex.width, tex.height,
              (unsigned)tex.format, (unsigned)(nwii::runtime::hle::TextureCache::get().find_efb_texture(tex.base_addr) != 0));
    }
  }
  fprintf(stderr, "\n");
  fprintf(stderr, "[Draw audit vertices] draw=%u proj=(%.3f,%.3f,%.3f,%.3f,%.3f,%.3f)",
          s_audit_draw - 1, s_proj[0], s_proj[5], s_proj[8], s_proj[9], s_proj[10], s_proj[14]);
  for (size_t i = 0; i < s_batch.size() && i < 3; ++i) {
    const auto& v = s_batch[i];
    fprintf(stderr, " v%zu=(%.3f,%.3f,%.3f uv=%.3f,%.3f rgba=%.2f/%.2f/%.2f/%.2f)",
            i, v.x, v.y, v.z, v.tex[0][0], v.tex[0][1], v.r, v.g, v.b, v.a);
  }
  fprintf(stderr, "\n");
  s_audit_previous.swap(s_audit_pixels);
}

// Diagnostic: while the file named by NWII_BLUR_TRACE exists, list screen copies
// and every draw that samples one.
static bool BlurTrace() {
  static const char* const path = std::getenv("NWII_BLUR_TRACE");
  if (!path) return false;
  static bool on = false;
  static unsigned n = 0;
  if ((n++ & 1023) == 0) { FILE* f = std::fopen(path, "rb"); on = f != nullptr; if (f) std::fclose(f); }
  return on;
}
static void SaveBlurStep(const char* what) {
  static int step = 0;
  if (step >= 90) return;
  std::vector<unsigned char> px(640 * 480 * 4);
  glReadPixels(0, 0, 640, 480, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
  char name[256];
  std::snprintf(name, sizeof(name), "/tmp/steps/%03d%s.pam", step++, what);
  if (FILE* f = std::fopen(name, "wb")) {
    std::fprintf(f, "P7\nWIDTH 640\nHEIGHT 480\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n");
    for (int y = 479; y >= 0; --y) std::fwrite(&px[(size_t)y * 640 * 4], 1, 640 * 4, f);
    std::fclose(f);
  }
  std::printf("[Blur] step %d%s\n", step - 1, what);
}
static void TraceBlurDraw() {
  if (!BlurTrace() || s_batch.empty()) return;
  for (unsigned i = 0; i < g_state.numTevStages && i < 16; ++i) {
    const auto& stage = g_state.tevStages[i];
    if (stage.texMap >= 8) continue;
    const auto& tex = g_state.texStages[stage.texMap];
    if (!nwii::runtime::hle::TextureCache::get().find_efb_texture(tex.base_addr)) continue;
    const unsigned c = stage.texCoord & 7;
    float lo[4] = {1e9f, 1e9f, 1e9f, 1e9f}, hi[4] = {-1e9f, -1e9f, -1e9f, -1e9f};
    for (const auto& v : s_batch) {
      const float q[4] = {v.x, v.y, v.tex[c][0], v.tex[c][1]};
      for (int k = 0; k < 4; ++k) { lo[k] = std::min(lo[k], q[k]); hi[k] = std::max(hi[k], q[k]); }
    }
    SaveBlurStep("draw");
    std::printf("[Blur] pe43=%06x rgba0=%.3f,%.3f,%.3f,%.3f chan=%08x/%08x mat=%08x amb=%08x cc=%06x/%06x\n", g_state.bp[0x43], s_batch[0].r, s_batch[0].g, s_batch[0].b, s_batch[0].a, g_state.xf[0x0e], g_state.xf[0x10], g_state.xf[0x0c], g_state.xf[0x0a], g_state.bp[0x4f], g_state.bp[0x50]);
    std::printf("[Blur] draw stage=%u/%u verts=%zu tex=%08X %ux%u f%u map=%u coord=%u x=%.2f..%.2f y=%.2f..%.2f u=%.4f..%.4f v=%.4f..%.4f texgen=%08x post=%08x scale=%06x/%06x blend=%06x z=%06x proj=%u env=%06x/%06x vp=%.0f,%.0f\n",
        i, unsigned(g_state.numTevStages), s_batch.size(), tex.base_addr, tex.width, tex.height, unsigned(tex.format), unsigned(stage.texMap), c,
        lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], lo[3], hi[3], g_state.xf[0x40 + c], g_state.xf[0x50 + c],
        g_state.bp[0x30 + 2 * c], g_state.bp[0x31 + 2 * c], g_state.bp[0x41], g_state.bp[0x40], unsigned(g_state.projType), g_state.bp[0xC0 + 2 * i], g_state.bp[0xC1 + 2 * i],
        *(const float*)&g_state.xf[0x1a], *(const float*)&g_state.xf[0x1b]);
  }
}

// Triangles go straight into memory the graphics card reads, one batch behind the other.
// It is used in turns, a third at a time, and a third is only written again once the card
// has finished with it. Without that kind of memory (OpenGL 4.4) each batch is handed over.
struct Room {
  const size_t part;
  uint8_t* memory = nullptr;
  size_t turn = 0, used = 0; // which third, and how much of it
  GLsync done[3] = {};
};
// The largest batch fits: kFullBatch and one more draw of up to 65,535 points.
constexpr size_t kFullBatch = 60000;
static Room s_vertex_room{130000}, s_index_room{390000};

static void OpenRoom(Room& room, GLuint& buffer, GLenum target, size_t each) {
  glGenBuffers(1, &buffer);
  glBindBuffer(target, buffer);
  using Storage = void (APIENTRY*)(GLenum, GLsizeiptr, const void*, GLbitfield);
  static const auto storage = SDL_GL_ExtensionSupported("GL_ARB_buffer_storage")
      ? (Storage)SDL_GL_GetProcAddress("glBufferStorage") : nullptr;
  if (!storage) return;
  constexpr GLbitfield flags = GL_MAP_WRITE_BIT | 0x0040 | 0x0080; // persistent, coherent
  storage(target, room.part * 3 * each, nullptr, flags);
  room.memory = (uint8_t*)glMapBufferRange(target, 0, room.part * 3 * each, flags);
  if (room.memory) return;
  glDeleteBuffers(1, &buffer);
  glGenBuffers(1, &buffer);
  glBindBuffer(target, buffer);
}

static size_t Append(Room& room, GLenum target, const void* data, size_t count, size_t each) {
  if (!room.memory) {
    glBufferData(target, count * each, data, GL_STREAM_DRAW);
    return 0;
  }
  if (room.used + count > room.part) {
    room.done[room.turn] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    room.turn = (room.turn + 1) % 3;
    room.used = 0;
    if (GLsync& busy = room.done[room.turn]) {
      while (glClientWaitSync(busy, GL_SYNC_FLUSH_COMMANDS_BIT, 100000000) == GL_TIMEOUT_EXPIRED) {}
      glDeleteSync(busy);
      busy = nullptr;
    }
  }
  const size_t first = room.turn * room.part + room.used;
  std::memcpy(room.memory + first * each, data, count * each);
  room.used += count;
  return first;
}

static void FlushBatch() {
  TraceBlurDraw();
  if (s_batch.empty())
    return;

  if (!s_vao) {
    glGenVertexArrays(1, &s_vao);
    glBindVertexArray(s_vao);
    OpenRoom(s_vertex_room, s_vbo, GL_ARRAY_BUFFER, sizeof(BatchVertex));
    OpenRoom(s_index_room, s_ibo, GL_ELEMENT_ARRAY_BUFFER, sizeof(uint32_t));
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glEnableVertexAttribArray(3);
    glEnableVertexAttribArray(11);
    for (int i = 0; i < 8; ++i) glEnableVertexAttribArray(i == 0 ? 2 : i + 3);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(BatchVertex),
                          (void *)offsetof(BatchVertex, x));
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(BatchVertex),
                          (void *)offsetof(BatchVertex, r));
    for (int i = 0; i < 8; ++i)
      glVertexAttribPointer(i == 0 ? 2 : i + 3, 3, GL_FLOAT, GL_FALSE, sizeof(BatchVertex),
          (void *)(offsetof(BatchVertex, tex) + i * 3 * sizeof(float)));
    glVertexAttribPointer(11, 4, GL_FLOAT, GL_FALSE, sizeof(BatchVertex),
                          (void *)offsetof(BatchVertex, r1));
    glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, sizeof(BatchVertex),
                          (void *)offsetof(BatchVertex, nx));
  }

  glBindVertexArray(s_vao);
  glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
  const size_t first_vertex = Append(s_vertex_room, GL_ARRAY_BUFFER, s_batch.data(), s_batch.size(), sizeof(BatchVertex));
  const size_t first_index = Append(s_index_room, GL_ELEMENT_ARRAY_BUFFER, s_indices.data(), s_indices.size(), sizeof(uint32_t));

  static const bool s_gxtrace1 = std::getenv("NWII_GXTRACE") != nullptr;
  if (s_gxtrace1) {
    static int dn = 0;
    if (dn++ < 5)
      printf("[GXTRACE] flush #%d verts=%zu\n", dn, s_batch.size());
  }
  glDrawElementsBaseVertex(GL_TRIANGLES, (GLsizei)s_indices.size(), GL_UNSIGNED_INT,
                           (void*)(first_index * sizeof(uint32_t)), (GLint)first_vertex);
  AuditDraw();
  static const bool s_gxtrace2 = std::getenv("NWII_GXTRACE") != nullptr;
  if (s_gxtrace2) {
    static int en = 0;
    if (en++ < 8) {
      GLint prog = 0, linked = 0;
      glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
      if (prog)
        glGetProgramiv(prog, GL_LINK_STATUS, &linked);
      GLenum err = glGetError();
      printf("[GXTRACE] draw: prog=%d linked=%d glErr=0x%x verts=%zu\n", prog,
             linked, err, s_batch.size());
      if (prog && !linked) {
        char log[512] = {0};
        GLsizei n = 0;
        glGetProgramInfoLog(prog, 511, &n, log);
        printf("[GXTRACE] link log: %s\n", log);
      }
    }
  }
  s_batch.clear();
  s_indices.clear();
}

static bool LegacyDepth() {
  static const bool legacy = std::getenv("NWII_LEGACY_DEPTH") != nullptr;
  return legacy;
}

// XF stores the viewport as six floats, with the GX screen origin biased by
// the scissor offset. OpenGL uses a lower-left origin for the EFB.
static unsigned s_viewport_written = 0;
static float ViewportRegister(unsigned index) {
  float value;
  const uint32_t bits = g_state.xf[0x1A + index];
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

// The game draws into 448 of the 480 lines and shows those. Without its viewport
// the picture was stretched over all 480 and lost its bottom edge.
static bool ViewportEnabled() {
  static const bool enabled = std::getenv("NWII_IGNORE_VIEWPORT") == nullptr;
  return enabled;
}

static bool HasValidViewport() {
  if (!ViewportEnabled()) return false;
  if (s_viewport_written != 0x3F) return false;
  for (unsigned i = 0; i < 6; ++i)
    if (!std::isfinite(ViewportRegister(i))) return false;
  return std::abs(ViewportRegister(0)) <= 8192 &&
         std::abs(ViewportRegister(1)) <= 8192 &&
         std::abs(ViewportRegister(3)) <= 32768 &&
         std::abs(ViewportRegister(4)) <= 32768;
}

static bool s_viewport_applied = false;
static std::array<uint32_t, 8> s_viewport_key{};

static void ApplyViewport() {
  if (!ViewportEnabled()) return;
  std::array<uint32_t, 8> key{};
  std::memcpy(key.data(), &g_state.xf[0x1A], 6 * sizeof(uint32_t));
  key[6] = g_state.bp[0x59];
  key[7] = s_viewport_written;
  if (s_viewport_applied && key == s_viewport_key) return;
  s_viewport_key = key;
  s_viewport_applied = true;
  if (!HasValidViewport()) {
    glViewport(0, 0, 640 * PS, 480 * PS);
    glDepthRange(0.0, 1.0);
    return;
  }
  const float sx = ViewportRegister(0), sy = ViewportRegister(1);
  const uint32_t offset = g_state.bp[0x59];
  const int ox = offset ? int(offset & 0x3FF) * 2 : 342;
  const int oy = offset ? int((offset >> 10) & 0x3FF) * 2 : 342;
  const float left = ViewportRegister(3) - ox - std::abs(sx);
  const float top = ViewportRegister(4) - oy - std::abs(sy);
  const float right = left + 2.0f * std::abs(sx);
  const float bottom = top + 2.0f * std::abs(sy);
  const int x = (int)std::lround(left), y = 480 - (int)std::lround(bottom);
  const int w = std::max(0, (int)std::lround(right) - x);
  const int h = std::max(0, (int)std::lround(bottom) - (int)std::lround(top));
  glViewport(x * PS, y * PS, w * PS, h * PS);
  constexpr double max_z = 16777215.0;
  const double far_z = ViewportRegister(5) / max_z;
  const double near_z = far_z - ViewportRegister(2) / max_z;
  glDepthRange(std::clamp(near_z, 0.0, 1.0), std::clamp(far_z, 0.0, 1.0));
  static const bool trace = std::getenv("NWII_VIEWPORT_TRACE") != nullptr;
  if (trace) {
    static std::unordered_map<uint64_t, bool> seen;
    const uint64_t key = (uint64_t(uint16_t(x)) << 48) |
                         (uint64_t(uint16_t(y)) << 32) |
                         (uint64_t(uint16_t(w)) << 16) | uint16_t(h);
    if (seen.size() < 128 && seen.emplace(key, true).second)
      printf("[VIEWPORT] scale=%.2f,%.2f origin=%.2f,%.2f offset=%d,%d gl=%d,%d,%d,%d depth=%.5f,%.5f\n",
             sx, sy, ViewportRegister(3), ViewportRegister(4), ox, oy,
             x, y, w, h, near_z, far_z);
  }
}

static void ApplyProjection(GLint uProj) {
  if (uProj < 0)
    return;
  float sp[7];
  std::memcpy(sp, g_state.projection, sizeof(sp));
  {
    namespace wide = nwii::runtime::widescreen;
    uint32_t bits;
    std::memcpy(&bits, sp, 4);
    if (wide::g_shared >= 0 && wide::g_on && (bits & 0xFF) == wide::kMark) { sp[0] /= wide::kWider; sp[1] /= wide::kWider; }
  }
  float p[16] = {0};

  if (!g_state.projSet) {
    p[0] = 1;
    p[5] = 1;
    p[10] = 1;
    p[15] = 1;
  } else if (g_state.projType == 0) {
    p[0] = sp[0];
    p[4] = 0;
    p[8] = sp[1];
    p[12] = 0;
    p[1] = 0;
    p[5] = sp[2];
    p[9] = sp[3];
    p[13] = 0;
    p[2] = 0;
    p[6] = 0;
    p[10] = 2.0f * sp[4] - 1.0f;
    p[14] = 2.0f * sp[5];
    p[3] = 0;
    p[7] = 0;
    p[11] = -1.0f;
    p[15] = 0;
  } else {
    p[0] = sp[0];
    p[4] = 0;
    p[8] = 0;
    p[12] = sp[1];
    p[1] = 0;
    p[5] = sp[2];
    p[9] = 0;
    p[13] = sp[3];
    p[2] = 0;
    p[6] = 0;
    // GX orthographic clip depth is [-1, 0]. Convert to GL's [-1, 1].
    p[10] = LegacyDepth() ? sp[4] : 2.0f * sp[4];
    p[14] = LegacyDepth() ? sp[5] : 2.0f * sp[5] + 1.0f;
    p[3] = 0;
    p[7] = 0;
    p[11] = 0;
    p[15] = 1.0f;
  }
  // Preserve unusual reversed viewport axes by reflecting clip coordinates.
  if (HasValidViewport()) {
    const float x_sign = ViewportRegister(0) < 0 ? -1.0f : 1.0f;
    const float y_sign = ViewportRegister(1) > 0 ? -1.0f : 1.0f;
    for (int column = 0; column < 4; ++column) {
      p[column * 4] *= x_sign;
      p[column * 4 + 1] *= y_sign;
    }
  }
  static const bool s_vtxtrace_p = std::getenv("NWII_VTXTRACE") != nullptr;
  if (s_vtxtrace_p) {
    static int pn = 0;
    if (pn++ < 2)
      printf("[PROJ] type=%u set=%d raw=[%.5f %.2f %.5f %.2f %.2f %.2f]\n",
             g_state.projType, (int)g_state.projSet, sp[0], sp[1], sp[2], sp[3],
             sp[4], sp[5]);
  }
  std::memcpy(s_proj, p, sizeof(s_proj));
  glUniformMatrix4fv(uProj, 1, GL_FALSE, p);
}

static bool CurrentIsPerspective() {
  static const bool flatz = std::getenv("NWII_FLATZ") != nullptr;
  if (flatz)
    return false;
  return g_state.projSet && g_state.projType == 0;
}

// GX scissor coordinates include the hardware's offset and use inclusive bounds.
static void ApplyScissor() {
  const uint32_t tl = g_state.bp[0x20], br = g_state.bp[0x21];
  if (!br) { glDisable(GL_SCISSOR_TEST); return; }
  const uint32_t offset = g_state.bp[0x59];
  int ox = int(offset & 0x3FF) * 2;
  int oy = int((offset >> 10) & 0x3FF) * 2;
  if (!offset) { ox = 342; oy = 342; }
  int left = std::clamp(int((tl >> 12) & 0x7FF) - ox, 0, 640);
  int top = std::clamp(int(tl & 0x7FF) - oy, 0, 480);
  int right = std::clamp(int((br >> 12) & 0x7FF) - ox + 1, 0, 640);
  int bottom = std::clamp(int(br & 0x7FF) - oy + 1, 0, 480);
  static const bool trace = std::getenv("NWII_SCISSOR_TRACE") != nullptr;
  if (trace && g_state.projType == 0) {
    static std::unordered_map<uint64_t, bool> seen;
    uint64_t key = (uint64_t(tl) << 32) | br;
    if (seen.size() < 128 && seen.emplace(key, true).second)
      printf("[SCISSOR] tl=%06X br=%06X offset=%06X rect=%d,%d,%d,%d\n",
             tl, br, offset, left, top, right, bottom);
  }
  glEnable(GL_SCISSOR_TEST);
  glScissor(left * PS, (480 - bottom) * PS, std::max(0, right - left) * PS, std::max(0, bottom - top) * PS);
}

static void ApplyZMode() {
  if (LegacyDepth()) {
    glDepthMask(GL_TRUE);
    if (CurrentIsPerspective()) {
      glEnable(GL_DEPTH_TEST);
      glDepthFunc(GL_LEQUAL);
    } else {
      glDisable(GL_DEPTH_TEST);
    }
    return;
  }
  static constexpr GLenum functions[8] = {
      GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL,
      GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
  glDepthMask(g_state.zMode.update ? GL_TRUE : GL_FALSE);
  if (g_state.zMode.enable) {
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(functions[g_state.zMode.func & 7]);
  } else if (g_state.zMode.update) {
    // GL only writes depth with the test enabled. An always-pass test
    // represents GX depth writes with comparison disabled.
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
  } else {
    glDisable(GL_DEPTH_TEST);
  }
}

// Only RGBA6_Z24 stores an alpha channel in the EFB. Other formats
// supply an opaque destination alpha to blending and copies.
static bool EfbHasAlpha() { return (g_state.bp[0x43] & 7) == 1; }

static float EfbClearAlpha(uint8_t alpha) {
  return EfbHasAlpha() ? alpha / 255.f : 1.f;
}

// Preserve RGB and depth when changing from an alpha-bearing EFB format.
static void MakeEfbAlphaOpaque() {
  GLfloat clear[4];
  glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
  glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
  glClearColor(0.f, 0.f, 0.f, 1.f);
  glClear(GL_COLOR_BUFFER_BIT);
  glClearColor(clear[0], clear[1], clear[2], clear[3]);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
}

// Apply the GX blend state (BP 0x41 = PE_CMODE0). Without it every draw is
// opaque, so alpha fades (the WARNING "press" blink), transparent UI and the
// dialogue window never composite. The src/dst factor tables follow the
// documented GX->GL factor order (src uses DST_COLOR at index 2/3, dst uses
// SRC_COLOR).
static void ApplyBlend() {
  uint32_t cm = g_state.bp[0x41];
  bool enable = cm & 1;
  bool subtract = (cm >> 11) & 1;
  int dstF = (cm >> 5) & 7;
  int srcF = (cm >> 8) & 7;
  // GX may write only alpha or depth for a pass. Preserve the other EFB
  // channels so these passes cannot overwrite the scene's color.
  const GLboolean rgb = (cm & 8) ? GL_TRUE : GL_FALSE;
  glColorMask(rgb, rgb, rgb, EfbHasAlpha() && (cm & 16) ? GL_TRUE : GL_FALSE);
  if (!enable && (cm & 2)) {
    static constexpr GLenum logic_ops[16] = {
      GL_CLEAR, GL_AND, GL_AND_REVERSE, GL_COPY, GL_AND_INVERTED, GL_NOOP,
      GL_XOR, GL_OR, GL_NOR, GL_EQUIV, GL_INVERT, GL_OR_REVERSE,
      GL_COPY_INVERTED, GL_OR_INVERTED, GL_NAND, GL_SET
    };
    glDisable(GL_BLEND);
    glEnable(GL_COLOR_LOGIC_OP);
    glLogicOp(logic_ops[(cm >> 12) & 15]);
    return;
  }
  glDisable(GL_COLOR_LOGIC_OP);
  if (!enable) { glDisable(GL_BLEND); return; }
  static const GLenum srcMap[8] = {
      GL_ZERO, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR,
      GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
  static const GLenum dstMap[8] = {
      GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR,
      GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
  glEnable(GL_BLEND);
  if (subtract) {
    glBlendEquation(GL_FUNC_REVERSE_SUBTRACT);
    glBlendFunc(GL_ONE, GL_ONE);
  } else {
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(srcMap[srcF], dstMap[dstF]);
  }
}

// Backface culling from BP 0x00 (GEN_MODE), bits 14-15: 0 none, 1 cull back,
// 2 cull front, 3 cull all.
//
// The subtlety is which way round GL is told about it. Our projection negates
// Y, so a triangle that is counter-clockwise on the console arrives clockwise
// here. Rather than fight that per draw, front-facing is declared clockwise and
// the cull target left at GL's default back face; culling the front is then a
// matter of declaring counter-clockwise instead. Switching glCullFace while
// leaving the default GL_CCW winding removes the opposite half of the scene --
// that is what took out foliage and text on the first attempt.
//
// NWII_NOCULL=1 disables culling entirely.
static void ApplyCullMode() {
  static const bool no_cull = std::getenv("NWII_NOCULL") != nullptr;
  const uint8_t m = g_state.cullMode;
  if (no_cull || m == 0) {
    glDisable(GL_CULL_FACE);
    return;
  }
  glEnable(GL_CULL_FACE);
  glCullFace(m == 3 ? GL_FRONT_AND_BACK : GL_BACK);
  glFrontFace(m == 2 ? GL_CCW : GL_CW);
}

static bool s_legacy_texgen = true;

static void EmitVertex(const VertexData &vtx) {
  BatchVertex bv = {0};
  if (vtx.has_color) {
    bv.r = vtx.color[0];
    bv.g = vtx.color[1];
    bv.b = vtx.color[2];
    bv.a = vtx.color[3];
  } else {
    bv.r = bv.g = bv.b = bv.a = 1.f;
  }
  // GX uses the second color for channel 1 only when both colors are present.
  // A lone second color supplies channel 0 instead.
  if (!vtx.has_color && vtx.has_color1) {
    bv.r = vtx.color1[0]; bv.g = vtx.color1[1];
    bv.b = vtx.color1[2]; bv.a = vtx.color1[3];
  }
  if (vtx.has_color && vtx.has_color1) {
    bv.r1 = vtx.color1[0]; bv.g1 = vtx.color1[1];
    bv.b1 = vtx.color1[2]; bv.a1 = vtx.color1[3];
  } else {
    bv.r1 = bv.g1 = bv.b1 = bv.a1 = 1.f;
  }
  if (vtx.has_norm && vtx.pre_xf) {
    bv.nx = vtx.norm[0]; bv.ny = vtx.norm[1]; bv.nz = vtx.norm[2];
  } else if (vtx.has_norm) {
    // Normal matrix for a position matrix index: 3 * (idx & 31), three rows
    // of three (XF normal matrix bank layout).
    int nb = 3 * (vtx.posMtxIdx & 31);
    const float *nm = g_state.normalMatrices;
    if (nb + 9 <= 96) {
      bv.nx = vtx.norm[0] * nm[nb + 0] + vtx.norm[1] * nm[nb + 1] +
              vtx.norm[2] * nm[nb + 2];
      bv.ny = vtx.norm[0] * nm[nb + 3] + vtx.norm[1] * nm[nb + 4] +
              vtx.norm[2] * nm[nb + 5];
      bv.nz = vtx.norm[0] * nm[nb + 6] + vtx.norm[1] * nm[nb + 7] +
              vtx.norm[2] * nm[nb + 8];
    } else {
      bv.nx = vtx.norm[0]; bv.ny = vtx.norm[1]; bv.nz = vtx.norm[2];
    }
  }
  float legacy_u = 0, legacy_v = 0;
  if (vtx.has_tex[0]) {
    legacy_u = vtx.tex[0][0];
    legacy_v = vtx.tex[0][1];
    int ti = vtx.texMtxIdx[0];
    if (g_state.numTexGens > 0 && ti >= 30 && ti * 4 + 8 <= 256) {
      const float *m = &g_state.posMatrices[ti * 4];
      if (m[0] || m[1] || m[3] || m[4] || m[5] || m[7]) {
        float s = vtx.tex[0][0], t = vtx.tex[0][1];
        legacy_u = m[0] * s + m[1] * t + m[2] + m[3];
        legacy_v = m[4] * s + m[5] * t + m[6] + m[7];
      }
    }
  }
  for (int i = 0; i < 8; ++i) {
    bv.tex[i][0] = legacy_u; bv.tex[i][1] = legacy_v; bv.tex[i][2] = 1;
    if (s_legacy_texgen || i >= g_state.numTexGens) continue;
    uint32_t info = g_state.xf[0x40 + i];
    unsigned source = (info >> 7) & 31;
    float input[3] = {0.f, 0.f, 1.f};
    if (source == 0 && vtx.has_pos)
      std::memcpy(input, vtx.raw_pos, sizeof(input));
    else if (source == 1 && vtx.has_norm)
      std::memcpy(input, vtx.raw_norm, sizeof(input));
    else if (source >= 5 && source <= 12 && vtx.has_tex[source - 5]) {
      input[0] = vtx.tex[source - 5][0]; input[1] = vtx.tex[source - 5][1];
    } else if (source > 12 || (source >= 2 && source <= 4))
      continue;
    GenerateRegularTexCoord(info, vtx.texMtxIdx[i], g_state.posMatrices,
                            g_state.xf[0x50 + i], (g_state.xf[0x12] & 1) != 0,
                            g_state.postMatrices, g_state.postMatrixRows, input, bv.tex[i]);
  }

  float x = vtx.pos[0], y = vtx.pos[1], z = vtx.pos[2];
  int mtx_base = vtx.posMtxIdx * 4;
  if (vtx.pre_xf) {
    // Already transformed at decode with the per-draw matrix snapshot.
    bv.x = x;
    bv.y = y;
    bv.z = z;
  } else if (vtx.has_pos && mtx_base + 12 <= 256) {
    const float *mm = g_state.posMatrices;
    bv.x = x * mm[mtx_base + 0] + y * mm[mtx_base + 1] + z * mm[mtx_base + 2] +
           mm[mtx_base + 3];
    bv.y = x * mm[mtx_base + 4] + y * mm[mtx_base + 5] + z * mm[mtx_base + 6] +
           mm[mtx_base + 7];
    bv.z = x * mm[mtx_base + 8] + y * mm[mtx_base + 9] + z * mm[mtx_base + 10] +
           mm[mtx_base + 11];
  } else {
    bv.x = x;
    bv.y = y;
    bv.z = z;
  }

  if (LegacyDepth() && !CurrentIsPerspective())
    bv.z = 0.0f;
  static const bool s_vtxtrace_v = std::getenv("NWII_VTXTRACE") != nullptr;
  if (s_vtxtrace_v) {
    static int vn = 0;
    if (vn++ < 14)
      printf("[VTX] raw=(%.1f,%.1f,%.1f) view=(%.1f,%.1f,%.1f) uv=(%.3f,%.3f) "
             "tex0=%ux%u fmt=%u\n",
             vtx.pos[0], vtx.pos[1], vtx.pos[2], bv.x, bv.y, bv.z, bv.tex[0][0], bv.tex[0][1],
             g_state.texStages[0].width, g_state.texStages[0].height,
             g_state.texStages[0].format);
  }
  s_batch.push_back(bv);
}

static bool s_batch_open = false;
uint64_t g_stat_batches = 0;

// Everything a draw's settings are made from. The game sends most of it again for each
// object; when it comes out the same, the next triangles join the ones before.
struct DrawInputs {
  uint32_t bp[256], xf[256];
  int16_t colors[4][4], constants[4][4];
  float lights[8][16], projection[7];
  uint32_t projection_type;
};
static DrawInputs s_batch_inputs;
static bool s_inputs_changed = false;

static void CopyInputs(DrawInputs& to) {
  std::memcpy(to.bp, g_state.bp, sizeof(to.bp));
  std::memcpy(to.xf, g_state.xf, sizeof(to.xf));
  std::memcpy(to.colors, g_state.tevColors, sizeof(to.colors));
  std::memcpy(to.constants, g_state.tevKonstColors, sizeof(to.constants));
  std::memcpy(to.lights, g_state.lights, sizeof(to.lights));
  std::memcpy(to.projection, g_state.projection, sizeof(to.projection));
  to.projection_type = g_state.projType;
}

static bool SameInputs() {
  const DrawInputs& was = s_batch_inputs;
  return !std::memcmp(was.bp, g_state.bp, sizeof(was.bp)) &&
         !std::memcmp(was.xf, g_state.xf, sizeof(was.xf)) &&
         !std::memcmp(was.colors, g_state.tevColors, sizeof(was.colors)) &&
         !std::memcmp(was.constants, g_state.tevKonstColors, sizeof(was.constants)) &&
         !std::memcmp(was.lights, g_state.lights, sizeof(was.lights)) &&
         !std::memcmp(was.projection, g_state.projection, sizeof(was.projection)) &&
         was.projection_type == g_state.projType;
}

static int s_compiles_this_frame = 0;
uint64_t g_stat_compiles = 0, g_stat_compile_us = 0;
static const int kMaxCompilesPerFrame = 12;
// Set by SetupDrawState when the draw's shader isn't ready: DrawPrimitive then
// skips emitting its vertices instead of drawing them with the wrong shader.
static bool s_skip_draw = false;

static void SetupDrawState(const GXCommand &cmd);
static void EmitPrimitive(const GXCommand &cmd);

static void DrawPrimitive(const GXCommand &cmd) {
  const auto &v = cmd.vertices;
  const size_t n = v.size();
  if (n == 0)
    return;

  // Log suspect projected geometry without changing the draw. This is opt-in
  // and rate limited so the title scene can be inspected in a playtest.
  static const bool geomtrace = std::getenv("NWII_GEOMTRACE") != nullptr;
  if (geomtrace && g_state.projSet && g_state.projType == 0 && n >= 3) {
    static auto trace_window = std::chrono::steady_clock::now();
    static int reports = 0;
    auto now = std::chrono::steady_clock::now();
    if (now - trace_window >= std::chrono::seconds(2)) {
      trace_window = now;
      reports = 0;
    }
    if (reports < 12) {
      float min_z = 1e30f, max_z = -1e30f, max_ndc = 0;
      unsigned behind = 0, near_zero = 0, no_snapshot = 0;
      for (const auto& a : v) {
        float x = a.pos[0], y = a.pos[1], z = a.pos[2];
        if (!a.pre_xf) {
          unsigned base = (unsigned)a.posMtxIdx * 4;
          if (base + 12 <= 256) {
            const float* m = &g_state.posMatrices[base];
            float xx = m[0]*x + m[1]*y + m[2]*z + m[3];
            float yy = m[4]*x + m[5]*y + m[6]*z + m[7];
            z = m[8]*x + m[9]*y + m[10]*z + m[11];
            x = xx; y = yy;
          }
          ++no_snapshot;
        }
        min_z = std::min(min_z, z);
        max_z = std::max(max_z, z);
        float w = s_proj[11]*z + s_proj[15];
        if (w <= 0) ++behind;
        if (w > 0 && w < 0.1f) ++near_zero;
        if (w > 0.0001f) {
          float sx = (s_proj[0]*x + s_proj[8]*z + s_proj[12]) / w;
          float sy = (s_proj[5]*y + s_proj[9]*z + s_proj[13]) / w;
          max_ndc = std::max(max_ndc, std::max(std::abs(sx), std::abs(sy)));
        }
      }
      if (max_ndc > 8 || behind || near_zero || no_snapshot) {
        ++reports;
        printf("[GEOM] prim=%02X n=%zu z=[%.3f,%.3f] ndc=%.2f behind=%u near=%u unsnap=%u pm=%u proj=[%.4f %.4f %.4f %.4f] v0=[%.3f %.3f %.3f] v1=[%.3f %.3f %.3f] v2=[%.3f %.3f %.3f]\n",
               cmd.prim_type, n, min_z, max_z, max_ndc, behind, near_zero,
               no_snapshot, (unsigned)v[0].posMtxIdx, s_proj[0], s_proj[5],
               s_proj[10], s_proj[11], v[0].pos[0], v[0].pos[1], v[0].pos[2],
               v[1].pos[0], v[1].pos[1], v[1].pos[2],
               v[2].pos[0], v[2].pos[1], v[2].pos[2]);
      }
    }
  }

  static const bool s_drawlog = std::getenv("NWII_DRAWLOG") != nullptr;
  if (s_drawlog) {
    static int dn = 0;
    if (dn < 40) {

      printf("[DRAW %02d] prim=0x%02X verts=%zu hash=%llx tex0=%dx%d fmt=%d "
             "map=%d "
             "| bp00=%06X F3=%06X C0=%06X C1=%06X C2=%06X C3=%06X 28=%06X "
             "cp50=%08X\n",
             dn, cmd.prim_type, n,
             (unsigned long long)g_state.GetShaderHash(cmd.prim_type),
             g_state.texStages[0].width, g_state.texStages[0].height,
             g_state.texStages[0].format, (int)g_state.tevStages[0].texMap,
             g_state.bp[0x00], g_state.bp[0xF3], g_state.bp[0xC0],
             g_state.bp[0xC1], g_state.bp[0xC2], g_state.bp[0xC3],
             g_state.bp[0x28], g_state.cp[0x50]);

      uint32_t th = 2166136261u, nz = 0;
      uint32_t off = g_state.texStages[0].tlut_offset;
      for (uint32_t i = 0; i < 512 && off + i < sizeof(g_state.tlutMem); ++i) {
        uint8_t b = g_state.tlutMem[off + i];
        th = (th ^ b) * 16777619u;
        if (b)
          ++nz;
      }

      uint32_t dh = 2166136261u, dnz = 0;
      uint32_t base = g_state.texStages[0].base_addr;
      if (g_ctx_ptr) {
        for (uint32_t i = 0; i < 2048; ++i) {
          uint8_t b = g_ctx_ptr->mmu.read8(base + i);
          dh = (dh ^ b) * 16777619u;
          if (b)
            ++dnz;
        }
      }
      printf("          tlut off=%u hash=%08X nonzero=%u/512 src=%08X | "
             "texdata base=%08X hash=%08X nonzero=%u/2048\n",
             off, th, nz, g_state.tlutSrcAddr, base, dh, dnz);
      ++dn;
    }
  }

  if (!s_batch_open) {
    SetupDrawState(cmd);
    s_batch_open = true;
    CopyInputs(s_batch_inputs);
    ++g_stat_batches;
  }
  if (s_skip_draw)
    return; // shader for this state not ready yet
  EmitPrimitive(cmd);
}

// The game's Bink blit: Cb, Cr and Y planes on maps 4, 3 and 0, which hold
// linear samples. Movies placed inside a scene add a transparency plane on map 5.
enum class MovieDraw { None, Opaque, Alpha };
static MovieDraw MovieDrawKind() {
  const auto &y = g_state.texStages[0], &cb = g_state.texStages[3], &cr = g_state.texStages[4];
  if (g_state.numTevStages != 4 || g_state.tevStages[0].texMap != 4 ||
      g_state.tevStages[1].texMap != 3 || g_state.tevStages[2].texMap != 0 ||
      y.format != 1 || cb.format != 1 || cr.format != 1 || y.width < 32 || y.height < 32 ||
      cb.width != cr.width || cb.height != cr.height)
    return MovieDraw::None;
  auto half = [](uint32_t c, uint32_t l) { return c * 2 >= l && c * 2 < l + 32; };
  if (!half(cb.width, y.width) || !half(cb.height, y.height)) return MovieDraw::None;
  const auto &a = g_state.texStages[5];
  return g_state.tevStages[3].texMap == 5 && a.format == 1 && a.width == y.width &&
                 a.height == y.height && a.base_addr
             ? MovieDraw::Alpha : MovieDraw::Opaque;
}

static void FindUniforms(GLShader& sh) {
  for (int i = 0; i < 8; i++) {
    sh.uTex[i] =
        glGetUniformLocation(sh.id, ("uTex" + std::to_string(i)).c_str());
    sh.uTexMtx[i] = glGetUniformLocation(
        sh.id, ("uTexMtx[" + std::to_string(i) + "]").c_str());
  }
  sh.uTevKColor = glGetUniformLocation(sh.id, "uTevKColor[0]");
  if (sh.uTevKColor < 0)
    sh.uTevKColor = glGetUniformLocation(sh.id, "uTevKColor");
  sh.uTexCoordScale = glGetUniformLocation(sh.id, "uTexCoordScale[0]");
  sh.uTexShrink = glGetUniformLocation(sh.id, "uTexShrink[0]");
  sh.uTevColor = glGetUniformLocation(sh.id, "uTevColor[0]");
  if (sh.uTevColor < 0)
    sh.uTevColor = glGetUniformLocation(sh.id, "uTevColor");
  static const bool s_gxtrace3 = std::getenv("NWII_GXTRACE") != nullptr;
  if (s_gxtrace3) {
    static int un = 0;
    if (un++ < 3)
      printf("[GXTRACE] uniforms: mvp=%d tevColor=%d tevKColor=%d\n",
             sh.uProjMtx, sh.uTevColor, sh.uTevKColor);
  }
  sh.uProjMtx = glGetUniformLocation(sh.id, "mvp");
  sh.uMatColor = glGetUniformLocation(sh.id, "uMatColor[0]");
  sh.uAmbColor = glGetUniformLocation(sh.id, "uAmbColor[0]");
  sh.uChanCtrl = glGetUniformLocation(sh.id, "uChanCtrl[0]");
  sh.uLightCol = glGetUniformLocation(sh.id, "uLightCol[0]");
  sh.uLightPos = glGetUniformLocation(sh.id, "uLightPos[0]");
  sh.uLightDir = glGetUniformLocation(sh.id, "uLightDir[0]");
  sh.uLightCosAtt = glGetUniformLocation(sh.id, "uLightCosAtt[0]");
  sh.uLightDistAtt = glGetUniformLocation(sh.id, "uLightDistAtt[0]");
  sh.uFogMode = glGetUniformLocation(sh.id, "uFogMode");
  sh.uFogParams = glGetUniformLocation(sh.id, "uFogParams");
  sh.uFogColor = glGetUniformLocation(sh.id, "uFogColor");
  sh.uFogRangeInfo = glGetUniformLocation(sh.id, "uFogRangeInfo");
  sh.uFogRange = glGetUniformLocation(sh.id, "uFogRange[0]");

}

// The shader that can draw everything, for effects whose own is not built yet.
bool g_general_always = false; // for comparing pictures in a test
uint64_t g_stat_general = 0;
static GLShader s_general = {0};
static GLint s_general_stages, s_general_stage, s_general_swap, s_general_test, s_general_ref;
static bool GeneralReady() {
  if (s_general.id) return true;
  static uint64_t key = 0;
  static bool asked = false;
  if (!asked) {
    if (!program_cache::running() && !g_general_always) return false;
    asked = true;
    const auto src = GenerateGeneralShader();
    s_general.id = program_cache::ask(src.vertex_source.c_str(), src.fragment_source.c_str(), CompileShader, key);
  } else s_general.id = program_cache::fetch(key);
  if (!s_general.id) return false;
  FindUniforms(s_general);
  s_general_stages = glGetUniformLocation(s_general.id, "uStages");
  s_general_stage = glGetUniformLocation(s_general.id, "uStage[0]");
  s_general_swap = glGetUniformLocation(s_general.id, "uSwap[0]");
  s_general_test = glGetUniformLocation(s_general.id, "uAlphaTest");
  s_general_ref = glGetUniformLocation(s_general.id, "uAlphaRef");
  return true;
}

static void SetupDrawState(const GXCommand &cmd) {
  // Keep the known-good Bink blit on its existing coordinate path.
  static const bool legacy = std::getenv("NWII_LEGACY_TEXGEN") != nullptr;
  const bool video_texgen = MovieDrawKind() != MovieDraw::None;
  s_legacy_texgen = legacy || video_texgen;
  static const bool use_shader = (std::getenv("NWII_NOSHADER") == nullptr);
  if (!use_shader)
    return;

  // Strips, fans and quads are all sent as triangles and share a shader.
  uint64_t hash = g_state.GetShaderHash(0x90);

  if (!g_stat_hash0)
    g_stat_hash0 = hash;
  g_stat_shaders = (uint64_t)s_shader_cache.size();
  s_skip_draw = false;
  auto it = s_shader_cache.find(hash);
  if (it != s_shader_cache.end()) {
    if (it->second.awaited) {
      if (const GLuint id = program_cache::fetch(it->second.awaited)) {
        it->second = {id};
        FindUniforms(it->second);
      }
    }
    if (it->second.awaited || (g_general_always && GeneralReady())) {
      s_active_shader = s_general;
      ++g_stat_general;
    } else if (!it->second.id) {
      s_skip_draw = true;
      return;
    } else s_active_shader = it->second;
  } else if (s_compiles_this_frame >= kMaxCompilesPerFrame && !GeneralReady()) {
    // Shader not compiled yet and out of budget this frame: skip the draw
    // rather than render this geometry with whatever shader is bound —
    // wrong TEV/texture/uniforms is the "каша". The cache fills over the
    // next few frames, so the geometry appears once its shader is ready.
    s_skip_draw = true;
    return;
  } else {
    ++s_compiles_this_frame;
    ++g_stat_compiles;
    struct CompileTimer {
      std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
      ~CompileTimer() {
        g_stat_compile_us += (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start).count();
      }
    } compile_timer;
    auto src = GenerateTEVShader(g_state, cmd.prim_type);
    if (nwii_tev_video_trace_enabled() &&
        (g_state.numTevStages > 1 || g_state.texStages[0].height == 448)) {
      fprintf(stderr, "[TEVTRACE] hash=%llx stages=%u\n",
              (unsigned long long)hash, (unsigned)g_state.numTevStages);
      for (int i = 0; i < g_state.numTevStages; ++i) {
        const auto &s = g_state.tevStages[i];
        fprintf(stderr, "[TEVTRACE] stage=%d map=%u coord=%u C=%06X A=%06X\n",
                i, (unsigned)s.texMap, (unsigned)s.texCoord,
                g_state.bp[0xC0 + i * 2], g_state.bp[0xC1 + i * 2]);
      }
      if (g_state.texStages[0].height == 448)
        fprintf(stderr, "[TEVTRACE] video fragment shader:\n%s\n", src.fragment_source.c_str());
      for (int i = 0; i < 8; ++i) {
        const auto &t = g_state.texStages[i];
        if (t.base_addr) fprintf(stderr, "[TEVTRACE] tex=%d addr=%08X size=%ux%u fmt=%u\n",
                                 i, t.base_addr, t.width, t.height, t.format);
      }
    }
    static const bool s_shdump1 = std::getenv("NWII_SHADERDUMP") != nullptr;
    if (s_shdump1) {
      static int sn = 0;
      if (sn++ < 2)
        printf("[SHADER %d] ==== FS ====\n%s\n============\n", sn,
               src.fragment_source.c_str());
    }
    GLShader sh = {};
    sh.uProjMtx = -1;
    for (int i = 0; i < 8; i++) {
      sh.uTex[i] = -1;
      sh.uTexMtx[i] = -1;
    }
    sh.uTevColor = sh.uTevKColor = -1;
    if (GeneralReady())
      sh.id = program_cache::ask(src.vertex_source.c_str(), src.fragment_source.c_str(), CompileShader, sh.awaited);
    else
      sh.id = program_cache::get(src.vertex_source.c_str(), src.fragment_source.c_str(), CompileShader);
    if (sh.id) sh.awaited = 0;
    if (!sh.id && !sh.awaited) {
      // Cache the failure so a bad shader cannot flood logs every frame.
      s_shader_cache[hash] = sh;
      s_skip_draw = true;
      return;
    }
    static const bool s_shdump2 = std::getenv("NWII_SHADERDUMP") != nullptr;
    if (s_shdump2) {
      static int vn2 = 0;
      if (vn2++ < 1) {
        printf("==== VS ====\n%s\n", src.vertex_source.c_str());
        GLint ok = 0;
        glGetProgramiv(sh.id, GL_LINK_STATUS, &ok);
        printf("link=%d\n", ok);
        char log[1024] = {0};
        GLsizei n = 0;
        glGetProgramInfoLog(sh.id, 1023, &n, log);
        if (n)
          printf("proglog: %s\n", log);
        GLint na = 0;
        glGetProgramiv(sh.id, GL_ACTIVE_UNIFORMS, &na);
        printf("active uniforms=%d:", na);
        for (GLint i = 0; i < na; i++) {
          char nm[64];
          GLsizei len;
          GLint sz;
          GLenum ty;
          glGetActiveUniform(sh.id, i, 63, &len, &sz, &ty, nm);
          printf(" %s", nm);
        }
        printf("\n");
      }
    }
    if (sh.id) FindUniforms(sh);
    s_shader_cache[hash] = sh;
    s_active_shader = sh.id ? sh : s_general;
    if (!sh.id) ++g_stat_general;
    if (gx_trace())
      printf("[GXTRACE] Compiled new shader! Hash: %llx\n",
             (unsigned long long)hash);
  }

  glUseProgram(s_active_shader.id);
  if (s_active_shader.id == s_general.id) {
    const GeneralSettings now = SettingsFor(g_state);
    glUniform1i(s_general_stages, now.stages);
    glUniform4iv(s_general_stage, now.stages, now.stage[0]);
    glUniform4iv(s_general_swap, 4, now.swap[0]);
    glUniform4iv(s_general_test, 1, now.alpha_test);
    glUniform2fv(s_general_ref, 1, now.alpha_ref);
  }
  ApplyViewport();
  ApplyProjection(s_active_shader.uProjMtx);
  ApplyZMode();
  ApplyBlend();
  ApplyCullMode();
  ApplyScissor();

  for (int i = 0; i < 8; ++i) {
    if (g_state.texStages[i].base_addr != 0 && s_active_shader.uTex[i] >= 0) {
      glUniform1i(s_active_shader.uTex[i], i);
    }
  }

  // The Bink blit uses the established normalized coordinates. Other
  // draws use the GX scale registers when the guest has written them.
  if (s_active_shader.uTexShrink >= 0) {
    glUniform1fv(s_active_shader.uTexShrink, 8, s_texture_shrink);
  }
  if (s_active_shader.uTexCoordScale >= 0) {
    float scale[16] = {};
    if (!video_texgen) {
      for (int i = 0; i < 16; ++i)
        if (g_state.texCoordScaleWritten & (1u << i))
          scale[i] = float((g_state.bp[0x30 + i] & 0xFFFFu) + 1u);
    }
    glUniform2fv(s_active_shader.uTexCoordScale, 8, scale);
  }

  // XF channel state changes every frame (material fades, light motion), so
  // it is uploaded per draw run rather than baked into the shader.
  {
    auto unpack = [](uint32_t c, float *o) {
      o[0] = ((c >> 24) & 0xFF) / 255.f;
      o[1] = ((c >> 16) & 0xFF) / 255.f;
      o[2] = ((c >> 8) & 0xFF) / 255.f;
      o[3] = (c & 0xFF) / 255.f;
    };
    float mat[8], amb[8];
    unpack(g_state.xf[0x00C], mat);
    unpack(g_state.xf[0x00D], mat + 4);
    unpack(g_state.xf[0x00A], amb);
    unpack(g_state.xf[0x00B], amb + 4);
    if (s_active_shader.uMatColor >= 0)
      glUniform4fv(s_active_shader.uMatColor, 2, mat);
    if (s_active_shader.uAmbColor >= 0)
      glUniform4fv(s_active_shader.uAmbColor, 2, amb);
    if (s_active_shader.uChanCtrl >= 0) {
      GLint cc[4] = {(GLint)g_state.xf[0x00E], (GLint)g_state.xf[0x00F],
                     (GLint)g_state.xf[0x010], (GLint)g_state.xf[0x011]};
      glUniform1iv(s_active_shader.uChanCtrl, 4, cc);
    }
    float lcol[32], lpos[32], ldir[32], lcos[32], ldist[32];
    for (int i = 0; i < 8; i++) {
      const float *L = g_state.lights[i];
      uint32_t c;
      std::memcpy(&c, &L[3], 4);
      unpack(c, lcol + i * 4);
      lcos[i * 4 + 0] = L[4]; lcos[i * 4 + 1] = L[5]; lcos[i * 4 + 2] = L[6];
      lcos[i * 4 + 3] = 0.f;
      ldist[i * 4 + 0] = L[7]; ldist[i * 4 + 1] = L[8]; ldist[i * 4 + 2] = L[9];
      ldist[i * 4 + 3] = 0.f;
      lpos[i * 4 + 0] = L[10]; lpos[i * 4 + 1] = L[11]; lpos[i * 4 + 2] = L[12];
      lpos[i * 4 + 3] = 0.f;
      ldir[i * 4 + 0] = L[13]; ldir[i * 4 + 1] = L[14]; ldir[i * 4 + 2] = L[15];
      ldir[i * 4 + 3] = 0.f;
    }
    if (s_active_shader.uLightCol >= 0)
      glUniform4fv(s_active_shader.uLightCol, 8, lcol);
    if (s_active_shader.uLightPos >= 0)
      glUniform4fv(s_active_shader.uLightPos, 8, lpos);
    if (s_active_shader.uLightDir >= 0)
      glUniform4fv(s_active_shader.uLightDir, 8, ldir);
    if (s_active_shader.uLightCosAtt >= 0)
      glUniform4fv(s_active_shader.uLightCosAtt, 8, lcos);
    if (s_active_shader.uLightDistAtt >= 0)
      glUniform4fv(s_active_shader.uLightDistAtt, 8, ldist);
  }

  // Fog parameters are dynamic BP registers and do not change the shader key.
  if (s_active_shader.uFogMode >= 0) {
    const uint32_t a = g_state.bp[0xEE], c = g_state.bp[0xF1];
    const unsigned type = (c >> 21) & 7;
    const int mode = (type == 2 || type >= 4) ? int(type | (((c >> 20) & 1) << 3)) : 0;
    glUniform1i(s_active_shader.uFogMode, mode);
    if (mode) {
      auto fog_float = [](uint32_t v) {
        uint32_t bits = ((v & 0x80000u) << 12) | (((v >> 11) & 255u) << 23) |
                        ((v & 2047u) << 12);
        float f;
        std::memcpy(&f, &bits, sizeof(f));
        if (!std::isfinite(f)) return (bits >> 31) ? -1.0e20f : 1.0e20f;
        return f;
      };
      float av = fog_float(a), cv = fog_float(c);
      if (((a >> 11) & 255) == 255 && ((c >> 11) & 255) == 255) {
        av = 0.0f;
        cv = ((a | c) & 0x80000u) ? 1.0e20f : -1.0e20f;
      }
      glUniform4f(s_active_shader.uFogParams, av, cv, float(g_state.bp[0xEF] & 0xFFFFFFu),
                  float(g_state.bp[0xF0] & 31u));
      const uint32_t color = g_state.bp[0xF2];
      glUniform3f(s_active_shader.uFogColor, float((color >> 16) & 255),
                  float((color >> 8) & 255), float(color & 255));
      const uint32_t range = g_state.bp[0xE8];
      float width = HasValidViewport() ? 2.0f * std::abs(ViewportRegister(0)) : 640.0f;
      if (width < 1.0f) width = 640.0f;
      float center = (float(int(range & 1023u) - 342) / width) * 2.0f - 1.0f;
      glUniform2f(s_active_shader.uFogRangeInfo, center, (range & 1024u) ? width : 0.0f);
      if (range & 1024u) {
        float k[10];
        for (unsigned i = 0; i < 5; ++i) {
          uint32_t v = g_state.bp[0xE9 + i];
          k[2*i] = float((v >> 12) & 4095u) / 64.0f;
          k[2*i+1] = float(v & 4095u) / 64.0f;
        }
        glUniform1fv(s_active_shader.uFogRange, 10, k);
      }
    }
  }

  float kcolor[16] = {0};
  float color[16] = {0};

  for (int i = 0; i < 8; i++) {
    if (s_active_shader.uTexMtx[i] >= 0) {
      float mat[16] = {0};
      mat[0] = mat[5] = mat[10] = mat[15] = 1.0f;
      glUniformMatrix4fv(s_active_shader.uTexMtx[i], 1, GL_FALSE, mat);
    }
  }

  for (int i = 0; i < 4; ++i) {
    for (int c = 0; c < 4; ++c) {
      color[i * 4 + c] = g_state.tevColors[i][c] / 255.0f;
      kcolor[i * 4 + c] = g_state.tevKonstColors[i][c] / 255.0f;
    }
  }

  if (nwii_video_draws_enabled() && g_state.texStages[0].height == 448) {
    static int count = 0;
    if (count < 100) {
      const auto &s = g_state.tevStages[0];
      fprintf(stderr, "[VIDDRAW] %d stages=%u map=%u coord=%u blend=%06X gen=%06X C=%06X A=%06X KSEL=%06X", count++,
              (unsigned)g_state.numTevStages, (unsigned)s.texMap, (unsigned)s.texCoord,
              g_state.bp[0x41], g_state.bp[0x00], g_state.bp[0xC0], g_state.bp[0xC1], g_state.bp[0xF6]);
      for (int i = 0; i < 4; ++i) {
        fprintf(stderr, " C%d=(%.3f,%.3f,%.3f,%.3f) K%d=(%.3f,%.3f,%.3f,%.3f)", i,
                color[i*4], color[i*4+1], color[i*4+2], color[i*4+3], i,
                kcolor[i*4], kcolor[i*4+1], kcolor[i*4+2], kcolor[i*4+3]);
      }
      fprintf(stderr, "\n");
    }
  }

  static const bool s_tevtrace = std::getenv("NWII_TEVTRACE") != nullptr;
  if (s_tevtrace) {
    static int tn = 0;
    if (tn++ < 4)
      printf("[TEV] bp E0=%06X E1=%06X E2=%06X E3=%06X | "
             "color0=(%.2f,%.2f,%.2f,%.2f) color1=(%.2f,%.2f,%.2f,%.2f)\n",
             g_state.bp[0xE0], g_state.bp[0xE1], g_state.bp[0xE2],
             g_state.bp[0xE3], color[0], color[1], color[2], color[3], color[4],
             color[5], color[6], color[7]);
  }
  if (s_active_shader.uTevKColor >= 0)
    glUniform4fv(s_active_shader.uTevKColor, 4, kcolor);
  if (s_active_shader.uTevColor >= 0)
    glUniform4fv(s_active_shader.uTevColor, 4, color);
}

static void EmitPrimitive(const GXCommand &cmd) {
  const auto &v = cmd.vertices;
  const size_t n = v.size();

  // Neighbouring triangles share vertices, so each is sent once and named by number.
  const uint32_t base = (uint32_t)s_batch.size();
  auto triangle = [base](size_t a, size_t b, size_t c) {
    s_indices.push_back(base + (uint32_t)a);
    s_indices.push_back(base + (uint32_t)b);
    s_indices.push_back(base + (uint32_t)c);
  };
  switch (cmd.prim_type) {
  case 0x80:
  case 0x88: // GX_DRAW_QUADS_2 has the same vertex order.
    for (size_t i = 0; i + 3 < n; i += 4) {
      triangle(i, i + 1, i + 2);
      triangle(i + 2, i + 3, i);
    }
    break;
  case 0x90:
    for (size_t i = 0; i + 2 < n; i += 3) triangle(i, i + 1, i + 2);
    break;
  case 0x98:
    for (size_t i = 2; i < n; i++) {
      if (i & 1) triangle(i - 1, i - 2, i);
      else triangle(i - 2, i - 1, i);
    }
    break;
  case 0xA0:
    for (size_t i = 2; i < n; i++) triangle(0, i - 1, i);
    break;
  default:
    return;
  }
  for (const auto &vtx : v) EmitVertex(vtx);
}

class RendererGL : public IRenderer {
public:
  RendererGL() = default;
  ~RendererGL() override = default;

  void Initialize(void *window) override { m_window = window; }

  void Render(const std::vector<GXCommand> &commands) override {
    // Presentation changes the GL viewport outside the GX renderer.
    s_viewport_applied = false;
    gl_filter::forget();
    nwii::runtime::hle::TextureCache::get().begin_frame();
    // Texture eviction can unbind objects on every unit. Track bindings only
    // within this render pass, after eviction has completed.
    std::array<GLuint, 8> last_bound_textures{};
    // GX texture modes belong to the texture unit, even when two units
    // reference the same image. Use independent GL sampler objects.
    static std::array<GLuint, 8> samplers{};
    static std::array<uint32_t, 8> configured_modes = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
    std::array<uint32_t, 8> last_sampler_modes;
    last_sampler_modes.fill(UINT32_MAX);
    if (!samplers[0]) glGenSamplers(8, samplers.data());
    auto bind_sampler = [&](int unit, bool video) {
      const uint32_t mode = video ? UINT32_MAX - 1 :
          g_state.bp[unit < 4 ? 0x80 + unit : 0xA0 + unit - 4];
      if (last_sampler_modes[unit] == mode) return;
      last_sampler_modes[unit] = mode;
      if (video) { glBindSampler(unit, 0); return; }
      if (configured_modes[unit] == mode) { glBindSampler(unit, samplers[unit]); return; }
      configured_modes[unit] = mode;
      auto wrap = [](uint32_t value) -> GLenum {
        return value == 1 ? GL_REPEAT : value == 2 ? GL_MIRRORED_REPEAT : GL_CLAMP_TO_EDGE;
      };
      glSamplerParameteri(samplers[unit], GL_TEXTURE_WRAP_S, wrap(mode & 3));
      glSamplerParameteri(samplers[unit], GL_TEXTURE_WRAP_T, wrap((mode >> 2) & 3));
      glSamplerParameteri(samplers[unit], GL_TEXTURE_MAG_FILTER, (mode & 0x10) ? GL_LINEAR : GL_NEAREST);
      const unsigned min_filter = (mode >> 5) & 7;
      glSamplerParameteri(samplers[unit], GL_TEXTURE_MIN_FILTER,
          (min_filter == 1 || min_filter == 3 || min_filter == 5) ? GL_LINEAR : GL_NEAREST);
      glBindSampler(unit, samplers[unit]);
    };
    static bool audit_taken = false;
    s_audit_active = false;
    s_menu_trace = false;
    if (!s_menu_trace_done) {
      static const char* const trigger = std::getenv("NWII_MENU_TRACE_TRIGGER");
      if (trigger) {
        if (FILE* file = std::fopen(trigger, "rb")) {
          std::fclose(file);
          s_menu_trace = true;
          s_menu_draw = s_menu_copies = 0;
          s_menu_image_saved = false;
          fprintf(stderr, "[Menu trace begin] frame=%u\n", s_menu_frame);
        }
      }
    }
    if (!audit_taken) {
      static const char* const trigger = std::getenv("NWII_DRAW_AUDIT_TRIGGER");
      if (trigger) {
        if (FILE* file = std::fopen(trigger, "rb")) {
          std::fclose(file);
          audit_taken = s_audit_active = true;
          s_audit_draw = 0;
          s_audit_previous.clear();
          fprintf(stderr, "[Draw audit] begin\n");
        }
      }
    }

    if (LegacyDepth()) {
      glDepthMask(GL_TRUE);
      glClear(GL_DEPTH_BUFFER_BIT);
    }
    s_compiles_this_frame = 0; // reset the per-frame shader compile budget
    if (g_state.pe_clear_pending) {
      g_state.pe_clear_pending = false;
      unsigned char cc[4];
      ::GX_GetClearColor(cc);
      glClearColor(cc[0] / 255.f, cc[1] / 255.f, cc[2] / 255.f, EfbClearAlpha(cc[3]));
      glDepthMask(GL_TRUE);
      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
      ApplyZMode();
    }

    for (const auto &cmd : commands) {
      // Capture a short command sequence around the first video frame.
      if (nwii_video_commands_enabled()) {
        static bool started = false;
        static int remaining = 0;
        if (!started && g_state.texStages[0].height == 448) {
          started = true;
          remaining = 600;
        }
        if (remaining > 0) {
          --remaining;
          if (cmd.type == GXCommandType::BPRegister)
            fprintf(stderr, "[VIDCMD] BP %02X=%06X\n", cmd.reg, cmd.val);
          else if (cmd.type == GXCommandType::DrawPrimitive)
            fprintf(stderr, "[VIDCMD] DRAW prim=%02X verts=%zu map=%u stages=%u tex0=%ux%u\n",
                    cmd.prim_type, cmd.vertices.size(), (unsigned)g_state.tevStages[0].texMap,
                    (unsigned)g_state.numTevStages, g_state.texStages[0].width,
                    g_state.texStages[0].height);
        }
      }

      // Copies, clears and uploads happen at once, behind everything drawn so far.
      // Other settings only count when the next triangles arrive.
      const bool draw = cmd.type == GXCommandType::DrawPrimitive;
      const bool at_once = cmd.type == GXCommandType::BPRegister &&
          (cmd.reg == 0x43 || cmd.reg == 0x52 || (cmd.reg >= 0x60 && cmd.reg <= 0x67));
      if (s_batch_open && (at_once || (draw && (s_batch.size() > kFullBatch || (s_inputs_changed && !SameInputs()))) ||
                           (g_plain_draws && !draw))) {
        FlushBatch();
        s_batch_open = false;
      }
      if (at_once) glDisable(GL_SCISSOR_TEST);
      if (draw) s_inputs_changed = false;
      if (cmd.type == GXCommandType::XFRegister) {
        int addr = cmd.reg;
        bool touched_proj = false;
        for (size_t i = 0; i < cmd.payload.size(); ++i) {
          int current_addr = addr + (int)i;
          static const bool trace_texgen = std::getenv("NWII_XF_TEXGEN_TRACE") != nullptr;
          if (trace_texgen && current_addr >= 0x103f && current_addr <= 0x1057) {
            static unsigned writes = 0;
            if (writes++ < 128) {
              uint32_t bits;
              std::memcpy(&bits, &cmd.payload[i], sizeof(bits));
              fprintf(stderr, "[XF texgen write] addr=%04x value=%08x\n", current_addr, bits);
            }
          }
          if (current_addr >= 0x1000 && current_addr < 0x1000 + 256) {
            s_inputs_changed = true;
            std::memcpy(&g_state.xf[current_addr - 0x1000], &cmd.payload[i], 4);
            if (current_addr >= 0x101A && current_addr <= 0x101F)
              s_viewport_written |= 1u << (current_addr - 0x101A);
          }
          if (current_addr >= 0x0000 && current_addr <= 0x00FF) {
            g_state.posMatrices[current_addr] = cmd.payload[i];
          } else if (current_addr >= 0x0400 && current_addr <= 0x045F) {
            g_state.normalMatrices[current_addr - 0x0400] = cmd.payload[i];
          } else if (current_addr >= 0x0500 && current_addr <= 0x05FF) {
            unsigned word = unsigned(current_addr - 0x0500);
            g_state.postMatrices[word] = cmd.payload[i];
            g_state.postMatrixRows[word / 4] |= uint8_t(1u << (word & 3));
          } else if (current_addr >= 0x0600 && current_addr <= 0x067F) {
            int li = (current_addr - 0x0600) / 16;
            s_inputs_changed = true;
            g_state.lights[li][(current_addr - 0x0600) % 16] = cmd.payload[i];
          } else if (current_addr >= 0x1020 && current_addr <= 0x1026) {
            g_state.projection[current_addr - 0x1020] = cmd.payload[i];
            if (current_addr == 0x1026) {
              std::memcpy(&g_state.projType, &cmd.payload[i], 4);
            }
            touched_proj = true;
          }
        }
        if (touched_proj) {
          g_state.projSet = true;
        }
      } else if (cmd.type == GXCommandType::BPRegister) {
        // Palette uploads and EFB copies can change a texture during a frame.
        if (cmd.reg == 0x65 || cmd.reg == 0x52)
          nwii::runtime::hle::TextureCache::get().invalidate_frame_cache();
        if (cmd.reg == 0x52 && (cmd.val & kSkippedCopy)) {
          if (cmd.val & 0x4000)
            for (auto& item : s_display_copies)
              if (item.address && item.address == g_state.efbCopyDest) item.skipped = true;
          continue;
        }
        const bool had_efb_alpha = EfbHasAlpha();
        s_inputs_changed = true;
        ApplyBPRegister((uint8_t)cmd.reg, cmd.val);
        if (cmd.reg == 0x43 && had_efb_alpha && !EfbHasAlpha())
          MakeEfbAlphaOpaque();
        if (cmd.reg == 0x52 && (cmd.val & 0x4000)) {
          SaveMenuTraceImage();
          SaveDisplayCopy(g_state.efbCopyDest, g_state.efbSrcX, g_state.efbSrcY,
                          g_state.efbW, g_state.efbH);
          if (cmd.val & 0x800) {
            unsigned char cc[4];
            ::GX_GetClearColor(cc);
            glClearColor(cc[0] / 255.f, cc[1] / 255.f, cc[2] / 255.f, EfbClearAlpha(cc[3]));
            glDepthMask(GL_TRUE);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            ApplyZMode();
            g_state.pe_clear_pending = false;
          }
        }
        // EFB copy WITHOUT bit14 = copy to a texture in guest RAM. Grab the
        // just-rendered pixels into a GL texture keyed by the destination
        // address; texture lookups on that address sample it directly
        // (render-to-texture: title backgrounds, portraits, effects).
        if (cmd.reg == 0x52 && !(cmd.val & 0x4000)) {
          if (s_menu_trace && s_menu_copies++ < 64)
            fprintf(stderr, "[Menu copy] frame=%u before=%u dest=%08x src=%u,%u size=%ux%u control=%06x\n",
                    s_menu_frame, s_menu_draw, g_state.efbCopyDest,
                    unsigned(g_state.efbSrcX), unsigned(g_state.efbSrcY),
                    unsigned(g_state.efbW), unsigned(g_state.efbH), cmd.val);
          if (s_audit_active)
            fprintf(stderr, "[Draw audit copy] before=%u dest=%08x src=%u,%u size=%ux%u control=%06x\n",
                    s_audit_draw, g_state.efbCopyDest, unsigned(g_state.efbSrcX),
                    unsigned(g_state.efbSrcY), unsigned(g_state.efbW),
                    unsigned(g_state.efbH), cmd.val);

          uint32_t dest = g_state.efbCopyDest;
          uint32_t w = g_state.efbW, h = g_state.efbH;
          if (BlurTrace()) SaveBlurStep("copy");
          if (BlurTrace())
            std::printf("[Blur] copy dest=%08X src=%u,%u size=%ux%u control=%06X stride=%u\n", dest, g_state.efbSrcX, g_state.efbSrcY, w, h, cmd.val, g_state.efbCopyStride);
          static const bool trace_efb = std::getenv("NWII_EFB_TRACE") != nullptr;
          if (trace_efb) {
            static std::unordered_map<uint64_t, bool> seen;
            uint64_t key = (uint64_t(dest) << 32) ^ (uint64_t(w) << 16) ^ h;
            if (seen.size() < 4096 && seen.emplace(key, true).second)
              printf("[EFB COPY] dest=%08X src=%u,%u size=%ux%u control=%06X\n",
                     dest, g_state.efbSrcX, g_state.efbSrcY, w, h, cmd.val);
          }
          if (dest && w > 0 && h > 0 && w <= 1024 && h <= 1024) {
            GLuint tex =
                nwii::runtime::hle::TextureCache::get().efb_storage(dest);
            if (!tex)
              glGenTextures(1, &tex);
            GLint previous_texture = 0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture);
            glBindTexture(GL_TEXTURE_2D, tex);
            // GX texture rows start at the top of the EFB. A framebuffer
            // copy in GL starts at the bottom, so flip the copied rows.
            // Reuse storage for repeated copies to the same guest address.
            static std::unordered_map<GLuint, std::array<uint32_t, 2>> copy_sizes;
            static const bool trace_reuse = std::getenv("NWII_EFB_STATS") != nullptr;
            static uint64_t copy_count = 0, allocation_count = 0;
            if (trace_reuse) ++copy_count;
            auto& size = copy_sizes[tex];
            // Bit 9 averages each 2x2 block. The game then samples a texture of
            // half the size, so a full-size copy would show only its corner.
            const bool halve = (cmd.val & 0x200) != 0;
            const uint32_t out_w = (halve ? std::max(1u, w / 2) : w) * PS, out_h = (halve ? std::max(1u, h / 2) : h) * PS;
            if (size[0] != out_w || size[1] != out_h) {
              glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, out_w, out_h, 0, GL_RGBA,
                           GL_UNSIGNED_BYTE, nullptr);
              size = {out_w, out_h};
              s_copy_scale[tex] = PS;
              if (trace_reuse) ++allocation_count;
            }
            if (trace_reuse && (copy_count == 1 || (copy_count & 1023u) == 0))
              fprintf(stderr, "[EFB reuse] copies=%llu allocations=%llu\n",
                      (unsigned long long)copy_count, (unsigned long long)allocation_count);
            static GLuint copy_fb = 0, attached_tex = 0;
            if (!copy_fb) glGenFramebuffers(1, &copy_fb);
            GLint read_fb = 0, draw_fb = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fb);
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fb);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)draw_fb);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, copy_fb);
            if (attached_tex != tex) {
              glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                     GL_TEXTURE_2D, tex, 0);
              attached_tex = tex;
            }
            int x = (int)g_state.efbSrcX, y = 480 - (int)g_state.efbSrcY - (int)h;
            glBlitFramebuffer(x * PS, y * PS, (x + (int)w) * PS, (y + (int)h) * PS, 0, (int)out_h, (int)out_w, 0,
                              GL_COLOR_BUFFER_BIT, halve ? GL_LINEAR : GL_NEAREST);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_fb);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw_fb);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glBindTexture(GL_TEXTURE_2D, (GLuint)previous_texture);
            nwii::runtime::hle::TextureCache::get().register_efb_texture(
                dest, tex, w * h / ((cmd.val & 0x200) ? 8 : 2)); // smallest size a copy can have
            if (cmd.val & 0x800) {
              unsigned char cc[4];
              ::GX_GetClearColor(cc);
              glClearColor(cc[0] / 255.f, cc[1] / 255.f, cc[2] / 255.f,
                           EfbClearAlpha(cc[3]));
              glDepthMask(GL_TRUE);
              glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
              ApplyZMode();
              g_state.pe_clear_pending = false;
            }
          }
        }
      } else if (cmd.type == GXCommandType::DrawPrimitive) {
        ++s_draws_since_display;
        if (!s_batch_open && g_ctx_ptr) {
          const auto &luma = g_state.texStages[0];
          const auto &cb = g_state.texStages[3];
          const auto &cr = g_state.texStages[4];
          const MovieDraw movie = MovieDrawKind();
          const bool video = movie != MovieDraw::None;
          if (video) {
            static std::unordered_map<uint64_t, bool> seen;
            const uint64_t key = (uint64_t(luma.base_addr) << 32) ^ (uint64_t(luma.width) << 16) ^
                luma.height ^ (uint64_t(movie == MovieDraw::Alpha) << 31);
            if (seen.size() < 64 && seen.emplace(key, true).second)
              printf("[Movie draw] Y=%08X %ux%u C=%ux%u alpha=%08X\n", luma.base_addr,
                     (unsigned)luma.width, (unsigned)luma.height, (unsigned)cb.width, (unsigned)cb.height,
                     movie == MovieDraw::Alpha ? g_state.texStages[5].base_addr : 0u);
          }
          std::array<GLuint, 3> movie_textures{};
          bool paced = false;
          // The pacer smooths full-screen movies by showing them slightly late.
          // A transparent movie is shown as decoded, so all planes match.
          if (movie == MovieDraw::Opaque && luma.width == 640 && luma.height == 448 &&
              cb.width == 320 && cb.height == 224) {
            auto timing = nwii::runtime::movie_video_frame();
            static const bool legacy = std::getenv("NWII_LEGACY_VIDEO") != nullptr;
            if (!legacy)
              paced = nwii::runtime::hle::get_paced_movie_textures(
                  *g_ctx_ptr, luma, cb, cr, timing, movie_textures);
          }
          if (video) last_bound_textures.fill(0);
          // Only load the texture maps referenced by the active TEV stages.
          // Other texture units may still describe large images from earlier
          // draws, including while the movie is playing.
          unsigned used_maps = 0;
          const int tev_count = g_state.numTevStages ? g_state.numTevStages : 1;
          for (int t = 0; t < tev_count && t < 16; ++t) {
            const unsigned map = g_state.tevStages[t].texMap;
            if (map < 8) used_maps |= 1u << map;
          }
          for (int i = 0; i < 8; ++i) {
            if (!(used_maps & (1u << i))) continue;
            const auto &stage = g_state.texStages[i];
            if (stage.base_addr != 0 && stage.width > 0 && stage.height > 0) {
              // Uploads bind the new texture on the active unit. Select the
              // destination first so uploads cannot overwrite another stage.
              glActiveTexture(GL_TEXTURE0 + i);
              bind_sampler(i, video);
              // The game's Bink blit supplies linear Y, Cb and Cr planes.
              // Other GX I8 textures retain the standard tiled layout.
              bool linear_i8 = video && (i == 0 || i == 3 || i == 4 || (i == 5 && movie == MovieDraw::Alpha));
              GLuint tex;
              if (paced && linear_i8 && i != 5)
                tex = movie_textures[i == 0 ? 0 : i - 2];
              else
                tex = nwii::runtime::hle::TextureCache::get().get_texture(
                    *g_ctx_ptr, stage, linear_i8);
              // Copies of the screen and redrawn button pictures are stored larger.
              s_texture_shrink[i] = 1.f;
              if (!linear_i8) {
                const auto scaled = s_copy_scale.find(tex);
                if (scaled != s_copy_scale.end()) s_texture_shrink[i] = 1.f / (float)scaled->second;
                else s_texture_shrink[i] = 1.f / (float)button_art::scale(tex);
              }
              // Normal textures stay bound across many adjacent GX draws.
              // Movie-plane uploads can rebind several units internally, so
              // retain the explicit bind for those draws.
              if (video || last_bound_textures[i] != tex)
                glBindTexture(GL_TEXTURE_2D, tex);
              last_bound_textures[i] = tex;
            }
          }
        }
        DrawPrimitive(cmd);
      }
    }
    if (s_batch_open) {
      FlushBatch();
      s_batch_open = false;
    }
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_COLOR_LOGIC_OP);
    // Presentation uses its own texture parameters.
    for (int i = 0; i < 8; ++i)
      if (last_sampler_modes[i] != UINT32_MAX && last_sampler_modes[i] != UINT32_MAX - 1)
        glBindSampler(i, 0);
    s_audit_active = false;
    if (s_menu_trace) {
      fprintf(stderr, "[Menu trace end] frame=%u draws=%u copies=%u image=%u\n",
              s_menu_frame, s_menu_draw, s_menu_copies, unsigned(s_menu_image_saved));
      if (++s_menu_frame >= 3) s_menu_trace_done = true;
      s_menu_trace = false;
    }
  }

  void Present() override {}

private:
  void *m_window = nullptr;
};

std::unique_ptr<IRenderer> CreateRendererGL() {
  return std::make_unique<RendererGL>();
}

} // namespace nwii::runtime::gx

uint64_t nwii_stat_hash0() { return nwii::runtime::gx::g_stat_hash0; }
uint64_t nwii_stat_shaders() { return nwii::runtime::gx::g_stat_shaders; }

namespace nwii::runtime::gx {}
