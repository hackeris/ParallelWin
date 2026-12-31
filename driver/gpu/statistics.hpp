// A pipeline statistics query can remain open across flushes and overlap
// another query. Each segment collects just the draws between two edges.
// A submission's completion thread reduces its own host-visible scratch
// before recycling that memory, without waiting inside the draw loop.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace stats {
using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;
using Results = std::array<u64, 11>;

struct Assembly {
    u64 vertices = 0, primitives = 0;
};
inline Assembly assembled(u32 topology, u32 n) {
    switch (topology) {
        case 1: return {n, n};
        case 2: return {n / 2 * 2, n / 2};
        case 3: return n >= 2 ? Assembly{n, n - 1} : Assembly{};
        case 4: return {n / 3 * 3, n / 3};
        case 5: return n >= 3 ? Assembly{n, n - 2} : Assembly{};
        case 10: return {n / 4 * 4, n / 4};
        case 11: return n >= 4 ? Assembly{n, n - 3} : Assembly{};
        case 12: return {n / 6 * 6, n / 6};
        case 13: return n >= 6 ? Assembly{n & ~1u, n / 2 - 2} : Assembly{};
        default:
            if (topology >= 33 && topology <= 64) {
                const u32 points = topology - 32;
                return {n / points * points, n / points};
            }
            return {};
    }
}

// Clip in homogeneous coordinates, before the viewport transform. The
// number reported is the number of output primitives, including triangles
// created by clipping a polygon. Face culling comes after this stage.
struct Position {
    float x, y, z, w;
};
inline float distance(Position p, unsigned plane) {
    switch (plane) {
        case 0: return p.w + p.x;
        case 1: return p.w - p.x;
        case 2: return p.w + p.y;
        case 3: return p.w - p.y;
        case 4: return p.z;
        default: return p.w - p.z;
    }
}
inline Position intersect(Position a, Position b, float da, float db) {
    const float t = da / (da - db);
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t};
}
inline unsigned clipped(const Position* p, unsigned arity, bool depth) {
    const unsigned planes = depth ? 6 : 4;
    unsigned mask = 0;
    for (unsigned i = 0; i < planes; ++i) {
        unsigned outside = 0;
        for (unsigned v = 0; v < arity; ++v) outside += !(distance(p[v], i) >= 0);
        if (outside == arity) return 0;
        if (outside) mask |= 1u << i;
    }
    if (!mask || arity == 1) return 1;
    if (arity == 2) {
        auto a = p[0], b = p[1];
        for (; mask; mask &= mask - 1) {
            const unsigned plane = __builtin_ctz(mask);
            const float da = distance(a, plane), db = distance(b, plane);
            if (da < 0 && db < 0) return 0;
            if (da < 0) a = intersect(a, b, da, db);
            else if (db < 0) b = intersect(a, b, da, db);
        }
        return 1;
    }
    // A triangle gains at most one vertex per clipping plane.
    Position a[9], b[9];
    std::copy_n(p, 3, a);
    Position *in = a, *out = b;
    unsigned n = 3;
    for (; mask; mask &= mask - 1) {
        const unsigned plane = __builtin_ctz(mask);
        unsigned m = 0;
        Position prev = in[n - 1];
        float dp = distance(prev, plane);
        for (unsigned i = 0; i < n; ++i) {
            const float di = distance(in[i], plane);
            if (((dp < 0 && di > 0) || (dp > 0 && di < 0)) && m < 9)
                out[m++] = intersect(prev, in[i], dp, di);
            if (di >= 0 && m < 9) out[m++] = in[i];
            prev = in[i], dp = di;
        }
        if (m < 3) return 0;
        n = m;
        std::swap(in, out);
    }
    return n - 2;
}

struct Draw {
    u32 topology = 0, count = 0, instances = 0, arity = 0;
    u32 geometry_instances = 0;
    bool depth = true, dispatch = false;
    const u32* indirect = nullptr;
    u32 skip = 0, stride = 0;  // DrawAuto
    const u8* indices = nullptr;
    u32 index_bytes = 0, index_size = 0;
    const Position* positions = nullptr;
    const u32* length = nullptr;
    u32 capacity = 0;

    void reduce(Results& sum) const {
        if (dispatch) {
            sum[10] += u64(count) * indirect[0] * indirect[1] * indirect[2];
            return;
        }
        u32 n = count, copies = instances, first = 0;
        if (stride) {
            n = *indirect > skip ? (*indirect - skip) / stride : 0;
            copies = 1;
        } else if (indirect) {
            n = indirect[0], copies = indirect[1], first = indirect[2];
        }
        Assembly a = assembled(topology, n);
        if (indices && (u64(first) + n) * index_size <= index_bytes) {
            a = {};
            // Restart indices separate strips. Neither the sentinel nor
            // vertices from the next strip can complete an earlier triangle.
            u32 start = 0;
            auto finish = [&](u32 at) {
                auto part = assembled(topology, at - start);
                a.vertices += part.vertices;
                a.primitives += part.primitives;
                start = at + 1;
            };
            for (u32 i = 0; i < n; ++i) {
                u32 v = ~0u;
                std::memcpy(&v, indices + (u64(first) + i) * index_size, index_size);
                if (v == ~0u) finish(i);
            }
            finish(n);
        }
        // IA counts input elements including strip cut indices, but a cut
        // neither invokes the vertex shader nor contributes to a primitive.
        sum[0] += u64(n) * copies;
        sum[1] += a.primitives * copies;
        // Without vertex stores the number of actual vertex cache hits
        // isn't observable. Use the assembled invocation count on this path.
        sum[2] += a.vertices * copies;
        sum[3] += a.primitives * copies * geometry_instances;
        if (topology >= 33) sum[8] += a.primitives * copies;
        if (!positions || !length || !arity) return;
        const u32 vertices = std::min(*length / u32(sizeof(Position)), capacity);
        const u32 primitives = vertices / arity;
        if (geometry_instances) sum[4] += primitives;
        // Domain invocations on this path use the expanded patch output.
        // Shared vertices and a following GS can obscure the exact count.
        if (topology >= 33 && !geometry_instances) sum[9] += vertices;
        sum[5] += primitives;
        for (u32 i = 0; i < primitives; ++i) sum[6] += clipped(positions + i * arity, arity, depth);
    }
};
}  // namespace stats
