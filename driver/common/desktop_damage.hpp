#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace pnt_desktop {

// The original framebuffer prefix ends at sequence. Both versions place the
// pixels at the offset sent with the framebuffer descriptor.
inline constexpr uint32_t kFrameMagic = 0x46544E50;  // PNTF
inline constexpr uint32_t kDamageMagic = 0x31444E50;  // PND1
inline constexpr unsigned kHistoryFrames = 32;

struct FrameHeader {
    uint32_t magic, width, height, stride;
    uint64_t sequence;
};
static_assert(sizeof(FrameHeader) == 24);

struct DamageRect {
    int32_t left, top, right, bottom;
    bool operator==(const DamageRect&) const = default;

    bool fits(int32_t width, int32_t height) const {
        return left >= 0 && top >= 0 && right > left && bottom > top && right <= width && bottom <= height;
    }
};

struct DamageUpdate {
    uint64_t sequence;
    DamageRect bounds;
};

template<unsigned Limit>
struct RectSet {
    std::array<DamageRect, Limit> rects{};
    unsigned count = 0;

    // Merge transitively. The compositor and the XOR caret must never see
    // overlapping rectangles. The caller retains the bounding box on overflow.
    bool add(DamageRect area) {
        for (unsigned j = 0; j < count;) {
            const auto& rect = rects[j];
            if (area.left >= rect.right || area.right <= rect.left ||
                area.top >= rect.bottom || area.bottom <= rect.top) {
                ++j;
                continue;
            }
            area.left = std::min(area.left, rect.left);
            area.top = std::min(area.top, rect.top);
            area.right = std::max(area.right, rect.right);
            area.bottom = std::max(area.bottom, rect.bottom);
            rects[j] = rects[--count];
            j = 0;
        }
        if (count == Limit) return false;
        rects[count++] = area;
        return true;
    }
};

inline constexpr unsigned kFrameRects = 4;
using FrameDamage = RectSet<kFrameRects>;
using DamageRegions = RectSet<kHistoryFrames>;

// Preserve the original header and bounds so a display which only knows
// PND1 still gets all changed pixels. A zero count means use the bounds.
inline constexpr uint32_t kRegionsMagic = 0x31475250;  // PRG1
struct DamageHistory {
    uint32_t magic, reserved;
    // Odd while the producer is writing pixels or publishing a new frame.
    uint64_t epoch;
    DamageUpdate updates[kHistoryFrames];
    FrameDamage parts[kHistoryFrames];
};
static_assert(sizeof(FrameHeader) + sizeof(DamageHistory) <= 4096);

inline void store_parts(FrameDamage& out, const FrameDamage& parts) {
    for (unsigned i = 0; i < parts.count; ++i) {
        const auto& p = parts.rects[i];
        auto& r = out.rects[i];
        __atomic_store_n(&r.left, p.left, __ATOMIC_RELAXED);
        __atomic_store_n(&r.top, p.top, __ATOMIC_RELAXED);
        __atomic_store_n(&r.right, p.right, __ATOMIC_RELAXED);
        __atomic_store_n(&r.bottom, p.bottom, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&out.count, parts.count, __ATOMIC_RELAXED);
}

inline DamageRect load_rect(const DamageRect& area) {
    return {
        __atomic_load_n(&area.left, __ATOMIC_RELAXED),
        __atomic_load_n(&area.top, __ATOMIC_RELAXED),
        __atomic_load_n(&area.right, __ATOMIC_RELAXED),
        __atomic_load_n(&area.bottom, __ATOMIC_RELAXED),
    };
}

// A recycled native buffer needs the changes since its own version. An empty
// result requires a full copy. Keep disconnected areas separate.
inline DamageRegions updates_since(const DamageHistory& history, uint64_t from, uint64_t to,
                                   int32_t width, int32_t height) {
    if (!from || from >= to || to - from > kHistoryFrames) return {};
    DamageRegions regions{};
    for (uint64_t i = 1; i <= to - from; ++i) {
        const uint64_t seq = from + i;
        const auto& update = history.updates[seq % kHistoryFrames];
        if (__atomic_load_n(&update.sequence, __ATOMIC_RELAXED) != seq) return {};
        const auto bounds = load_rect(update.bounds);
        if (!bounds.fits(width, height)) return {};
        const auto& parts = history.parts[seq % kHistoryFrames];
        unsigned n = history.reserved == kRegionsMagic ? __atomic_load_n(&parts.count, __ATOMIC_RELAXED) : 0;
        if (n < 2 || n > kFrameRects) {
            if (!regions.add(bounds)) return {};
            continue;
        }
        for (unsigned j = 0; j < n; ++j) {
            const auto area = load_rect(parts.rects[j]);
            if (!area.fits(bounds.right, bounds.bottom) || area.left < bounds.left || area.top < bounds.top ||
                !regions.add(area)) return {};
        }
    }
    return regions;
}

}  // namespace pnt_desktop
