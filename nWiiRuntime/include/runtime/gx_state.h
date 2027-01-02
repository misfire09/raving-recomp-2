#pragma once
#include <array>
#include <cstdint>

namespace nwii::runtime::gx {

enum class VtxAttrMask { None = 0, Direct = 1, Index8 = 2, Index16 = 3 };

enum class VtxAttrType { U8 = 0, S8 = 1, U16 = 2, S16 = 3, F32 = 4 };

struct VATSlot {

  bool posMatIdx;
  bool texMatIdx[8];
  VtxAttrMask posMask;
  VtxAttrType posType;
  uint8_t posShift;
  bool posElements; 
  VtxAttrMask nrmMask;
  VtxAttrType nrmType;
  bool nrmElements; 
  // VCD (CP 0x50) bit 31. With NBT normals supplied by index, the stream
  // carries three indices — normal, binormal, tangent — instead of one.
  // Ignoring it under-counts every such vertex by two or four bytes, and the
  // parser then reads the next vertex from the wrong offset.
  bool nrmIndex3 = false;
  VtxAttrMask clrMask[2];
  VtxAttrType clrType[2];
  bool clrElements[2]; 
  VtxAttrMask texMask[8];
  VtxAttrType texType[8];
  uint8_t texShift[8];
  bool texElements[8]; 
};

struct TEVStage {
  uint8_t colorInA, colorInB, colorInC, colorInD;
  uint8_t colorOp, colorBias, colorScale, colorClamp, colorRegId;
  uint8_t alphaInA, alphaInB, alphaInC, alphaInD;
  uint8_t alphaOp, alphaBias, alphaScale, alphaClamp, alphaRegId;
  uint8_t texMap, texCoord, colorChan;
};

struct TexStage {
  uint32_t base_addr;
  uint32_t width;
  uint32_t height;
  uint8_t format;

  
  uint32_t tlut_offset;
  uint8_t tlut_format;
};



struct AlphaTest {
  uint8_t ref0 = 0, ref1 = 0;

  
  uint8_t comp0 = 7, comp1 = 7;
  uint8_t logic = 0; 
};

struct ZMode {
  uint8_t enable;
  uint8_t func;
  uint8_t update;
};

struct GXState {
  
  uint32_t cp[256];
  uint32_t xf[256];
  uint32_t bp[256];
  // Track writes to the per-coordinate S/T scale registers.
  uint16_t texCoordScaleWritten = 0;
  // BP E0-E7 address both ordinary and konst colors. Each component pair
  // retains its value independently when the other bank is written.
  int16_t tevColors[4][4] = {};
  int16_t tevKonstColors[4][4] = {};

  
  VATSlot vat[8];
  uint32_t arrayBase[16];
  uint32_t arrayStride[16];

  uint8_t defPosMtxIdx;
  // Default texture-matrix index per texcoord (CP matrix index A/B, tex fields).
  // Overridden per-vertex when the VAT has texMatIdx set.
  uint8_t defTexMtxIdx[8] = {0};

  uint8_t numTevStages;
  // BP 0x00 (GEN_MODE) bits 14-15: 0 none, 1 front, 2 back, 3 all.
  uint8_t cullMode = 0;
  // Per-draw tally of which cull modes were actually in force.
  uint32_t cullHist[4] = {0, 0, 0, 0};
  uint8_t numTexGens;
  uint8_t numChans;
  TEVStage tevStages[16];
  std::array<TexStage, 16> texStages;
  ZMode zMode;
  AlphaTest alphaTest;
  uint32_t blendMode;

  uint32_t clearAR;
  uint32_t clearGB;

  
  
  uint16_t efbSrcX, efbSrcY, efbW, efbH;
  uint32_t efbCopyDest;   
  uint32_t efbCopyStride; 
  uint32_t xfbAddr;
  uint16_t xfbW, xfbH, xfbStride;
  bool pe_clear_pending;
  bool frame_ready; 

  float projection[7];

  
  uint32_t projType;
  bool projSet; 
  float posMatrices[256];
  // XF 0x0400 normal matrices, 0x0600 lights (8 x 16 words, Light layout:
  // 3 unused, colour as packed RGBA, cosatt[3], distatt[3], pos[3], dir[3]).
  float normalMatrices[96];
  // XF post-transform matrix rows and the words actually written by the guest.
  float postMatrices[256] = {};
  uint8_t postMatrixRows[64] = {};
  float lights[8][16];

  
  
  uint8_t tlutMem[0x80000];
  
  uint32_t tlutSrcAddr;

  uint64_t GetShaderHash(uint8_t prim_type) const {
      uint64_t hash = 14695981039346656037ull;
      auto add = [&](uint8_t value) { hash = (hash ^ value) * 1099511628211ull; };
      add(prim_type);
      add(numTevStages);
      add(alphaTest.ref0); add(alphaTest.ref1);
      add(alphaTest.comp0); add(alphaTest.comp1); add(alphaTest.logic);
      // The generated shader uses the four swap tables and active TEV
      // stages. Blend, depth, vertex formats and texture formats are handled
      // separately and do not change the generated source.
      for (int i = 0; i < 8; ++i) add(bp[0xF6 + i] & 15);
      const int count = numTevStages ? numTevStages : 1;
      for (int i = 0; i < count && i < 16; ++i) {
          const auto& s = tevStages[i];
          add(s.texMap); add(s.texCoord); add(s.colorChan);
          add(s.colorInA); add(s.colorInB); add(s.colorInC); add(s.colorInD);
          add(s.colorOp); add(s.colorBias); add(s.colorScale); add(s.colorClamp); add(s.colorRegId);
          add(s.alphaInA); add(s.alphaInB); add(s.alphaInC); add(s.alphaInD);
          add(s.alphaOp); add(s.alphaBias); add(s.alphaScale); add(s.alphaClamp); add(s.alphaRegId);
          add(bp[0xC1 + 2 * i] & 15);
          const uint32_t ksel = bp[0xF6 + i / 2];
          if (s.colorInA == 14 || s.colorInB == 14 || s.colorInC == 14 || s.colorInD == 14)
              add((ksel >> ((i & 1) ? 14 : 4)) & 31);
          if (s.alphaInA == 6 || s.alphaInB == 6 || s.alphaInC == 6 || s.alphaInD == 6)
              add((ksel >> ((i & 1) ? 19 : 9)) & 31);
      }
      return hash;
  }
};

extern GXState g_state;

} 
