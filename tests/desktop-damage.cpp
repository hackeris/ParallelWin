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
}
