#pragma once
#include "input/input_source.h"
namespace nwii::runtime::input {
// Friends playing over the network. Add this source last: it fills only the
// players that no controller on this computer has taken.
class NetworkSource : public IInputSource {
public:
    void update(GameCubePadState pads[4], WiimoteState motes[4]) override;
};
}
