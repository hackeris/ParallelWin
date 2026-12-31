#include "desktop_damage.hpp"

#include <array>
#include <cassert>
#include <cstdint>

using namespace pnt_desktop;

namespace {
constexpr int width = 28, height = 21;
constexpr DamageRect full{0, 0, width, height};
using Pixels = std::array<uint32_t, width * height>;

void paint(Pixels& pixels, DamageRect bounds, uint32_t value)
{
    for (int y = bounds.top; y < bounds.bottom; ++y)
        for (int x = bounds.left; x < bounds.right; ++x) pixels[y * width + x] = value;
}

void update(Pixels& dest, const Pixels& source, DamageRect bounds)
{
    for (int y = bounds.top; y < bounds.bottom; ++y)
        for (int x = bounds.left; x < bounds.right; ++x) dest[y * width + x] = source[y * width + x];
}
}

int main()
{
    struct Buffer {
        uint64_t version = 0;
        Pixels pixels{};
    };

    DamageHistory history{};
    Pixels source{};
    std::array<Buffer, 3> queue{};
    for (uint64_t frame = 1; frame <= 100; ++frame) {
        const int x = static_cast<int>(frame % (width - 2));
        const int y = static_cast<int>((frame * 5) % (height - 2));
        const DamageRect damage{x, y, x + 2, y + 2};
        paint(source, damage, static_cast<uint32_t>(frame));
        history.updates[frame % kHistoryFrames] = {frame, damage};
        // The producer can publish frames faster than the window requests them.
        if (frame % 5 == 0) continue;
        auto& buffer = queue[(frame / 2) % queue.size()];
        const auto areas = updates_since(history, buffer.version, frame, width, height);
        if (!areas.count) update(buffer.pixels, source, full);
        for (unsigned i = 0; i < areas.count; ++i) update(buffer.pixels, source, areas.rects[i]);
        buffer.version = frame;
        assert(buffer.pixels == source);
    }

    assert(!updates_since(history, 0, 100, width, height).count);
    assert(!updates_since(history, 67, 100, width, height).count);
    assert(!updates_since(history, 100, 100, width, height).count);
    assert(updates_since(history, 97, 100, width, height).count);
    history.updates[99 % kHistoryFrames].sequence = 43;
    assert(!updates_since(history, 97, 100, width, height).count);
    history.updates[100 % kHistoryFrames].bounds.right = width + 1;
    assert(!updates_since(history, 99, 100, width, height).count);

    history.updates[0] = {32, {0, 0, 5, 5}};
    history.updates[1] = {33, {25, 19, 28, 21}};
    history.updates[2] = {34, {4, 0, 8, 7}};
    const auto areas = updates_since(history, 31, 34, width, height);
    assert(areas.count == 2);
    assert((areas.rects[0] == DamageRect{25, 19, 28, 21}));
    assert((areas.rects[1] == DamageRect{0, 0, 8, 7}));

    // One publication, two distant windows. A reader with no region data
    // must still see each change through the original bounding rectangle.
    FrameDamage split{};
    assert(split.add({1, 1, 5, 5}));
    assert(split.add({22, 16, 27, 20}));
    history.updates[3] = {35, {1, 1, 27, 20}};
    store_parts(history.parts[3], split);
    const auto legacy = updates_since(history, 34, 35, width, height);
    assert(legacy.count == 1 && legacy.rects[0] == history.updates[3].bounds);
    history.reserved = kRegionsMagic;
    const auto separate = updates_since(history, 34, 35, width, height);
    assert(separate.count == 2 && separate.rects[0] == split.rects[0] && separate.rects[1] == split.rects[1]);
    history.parts[3].count = kFrameRects + 1;
    assert(updates_since(history, 34, 35, width, height).count == 1);
    store_parts(history.parts[3], split);
    history.parts[3].rects[1].bottom = height + 1;
    assert(!updates_since(history, 34, 35, width, height).count);
    store_parts(history.parts[3], {});
    assert(updates_since(history, 34, 35, width, height).count == 1);

    // Merging a new rectangle can bridge both extents. They cannot overlap
    // in the compositor because a caret XOR must occur exactly once.
    assert(split.add({4, 3, 23, 17}));
    assert(split.count == 1 && split.rects[0] == history.updates[3].bounds);
    FrameDamage budget{};
    for (unsigned i = 0; i < kFrameRects; ++i)
        assert(budget.add({int(i * 3), 2, int(i * 3 + 2), 3}));
    assert(!budget.add({25, 2, 27, 3}));

    // Keep the consumer bounded as well, even if a native buffer skips many
    // publications and all those rectangles are still in the history.
    for (unsigned i = 0; i < kHistoryFrames; ++i) {
        const int row = i / 8, x = i % 8 * 3;
        const uint64_t seq = kHistoryFrames + i;
        history.updates[i] = {seq, {x, row, x + 1, row + 11}};
        FrameDamage areas{};
        assert(areas.add({x, row, x + 1, row + 1}));
        assert(areas.add({x, row + 10, x + 1, row + 11}));
        store_parts(history.parts[i], areas);
    }
    assert(updates_since(history, 31, 47, width, height).count == kHistoryFrames);
    assert(!updates_since(history, 31, 48, width, height).count);

    // Three recycled buffers, skipped frames, repeated wraparound and
    // occasional whole-frame changes must always reproduce the source.
    history = {};
    history.reserved = kRegionsMagic;
    queue = {};
    source = {};
    for (uint64_t frame = 1; frame <= 512; ++frame) {
        const int dx = static_cast<int>(frame % 6);
        const int dy = static_cast<int>((frame * 3) % 5);
        FrameDamage parts{};
        const DamageRect bounds{dx, dy, width - dx, height - dy};
        if (frame % 17) {
            assert(parts.add({dx, dy, dx + 3, dy + 3}));
            assert(parts.add({width - dx - 2, height - dy - 2, width - dx, height - dy}));
            paint(source, parts.rects[0], static_cast<uint32_t>(2 * frame));
            paint(source, parts.rects[1], static_cast<uint32_t>(2 * frame + 1));
        } else {
            paint(source, bounds, static_cast<uint32_t>(frame));
        }
        const auto slot = frame % kHistoryFrames;
        store_parts(history.parts[slot], parts);
        history.updates[slot] = {frame, bounds};
        if (frame % 5 == 0) continue;
        auto& buffer = queue[frame % queue.size()];
        const auto changed = updates_since(history, buffer.version, frame, width, height);
        if (!changed.count) update(buffer.pixels, source, full);
        for (unsigned i = 0; i < changed.count; ++i) update(buffer.pixels, source, changed.rects[i]);
        buffer.version = frame;
        assert(buffer.pixels == source);
    }
}
