#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>

namespace nwii::runtime::gx {

inline float ReadPositionF32(const uint8_t* p, bool little) {
    const uint32_t bits = little
        ? (uint32_t(p[3]) << 24) | (uint32_t(p[2]) << 16) | (uint32_t(p[1]) << 8) | p[0]
        : (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

// Use only after observing several distinct indexed XYZ positions. GX normally
// reads big-endian values, so ambiguous or mixed evidence keeps that behavior.
struct IndexedPositionOrderEvidence {
    unsigned count = 0, big_outliers = 0, little_meaningful = 0;
    bool little_plausible = true;

    void Observe(const uint8_t* p) {
        bool big_bad = false, meaningful = false;
        for (int k = 0; k < 3; ++k) {
            float big = ReadPositionF32(p + k * 4, false);
            float little = ReadPositionF32(p + k * 4, true);
            big_bad |= !std::isfinite(big) || std::fabs(big) > 1000000.f;
            if (!std::isfinite(little) || std::fabs(little) > 10000.f) little_plausible = false;
            else meaningful |= std::fabs(little) >= 0.001f;
        }
        ++count;
        big_outliers += big_bad;
        little_meaningful += meaningful;
    }

    bool LikelyLittleEndian() const {
        return little_plausible && count >= 4 && little_meaningful >= 4 &&
               big_outliers >= 4 && big_outliers * 10 >= count * 9;
    }
};

// A certified array can still contain an ambiguous or ordinary GX record.
inline bool PreferLittlePosition(const uint8_t* p) {
    IndexedPositionOrderEvidence sample;
    sample.Observe(p);
    return sample.little_plausible && sample.little_meaningful && sample.big_outliers;
}

// Some meshes submit only three vertices at a time. Retain evidence across
// draws of the same array, checking the original bytes before reuse because
// guest memory can be recycled. Ambiguous and mixed arrays keep GX byte order.
class IndexedPositionOrderCache {
    struct Anchor {
        uint32_t index = 0;
        uint8_t bytes[12] = {};
    };
    struct Entry {
        uint32_t base = 0;
        unsigned count = 0;
        Anchor anchors[4] = {};
    };
    Entry entries_[64] = {};

public:
    template <typename Lookup>
    bool Classify(uint32_t base, const uint32_t* indices, unsigned count, Lookup lookup) {
        Entry& entry = entries_[((base >> 4) ^ (base >> 12)) & 63];
        if (entry.base != base) entry = Entry{};
        for (unsigned i = 0; i < entry.count; ++i) {
            const uint8_t* p = lookup(entry.anchors[i].index);
            if (!p || std::memcmp(p, entry.anchors[i].bytes, 12) != 0) {
                entry = Entry{};
                break;
            }
        }
        entry.base = base;
        // Only strong little-endian records contribute evidence. Other records
        // remain eligible for normal GX decoding on a vertex-by-vertex basis.
        for (unsigned i = 0; i < count && entry.count < 4; ++i) {
            const uint8_t* p = lookup(indices[i]);
            if (!p) return false;
            if (!PreferLittlePosition(p)) {
                if (i == 2 && entry.count == 0) return false;
                continue;
            }
            bool seen = false;
            for (unsigned j = 0; j < entry.count; ++j)
                seen |= entry.anchors[j].index == indices[i];
            if (seen) continue;
            Anchor& anchor = entry.anchors[entry.count++];
            anchor.index = indices[i];
            std::memcpy(anchor.bytes, p, 12);
        }
        IndexedPositionOrderEvidence evidence;
        for (unsigned i = 0; i < entry.count; ++i) evidence.Observe(entry.anchors[i].bytes);
        return evidence.LikelyLittleEndian();
    }
};

} // namespace nwii::runtime::gx
