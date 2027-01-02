#include "network_source.h"
#include "online/session.h"
#include "runtime/motion_actions.h"
#include "runtime/widescreen.h"
namespace nwii::runtime::input {
void NetworkSource::update(GameCubePadState[4], WiimoteState motes[4]) {
    auto& net = online::session();
    unsigned local = 0;
    for (int i = 1; i < 4; ++i) if (motes[i].err == 0) local |= 1u << i;
    net.set_local_players(local);
    // The trip's scripts wait for a Remote that goes away, for everybody. So a
    // friend who drops out leaves theirs behind, idle, until the main menu.
    static bool seat[4] = {};
    for (int i = 1; i < 4; ++i) {
        if (local >> i & 1) { seat[i] = false; continue; }
        WiimoteState state{};
        state.ir_x = state.ir_y = 0.5f;
        if (net.wants_picture() && net.controls(i + 1, state)) seat[i] = true;
        else if (!seat[i]) continue;
        else if (g_main_menu.load()) { seat[i] = false; continue; }
        state.err = 0;
        state.online = true;
        // Friends see the wide picture between bars (stream_view.cpp).
        state.ir_y = widescreen::to_game(state.ir_y);
        motes[i] = state;
    }
}
}
