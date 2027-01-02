#include "runtime/name_typing.h"
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>

namespace nwii::runtime::name_typing {
namespace {
// The game's keyboard is 37 texts in a row: 0-9, A-Z and delete.
constexpr int kDelete = 36, kNext = 37;
constexpr int kPressFrames = 2, kKeyFrames = 5; // held, then held plus released

std::atomic<int64_t> seen_ms{-100000};
std::mutex queue_mutex;
std::deque<int> queue;
// Used by the game's thread only.
int base = -1, target = -1, frames = 0;

int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
}

void keyboard_seen(int first_slot) {
    base = first_slot;
    const bool opened = !active();
    seen_ms.store(now_ms());
    std::lock_guard<std::mutex> lock(queue_mutex);
    if (opened) { queue.clear(); target = -1; }
    if (target >= 0 && ++frames >= kKeyFrames) target = -1;
    if (target < 0 && !queue.empty()) { target = queue.front(); queue.pop_front(); frames = 0; }
}

int answer(int slot) {
    if (target < 0 || !active() || slot < base || slot > base + kDelete) return -1;
    return slot == base + target;
}

void apply(uint32_t& buttons, float& ir_x, float& ir_y) {
    if (target < 0 || !active()) return;
    // Where the game's script puts its keys. The pointer must be there too, because
    // a press also acts on whatever button lies under it.
    if (target == kNext) { ir_x = 0.85f; ir_y = 0.85f; }
    else if (target == kDelete) { ir_x = 0.162f + 8.5f * 0.075f; ir_y = 0.428f + 3 * 0.089f; }
    else { ir_x = 0.162f + (target % 10) * 0.075f; ir_y = 0.428f + (target / 10) * 0.089f; }
    if (frames < kPressFrames) buttons |= 0x0800;
    else buttons &= ~0x0800u;
}

void type(const char* text) {
    if (!active()) return;
    std::lock_guard<std::mutex> lock(queue_mutex);
    for (; *text && queue.size() < 32; ++text) {
        const char c = *text;
        if (c >= '0' && c <= '9') queue.push_back(c - '0');
        else if ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') queue.push_back((c | 0x20) - 'a' + 10);
        else if (c == '\b') queue.push_back(kDelete);
        else if (c == '\n') queue.push_back(kNext);
    }
}

bool active() { return now_ms() - seen_ms.load() < 400; }

bool keys_blocked(bool any_key_down) {
    static bool blocked = false;
    if (active()) blocked = true;
    else if (!any_key_down) blocked = false;
    return blocked;
}
}
