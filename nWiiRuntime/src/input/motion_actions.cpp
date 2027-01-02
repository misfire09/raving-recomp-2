#include "runtime/config.h"
#include "runtime/motion_actions.h"
#include "runtime/lockstep.h"
#include "runtime/presence.h"
#include "runtime/control_text.h"
#include "runtime/cpu_context.h"
#include "input/active_device.h"
#include "input/input_manager.h"
#include "input/wii_motion.h"
#include "runtime/button_art.h"
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace nwii::runtime {
extern CPUContext* g_ctx_ptr;
namespace {
using Clock = GameClock;

// INO_Joystick_GetLastMove's answers.
enum Move : uint32_t { kNone, kLeft, kRight, kUp, kDown };

constexpr uint32_t kMoveVectors = 0x80338258u + 144; // [player][remote, Nunchuk][xyz]
uint32_t current_player(CPUContext& ctx) { return ctx.mmu.read32(ctx.gpr[13] - 27088); }

// One button, one swing. Holding it keeps swinging, as shaking would.
struct Swing {
    bool held = false;
    Clock::time_point started{}, answered{};
    uint32_t move = kNone, strokes = 0;
};
Swing swings[4][2];

uint32_t direction(const input::WiimoteState& s, uint32_t stroke) {
    namespace wb = input::wii_button;
    const float x = s.stick_x + ((s.buttons & wb::Right) ? 1.f : 0.f) - ((s.buttons & wb::Left) ? 1.f : 0.f);
    const float y = s.stick_y + ((s.buttons & wb::Up) ? 1.f : 0.f) - ((s.buttons & wb::Down) ? 1.f : 0.f);
    static const char* const forced = std::getenv("NWII_SWING_DIR");
    if (forced) return (uint32_t)std::atoi(forced);
    (void)x; (void)y; (void)stroke;
    return kDown;
}

// The swing the player asked for, if one is due now.
uint32_t due(uint32_t player, uint32_t device) {
    Swing& s = swings[player][device];
    const auto state = input::InputManager::get().get_wiimote_state((int)player);
    const bool held = device ? state.shake_nunchuk : state.shake_remote;
    const auto now = Clock::now();
    // Scripts ask several times in one frame. They all get the same answer.
    if (s.move && now - s.answered < std::chrono::milliseconds(8)) return s.move;
    s.move = kNone;
    if (held && (!s.held || now - s.started >= std::chrono::milliseconds(180))) {
        if (!s.held) s.strokes = 0;
        s.started = s.answered = now;
        s.move = direction(state, s.strokes++);
    }
    s.held = held;
    return s.move;
}

// Many scripts look at the acceleration once per frame and miss a stroke that
// falls between two looks. Play the stroke one step per look instead.
struct Stroke { bool held = false; int left = 0; uint32_t step = 0; Clock::time_point at{}, since{}; input::Vec3 value{}; bool active = false; };
Stroke strokes[4][2];

std::vector<input::Vec3> stroke_shape() {
    // For tuning only: a file with one "x y z" step per line.
    static const char* const path = std::getenv("NWII_STROKE_FILE");
    std::vector<input::Vec3> shape;
    if (path)
        if (FILE* f = std::fopen(path, "r")) {
            input::Vec3 v;
            while (std::fscanf(f, "%f %f %f", &v.x, &v.y, &v.z) == 3) shape.push_back(v);
            std::fclose(f);
        }
    if (shape.empty()) shape = {{0.6f, -3.2f, 3.2f}, {-0.6f, 2.4f, -2.4f}};
    return shape;
}

// The acceleration to report now, or false to leave the game's reading alone.
bool stroke(uint32_t player, uint32_t device, input::Vec3& out) {
    Stroke& s = strokes[player][device];
    const auto now = Clock::now();
    if (now - s.at < std::chrono::milliseconds(8)) { out = s.value; return s.active; }
    const auto state = input::InputManager::get().get_wiimote_state((int)player);
    const bool held = device ? state.shake_nunchuk : state.shake_remote;
    static std::vector<input::Vec3> shape = stroke_shape();
    if (held && !s.held) { if (std::getenv("NWII_STROKE_FILE")) shape = stroke_shape(); s.step = 0; s.left = 4; s.since = now; }
    // Each step lasts at least one look, and 60 ms when the game looks more often.
    else if (s.active && now - s.since >= std::chrono::milliseconds(60)) { ++s.step; s.since = now; if (s.left > 0) --s.left; }
    s.held = held;
    s.active = held || s.left > 0;
    s.at = now;
    if (!s.active) return false;
    out = s.value = shape[s.step % shape.size()];
    return true;
}

// What the rhythm game's special section asks of this player, or -1 outside one.
// Its script reads each hand into an array of vectors, whose address waits on the
// script's stack, and keeps the kind of movement in the same block of variables.
int special_section(CPUContext& ctx, uint32_t player, uint32_t device) {
    if (button_art::g_style.load() != button_art::kRhythm) return -1;
    if (ctx.lr < 0x801C55D8 || ctx.lr >= 0x801C5618) return -1; // AI_EvalFunc_IoJoyGetAcc
    const uint32_t depth = ctx.mmu.read32(ctx.gpr[13] - 24560);
    if (!depth || depth > 1024) return -1;
    const uint32_t target = ctx.mmu.read32(0x8051FF70u + (depth - 1) * 8 + 4);
    const uint32_t kind_at = target - (device ? 0x100 : 0xCC) - player * 8;
    if ((kind_at & 3) || !((kind_at >= 0x80000000u && kind_at < 0x817F0000u) || (kind_at >= 0x90000000u && kind_at < 0x93F00000u))) return -1;
    switch (ctx.mmu.read32(kind_at)) {
        case 2 | 512 | 128 | 8: case 2 | 512 | 128 | 16: return button_art::kTwirl; // the remote, the Nunchuk
        case 8 | 16 | 256: return button_art::kShakeBoth;
        // Swimming: 256 and 512 are directions, 1024 means one hand after the other.
        case 8 | 16 | 512: return button_art::kShakeBoth;
        case 8 | 16 | 256 | 1024: case 8 | 16 | 512 | 1024: return button_art::kShakeTurns;
    }
    return -1;
}

std::atomic<bool> g_swimming{false};
// Swimming: a stroke counts when both hands swing at once, in opposite readings
// when they move together and equal ones when they take turns. So the two share
// one clock. A tap lasts long enough to overlap the other hand's.
bool swim(uint32_t player, uint32_t device, bool turns, input::Vec3& out) {
    struct Hands { Clock::time_point at{}, used[2]{}; bool active = false; float sign = 1; };
    static Hands all[4];
    Hands& h = all[player];
    const auto now = Clock::now();
    if (now - h.at >= std::chrono::milliseconds(8)) {
        h.at = now;
        const auto state = input::InputManager::get().get_wiimote_state((int)player);
        if (state.shake_remote) h.used[0] = now;
        if (state.shake_nunchuk) h.used[1] = now;
        constexpr auto kLasts = std::chrono::milliseconds(400);
        h.active = now - h.used[0] < kLasts && now - h.used[1] < kLasts;
        h.sign = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() / 60 % 2 ? 1.f : -1.f;
    }
    if (!h.active) return false;
    const float v = 3.2f * h.sign * (device && !turns ? -1.f : 1.f);
    out = {v, v, v}; // whichever direction this stroke looks at
    return true;
}

// Both hands answer to the right stick. Asked for once per hand and frame.
input::Vec3 twirl(uint32_t player, uint32_t device) {
    struct Hand { input::Twirl twirl; input::Vec3 value{}; Clock::time_point at{}; };
    static Hand hands[4][2];
    Hand& h = hands[player][device];
    const auto now = Clock::now();
    if (now - h.at < std::chrono::milliseconds(8)) return h.value;
    if (now - h.at > std::chrono::seconds(1)) h.twirl = {}; // a new section
    h.at = now;
    const auto state = input::InputManager::get().get_wiimote_state((int)player);
    return h.value = h.twirl.look(state.spinning, state.spin_angle);
}

void trace(CPUContext& ctx, int query, uint32_t answer) {
    static const bool on = std::getenv("NWII_MOTION_TRACE") != nullptr;
    if (!on) return;
    static const char* const names[kMotionQueries] = {"LastMove", "MoveVector", "Acc", "AccSample", "AccSamples", "Distance", "PadDistance", "Horizon"};
    static uint32_t counts[kMotionQueries][2] = {}, answers[2][5] = {};
    static auto last = Clock::now();
    const uint32_t device = query == kLastMove || query == kLastMoveVector ? ctx.gpr[3] & 1 : query == kGetAcc || query == kAccSample ? ctx.gpr[4] & 1 : 0;
    ++counts[query][device];
    if (query == kLastMove) {
        // What the game's own recogniser said last time.
        const uint32_t byte = ctx.mmu.read8(ctx.gpr[13] - 27112 + device + current_player(ctx) * 2);
        ++answers[device][answer ? answer : byte < 5 ? byte : 0];
    }
    if (Clock::now() - last < std::chrono::seconds(2)) return;
    last = Clock::now();
    std::printf("[Motion]");
    for (int q = 0; q < kMotionQueries; ++q)
        for (int d = 0; d < 2; ++d) {
            if (counts[q][d]) std::printf(" %s%s=%u", names[q], d ? ".nunchuk" : "", counts[q][d]);
            counts[q][d] = 0;
        }
    for (int d = 0; d < 2; ++d) { std::printf(" moves%d=%u/%u/%u/%u", d, answers[d][1], answers[d][2], answers[d][3], answers[d][4]); for (auto& a : answers[d]) a = 0; }
    std::printf("\n");
}
} // namespace

namespace {
// How a minigame wants the pad used.
enum Style : unsigned {
    kPlain = 0,
    kShoulders = 1,     // R1 and L1 swing the remote and the Nunchuk
    kSteer = 2,         // the left stick twists the remote left and right
    kSteerBoth = 4,     // ... and also tips it forward and back
    kHandlebar = 8,     // the remote is held sideways like a handlebar
    kUpright = 16,      // the remote points at the ceiling
    kSpin = 32,         // turning the right stick whirls the remote
    kRaise = 64,        // the left stick lifts the remote to the ceiling or drops it
    kRaiseBoth = 128,   // ... and the Nunchuk with it
    kFly = 256,         // the left stick twists and lifts: up climbs
    kDrive = 512,       // A is also the 2 Button, under the right thumb sideways
    kFlute = 1024,      // X and B are the 1 and 2 Buttons
    kTippedShake = 2048, // shaking counts only while the remote is lifted
    kSwim = 4096,       // both hands stroke together or in turn
    kAway = 8192,       // lowered, the remote no longer points at the screen
    kPlates = 16384, kSeat = 32768, // what a turn does: see whirl()
    kBull = 65536,      // the bull's three tricks: see bull()
};
float g_shake_tip[4] = {};
struct Profile { const char* world; unsigned style; };
// Parts of the game's own level names, in lower case.
constexpr Profile kProfiles[] = {
    {"natation", kShoulders | kSwim}, {"danse_", kShoulders | kSpin}, {"dance_", kShoulders | kSpin},
    {"spiderman", kSteer}, {"crachat", kSteer}, // steering by twisting
    {"burger", kSteerBoth}, {"rodeo", kBull | kSpin}, {"fartwars", kFly},
    {"caddy", kSteer | kUpright}, {"cyclisme", kHandlebar | kDrive}, {"bumper", kHandlebar | kDrive}, {"dizzy", kHandlebar},
    {"photomaton", kSpin | kSeat}, {"jonglerie", kSpin | kPlates},
    {"cellphone", kRaise}, {"mg161_rot", kRaise}, {"geysercaca", kRaise | kTippedShake}, {"mg231_duel", kRaise | kAway},
    {"meredenis", kRaise | kRaiseBoth}, {"snakecharmer", kFlute},
};
} // namespace

std::atomic<bool> g_main_menu{true};
static std::atomic<unsigned> g_turning{0}; // kPlates, kSeat or kBull
void shape_controls_for(const char* world, input::WiimoteState motes[4]) {
    std::string name;
    for (const char* c = world; c && *c; ++c) name += (char)std::tolower((unsigned char)*c);
    g_main_menu = name.rfind("menu", 0) == 0 || name.rfind("rrr2_boot", 0) == 0;
    unsigned style = kPlain;
    for (const auto& p : kProfiles) if (name.find(p.world) != std::string::npos) { style = p.style; break; }
    button_art::g_style.store(style & kShoulders ? button_art::kRhythm : style & kFlute ? button_art::kFlute : style & kBull ? button_art::kBull : button_art::kUsual);
    g_swimming = style & kSwim;
    g_turning = style & (kPlates | kSeat | kBull);
    for (int i = 0; i < 4; ++i) motes[i].pointer_lost = false;
    input::g_balancing = name.find("dizzy") != std::string::npos;
    for (float& tip : g_shake_tip) tip = 0;
    if (style == kPlain) return;
    namespace wb = input::wii_button;
    for (int i = 0; i < 4; ++i) {
        input::WiimoteState& m = motes[i];
        if (m.err != 0) continue;
        if (style & kShoulders) {
            m.shake_remote |= m.right_shoulder;
            m.shake_nunchuk |= m.left_shoulder;
            if (m.left_shoulder) m.buttons &= ~wb::C;
            if (m.right_shoulder) m.tilt_x = m.tilt_y = 0;
        }
        if (style & kSpin) {
            const float reach = std::sqrt(m.right_x * m.right_x + m.right_y * m.right_y);
            if (reach > 0.5f) { m.spinning = true; m.spin_angle = std::atan2(m.right_y, m.right_x); }
            else if (std::abs(m.tilt_x) > 0.5f && !m.right_shoulder) {
                // Keyboard: hold X or Z to whirl twice a second, the bull as fast as the game's own riders.
                static const auto epoch = Clock::now();
                const double round = style & kBull ? 0.7 : 0.5;
                const float t = (float)(std::fmod(std::chrono::duration<double>(Clock::now() - epoch).count(), round) / round);
                m.spinning = true; m.spin_angle = (m.tilt_x > 0 ? 1.f : -1.f) * t * 2.f * 3.14159265f;
            }
        }
        // The tilt keys and R1 with the right stick still work.
        const bool tilted = std::abs(m.tilt_x) > 0.05f || std::abs(m.tilt_y) > 0.05f;
        if ((style & (kSteer | kSteerBoth | kFly)) && !tilted) m.tilt_x = m.stick_x;
        if ((style & kSteerBoth) && !tilted) m.tilt_y = m.stick_y;
        if ((style & (kFly | kRaise)) && !tilted) m.tilt_y = -m.stick_y;
        if (style & kRaise) {
            // All the way or not at all: the games ask for upright or down.
            if (std::abs(m.tilt_y) > 0.5f) m.tilt_y = std::copysign(1.4f, m.tilt_y);
            if (style & kRaiseBoth) m.nunchuk_tilt_y = m.tilt_y;
            if (style & kTippedShake) g_shake_tip[i] = m.tilt_y;
            // O.K. Corral only takes a lowered Remote that has lost the screen.
            if (style & kAway) {
                static bool low[4];
                static int left = 400;
                m.pointer_lost = m.tilt_y > 0.5f;
                if (m.pointer_lost != low[i] && left-- > 0) std::printf("[Corral] player %d %s\n", i + 1, m.pointer_lost ? "holds the Remote down, pointer off the screen" : "aims");
                low[i] = m.pointer_lost;
            }
        }
        if ((style & kUpright) && std::abs(m.tilt_y) < 0.05f) m.tilt_y = -1.f;
        // Turning right lifts the end the remote points with, on the left.
        if ((style & kHandlebar) && !tilted) m.tilt_y = -m.stick_x;
        if ((style & kDrive) && (m.buttons & wb::A)) m.buttons |= wb::Two;
        if (style & kFlute) {
            // The pad's own X and right-hand button, which shake and shoot elsewhere.
            if (m.pad_x) { m.buttons |= wb::One; m.shake_remote = false; }
            if (m.pad_b) m.buttons = (m.buttons | wb::Two) & ~wb::B;
        }
    }
}

void shape_controls(input::WiimoteState motes[4]) {
    CPUContext* const ctx = g_ctx_ptr;
    static char name[24] = {};
    if (ctx) {
        const uint32_t world = ctx->mmu.read32(0x8055fe98);
        char now[24] = {};
        if ((world >= 0x80000000u && world < 0x81700000u) || (world >= 0x90000000u && world < 0x93F00000u))
            for (int i = 0; i < 23; ++i) {
                const char c = (char)ctx->mmu.read8(world + 0x204 + i);
                if (c < 32 || c >= 127) break;
                now[i] = c;
            }
        presence::sample(*ctx);
        if (std::strcmp(now, name)) {
            control_text::g_title = false;
            std::memcpy(name, now, sizeof(name));
            std::printf("[World] %s\n", name);
        }
    }
    shape_controls_for(name, motes);
}

static bool in_memory(uint32_t a) { return (a >= 0x80000000u && a < 0x817F0000u) || (a >= 0x90000000u && a < 0x93F00000u); }
// The variables of the script object that is running, or 0.
static uint32_t script_variables(CPUContext& ctx) {
    const uint32_t instance = ctx.mmu.read32(0x80560B0Cu); // AI_gpst_CurrentInstance
    const uint32_t vars = in_memory(instance) ? ctx.mmu.read32(instance + 64) : 0;
    return in_memory(vars) ? vars : 0;
}

// Dizzy Race, twice a second: the player's tilt and what the race's script made of
// it in the last frame. Its variables: player +0, push +14, correction +18,
// lean +24 (1.22 is as far as it goes), smoothed Remote reading +90.
static void log_balance(CPUContext& ctx, uint32_t player) {
    static Clock::time_point last[4];
    static int left = 2000;
    if (player >= 4 || left <= 0 || Clock::now() - last[player] < std::chrono::milliseconds(500)) return;
    const uint32_t vars = script_variables(ctx);
    if (!vars || ctx.mmu.read32(vars) != player) return;
    last[player] = Clock::now();
    --left;
    const auto state = input::InputManager::get().get_wiimote_state((int)player);
    std::printf("[Dizzy] player %u stick %.2f tilt %.2f read %.2f correction %.2f lean %.2f push %.4f\n", player + 1, state.stick_x, state.tilt_y,
                ctx.mmu.read_f32(vars + 0x98), ctx.mmu.read_f32(vars + 0x18), ctx.mmu.read_f32(vars + 0x24), ctx.mmu.read_f32(vars + 0x14));
}

// Plates and photo seat: what to answer while the stick goes round. The script
// reads each player's Remote into an array; the speed it keeps for the plates lies
// 0xB8 before the first one's place, in steps of 4 instead of 12.
static bool whirl(CPUContext& ctx, uint32_t player, unsigned kind, input::Vec3& out) {
    struct Hand { input::Twirl twirl; input::PlateSpin plate; input::Vec3 value{}; Clock::time_point at{}, told{}; bool active = false; };
    static Hand hands[4];
    static int left = 1500;
    if (ctx.lr < 0x801C55D8 || ctx.lr >= 0x801C5618) return false; // AI_EvalFunc_IoJoyGetAcc
    const uint32_t depth = ctx.mmu.read32(ctx.gpr[13] - 24560);
    if (!depth || depth > 1024) return false;
    const uint32_t target = ctx.mmu.read32(0x8051FF70u + (depth - 1) * 8 + 4);
    if ((target & 3) || !in_memory(target)) return false;
    if (kind == kPlates && ctx.mmu.read32(target - 0xCC - player * 8) != (2 | 512 | 128 | 8)) return false;
    Hand& h = hands[player];
    const auto now = Clock::now();
    const float dt = std::min(std::chrono::duration<float>(now - h.at).count(), 0.1f);
    if (dt >= 0.008f) {
        h.at = now;
        const auto state = input::InputManager::get().get_wiimote_state((int)player);
        h.active = state.spinning;
        if (kind == kPlates) {
            const float speed = std::clamp(ctx.mmu.read_f32(target - 0xB8 - player * 8), 0.f, 1.f);
            const bool key = std::hypot(state.right_x, state.right_y) <= 0.5f;
            h.value = h.plate.look(state.spinning, state.spin_angle, key, speed, dt);
            if (left > 0 && state.spinning && now - h.told > std::chrono::milliseconds(500)) {
                h.told = now; --left;
                std::printf("[Plates] player %u turns %.1f a second, speed %.2f (wants 0.20 to 0.70)\n", player + 1, h.plate.turns(), speed);
            }
        } else {
            // The seat's script looks at the other two directions.
            const input::Vec3 v = h.twirl.look(state.spinning, state.spin_angle);
            h.value = {0.f, v.x, v.y};
            if (left > 0 && (state.spinning || (state.buttons & input::wii_button::A)) && now - h.told > std::chrono::milliseconds(500)) {
                h.told = now; --left;
                std::printf("[Seat] player %u %s\n", player + 1, state.buttons & input::wii_button::A ? "lowering" : "raising");
            }
        }
    }
    out = h.value;
    return h.active;
}

// Rodeo. The bull's script asks for one of three tricks (its variable "mode"): rock
// to and fro, jump, or swing round and round. It takes the tilt times 120 and 200,
// so a hand's tilt is always full; give it the stick as it is. A jump is a jerk.
static bool bull(CPUContext& ctx, uint32_t player, input::Vec3& out) {
    const uint32_t vars = script_variables(ctx);
    if (!vars || ctx.mmu.read32(vars + 0x0C) != player) return false; // "padnum"
    const int mode = (int)ctx.mmu.read32(vars + 0xDC), flying = (int)ctx.mmu.read32(vars + 0x84);
    if (mode < -1 || mode > 3 || flying < 0 || flying > 1) return false;
    struct Rider { bool held = false; int mode = -2; Clock::time_point pressed{}, told{}; };
    static Rider riders[4];
    static int left = 1500;
    Rider& r = riders[player];
    const auto now = Clock::now();
    const auto state = input::InputManager::get().get_wiimote_state((int)player);
    if (state.shake_remote && !r.held) r.pressed = now;
    r.held = state.shake_remote;
    if (mode != 1) r.pressed = {}; // pressed for another trick
    float x = state.stick_x, y = state.stick_y;
    if (state.spinning) { x = std::cos(state.spin_angle); y = std::sin(state.spin_angle); }
    // Pressed a little early still counts when the rabbid lands.
    const bool jump = mode == 1 && !flying && r.pressed != Clock::time_point{} && now - r.pressed < std::chrono::milliseconds(200);
    if (jump && std::hypot(x, y) < .95f) { x = 0; y = 1; } // it ignores a jerk without a tilt
    out = {-x / 120.f, jump ? .5f : -1.f, y / 200.f};
    if (mode >= 0) button_art::g_prompt[0].store(mode == 0 ? button_art::kRock : mode == 1 ? button_art::kJump : button_art::kTwirl);
    if (left > 0 && (mode != r.mode || now - r.told > std::chrono::seconds(1))) {
        r.mode = mode; r.told = now; --left;
        std::printf("[Rodeo] player %u trick %d (0 rock, 1 jump, 2 round) sent %.2f %.2f%s flying %d\n", player + 1, mode, x, y, jump ? " jump" : "", flying);
    }
    return true;
}

// The rhythm game compares a note's place on its way (1 is the button, less is before
// it) with four limits. The player can move all four, later or earlier; the room between
// them stays the game's. At 0 they are the game's own: in the songs of 2027-01-01 the
// presses came about 130 ms BEFORE the button, so limits 50 ms later made fewer of them
// perfect: 66 to 77 of 100 instead of 92 to 97 with the script's wide limits, 1 instead of
// 13 to 20 with its narrow ones. Called at every "less than" of the scripts.
void song_timing(CPUContext& ctx) {
    if (button_art::g_style.load(std::memory_order_relaxed) != button_art::kRhythm) return;
    // With own copies every PC must decide alike, so the player's setting stays out of it.
    // shortcut: four steps are a guess of the shared delay; replace it once two PCs were tried.
    static const bool copies = std::getenv("NWII_COPIES") != nullptr;
    const float delay = copies ? 4 / 60.f : runtime::Config::get().song_timing / 1000; // seconds
    const uint32_t depth = ctx.mmu.read32(ctx.gpr[13] - 24560), entry = 0x8051FF70u + (depth - 1) * 8;
    if (depth < 2 || depth > 1024) return;
    const uint32_t limit_at = ctx.mmu.read32(entry + 4), place_at = ctx.mmu.read32(entry - 4);
    if (!in_memory(limit_at) || !in_memory(place_at)) return;
    const float limit = ctx.mmu.read_f32(limit_at), place = ctx.mmu.read_f32(place_at);
    if (!(limit > .85f && limit < 1.15f && place > 0 && place < 3)) return;
    // GetAreaFromNotePos: nodes of 8 bytes, the limits of the easy level at 60, 68,
    // 76 and 84; the comparisons with them one further, the normal level's before.
    const uint32_t node = ctx.gpr[3];
    int found = 0;
    for (int at : {25, 33, 41, 49, 61, 69, 77, 85}) {
        const uint32_t first = node + (60 - at) * 8;
        if (ctx.mmu.read_f32(first) == .87f && ctx.mmu.read_f32(first + 64) == .92f && ctx.mmu.read_f32(first + 128) == 1.07f && ctx.mmu.read_f32(first + 192) == 1.12f) { found = at; break; }
    }
    const uint32_t vars = found ? script_variables(ctx) : 0;
    if (!vars) return;
    const float beat = ctx.mmu.read_f32(vars + 0x328); // "f_tempo", seconds
    const uint32_t beats = ctx.mmu.read32(vars + 0x32C), player = ctx.mmu.read32(vars + 0x74);
    if (!(beat > .2f && beat < 2.f) || !beats || beats > 16) return;
    const float way = beat * beats;
    // The value may be the script's own variable: hand over a copy in the free slot above.
    const uint32_t spare = 0x8053E370u + ctx.mmu.read32(ctx.gpr[13] - 24564); // AI_gul_SizeGlobalStack
    ctx.mmu.write_f32(spare, limit + delay / way);
    ctx.mmu.write32(entry + 4, spare);

    // For tuning: how far from the button the nearest note was at each press.
    if (player >= 4 || (found != 25 && found != 61)) return;
    struct Press { bool held = false, open = false; float nearest = 0; Clock::time_point at{}; };
    static Press presses[4];
    static int left = 3000;
    Press& p = presses[player];
    const auto now = Clock::now();
    const auto state = input::InputManager::get().get_wiimote_state((int)player);
    const bool held = state.shake_remote || state.shake_nunchuk;
    if (held && !p.held) { p.open = true; p.nearest = 9; p.at = now; }
    p.held = held;
    if (!p.open) return;
    if (now - p.at < std::chrono::milliseconds(8)) { if (std::abs(place - 1) < std::abs(p.nearest - 1)) p.nearest = place; return; }
    p.open = false;
    if (left > 0 && p.nearest < 2 && --left)
        std::printf("[Song] player %u pressed %+.0f ms from the button, limits moved by %.0f ms, a note's way %.2f s, %s limits\n", player + 1, (p.nearest - 1) * way * 1000, delay * 1000, way, found == 25 ? "narrow" : "wide");
}

// The bull's Remote belongs to no player, so its plate stays switched off. Show the
// first player's: the prompt is drawn on it.
void bull_plate(CPUContext& ctx) {
    if (button_art::g_style.load() == button_art::kBull && ctx.gpr[5] == 0xFFFFFFFFu) ctx.gpr[5] = 0;
}

bool motion_query(CPUContext& ctx, int query) {
    uint32_t move = kNone;
    if (query == kLastMove && ctx.gpr[3] < 2 && ctx.mmu.read32(ctx.gpr[13] - 27076) != 0) {
        const uint32_t player = current_player(ctx), device = ctx.gpr[3];
        if (player < 4 && (move = due(player, device)) != kNone) {
            // Leave what the recogniser would have left for the vector query.
            ctx.mmu.write8(ctx.gpr[13] - 27112 + player * 2 + device, (uint8_t)move);
            const uint32_t v = kMoveVectors + player * 24 + device * 12;
            constexpr float strength = 4.f;
            ctx.mmu.write_f32(v, move == kRight ? strength : move == kLeft ? -strength : 0.f);
            ctx.mmu.write_f32(v + 4, move == kDown ? strength : move == kUp ? -strength : 0.f);
            ctx.mmu.write_f32(v + 8, 0.f);
        }
    }
    trace(ctx, query, move);
    if (query == kGetAcc && ctx.mmu.read32(ctx.gpr[13] - 27076) != 0) {
        const uint32_t player = current_player(ctx), device = ctx.gpr[4] ? 1 : 0, at = ctx.gpr[3];
        if (input::g_balancing && !device) log_balance(ctx, player);
        input::Vec3 v;
        const int section = player < 4 ? special_section(ctx, player, device) : -1;
        if (static const bool tell = lockstep::on() && std::getenv("NWII_LOCKSTEP_PROFILE"); tell) { // hidden runs have no picture
            static int last = -2, left = 200;
            const int now = button_art::g_style.load() * 100 + section;
            if (now != last && left-- > 0) { std::printf("[Song] frame %llu style %d section %d\n", (unsigned long long)lockstep::frame(), button_art::g_style.load(), section); std::fflush(stdout); }
            last = now;
        }
        if (section >= 0) button_art::g_prompt[player].store(section);
        const bool twirling = section == button_art::kTwirl;
        if (twirling) v = twirl(player, device);
        const unsigned turning = g_turning.load();
        const bool turned = turning && player < 4 && !device && at && (turning == kBull ? bull(ctx, player, v) : whirl(ctx, player, turning, v));
        if (player < 4 && at && (turned || twirling || (section >= 0 && g_swimming ? swim(player, device, section == button_art::kShakeTurns, v) : stroke(player, device, v)))) {
            if (!device) v = input::shake_while_tipped(v, g_shake_tip[player]);
            ctx.mmu.write_f32(at, v.x); ctx.mmu.write_f32(at + 4, v.y); ctx.mmu.write_f32(at + 8, v.z);
            ctx.pc = ctx.lr;
            return true;
        }
    }
    if (!move) return false;
    ctx.gpr[3] = move;
    ctx.pc = ctx.lr;
    return true;
}

bool hide_model(CPUContext& ctx) {
    const int style = button_art::g_style.load();
    if (style != button_art::kRhythm && !(style == button_art::kBull && button_art::plate_shown())) return false;
    const uint32_t geometry = ctx.mmu.read32(ctx.gpr[3]);
    if (geometry < 0x80000000u) return false;
    // No other model in the six songs or the rodeo has these numbers of points and texture points.
    const uint32_t points = ctx.mmu.read32(geometry + 8), uvs = ctx.mmu.read32(geometry + 24);
    if (!(points == 165 && uvs == 103) && !(points == 386 && uvs == 315)) return false;
    ctx.gpr[3] = 0; // nothing to draw
    ctx.pc = ctx.lr;
    return true;
}
} // namespace nwii::runtime
