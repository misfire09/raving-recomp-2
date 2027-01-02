#pragma once
#include "runtime/gx_state.h"
#include <string>

namespace nwii::runtime::gx {

struct GeneratedShader {
    std::string vertex_source;
    std::string fragment_source;
};

GeneratedShader GenerateTEVShader(const GXState& state, uint8_t prim_type);

// One shader for every effect there is: it reads the settings as it draws, where the
// others have them built in. Slower for the graphics card, but ready at once, so it stands
// in while the exact one is being built. It must give the same picture.
GeneratedShader GenerateGeneralShader();
struct GeneralSettings {
    int stages = 1, stage[16][4] = {}, swap[4][4] = {}, alpha_test[4] = {7, 7, 0, 0};
    float alpha_ref[2] = {};
};
GeneralSettings SettingsFor(const GXState& state);

} 
