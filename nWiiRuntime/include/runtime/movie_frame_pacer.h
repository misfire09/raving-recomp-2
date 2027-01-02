#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <utility>
#include <vector>

namespace nwii::runtime {

// Bink's Y, Cb and Cr planes for the 640x448 movies used by this game.
class MovieFramePacer {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    static constexpr std::array<size_t, 3> plane_sizes = {
        640 * 448, 320 * 224, 320 * 224};
    static constexpr size_t frame_size = 640 * 448 + 2 * 320 * 224;
    static constexpr size_t max_pending = 5;

    void reset(uint64_t epoch, uint32_t numerator, uint32_t denominator) {
        pending_.clear();
        current_.clear();
        epoch_ = epoch;
        numerator_ = numerator;
        denominator_ = denominator;
        if (!numerator || !denominator || numerator > 1000000 || denominator > 1000000 ||
            double(numerator) / denominator > 120 || double(numerator) / denominator < 1) {
            numerator_ = 25;
            denominator_ = 1;
        }
        period_ = std::chrono::nanoseconds(1000000000ull * denominator_ / numerator_);
        next_due_ = Time{};
        last_seen_ = Time{};
    }

    // The guest can reuse plane addresses. Capture all three together and
    // discard a snapshot if a plane changed while it was being copied.
    bool submit(const std::array<const uint8_t*, 3>& planes) {
        for (auto p : planes) if (!p) return false;
        const auto& latest = pending_.empty() ? current_ : pending_.back();
        if (latest.size() == frame_size && matches(latest, planes)) return false;
        std::vector<uint8_t> frame(frame_size);
        size_t offset = 0;
        for (size_t i = 0; i < planes.size(); ++i) {
            std::memcpy(frame.data() + offset, planes[i], plane_sizes[i]);
            offset += plane_sizes[i];
        }
        if (!matches(frame, planes)) return false;
        if (pending_.size() == max_pending) {
            pending_.pop_front();
            ++dropped_;
        }
        pending_.push_back(std::move(frame));
        ++submitted_;
        return true;
    }

    // Returns true when the displayed frame changed. The initial two-frame
    // lead absorbs normal decode and render timing variation.
    bool advance(Time now) {
        last_seen_ = now;
        if (pending_.empty()) return false;
        if (current_.empty()) {
            current_ = std::move(pending_.front());
            pending_.pop_front();
            next_due_ = now + 2 * period_;
            ++revision_;
            return true;
        }
        if (now < next_due_) return false;
        // Present at most one frame per call after a late render. Rebase the
        // deadline after a stall so subsequent swaps cannot burst through the queue.
        current_ = std::move(pending_.front());
        pending_.pop_front();
        next_due_ += period_;
        if (next_due_ <= now) next_due_ = now + period_;
        ++revision_;
        return true;
    }

    const std::vector<uint8_t>& current() const { return current_; }
    uint64_t revision() const { return revision_; }
    uint64_t epoch() const { return epoch_; }
    uint32_t numerator() const { return numerator_; }
    uint32_t denominator() const { return denominator_; }
    Time last_seen() const { return last_seen_; }
    size_t pending() const { return pending_.size(); }
    uint64_t submitted() const { return submitted_; }
    uint64_t dropped() const { return dropped_; }

private:
    static bool matches(const std::vector<uint8_t>& frame,
                        const std::array<const uint8_t*, 3>& planes) {
        size_t offset = 0;
        for (size_t i = 0; i < planes.size(); ++i) {
            if (std::memcmp(frame.data() + offset, planes[i], plane_sizes[i])) return false;
            offset += plane_sizes[i];
        }
        return true;
    }

    std::deque<std::vector<uint8_t>> pending_;
    std::vector<uint8_t> current_;
    std::chrono::nanoseconds period_{40000000};
    Time next_due_{}, last_seen_{};
    uint64_t epoch_ = 0, revision_ = 0, submitted_ = 0, dropped_ = 0;
    uint32_t numerator_ = 25, denominator_ = 1;
};

} // namespace nwii::runtime
