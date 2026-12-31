// The affected compiler reads a cube shadow reference from coordinate W
// as well as from the explicit Dref operand. Only a non-array cube has a
// spare W. Preserve Dref itself, all image operands and the original SSA
// value (which may also be used by ordinary samples or arithmetic).
#pragma once

#include <vector>
#include "../gpu/spirv.hpp"

namespace pntvk::cube_reference {
using namespace spv;

inline bool rewrite(const u32* words, size_t count, std::vector<u32>& out) {
    constexpr u32 max_bound = 0x003fffff, dim_cube = 3;
    if (count < 5 || words[0] != 0x07230203 || !words[3] || words[3] > max_bound) return false;
    const auto begin = words + 5, end = words + count;
    const u32* functions = nullptr;
    auto sample = [](u32 op) { return op == OpImageSampleDrefImplicitLod || op == OpImageSampleDrefExplicitLod; };
    auto plain_cube = [](const u32* p) { return (*p & 0xffff) == OpTypeImage && (*p >> 16) >= 9 &&
                                              p[3] == dim_cube && !p[5]; };
    bool cube = false, dref = false;
    for (auto p = begin; p < end; p += *p >> 16) {
        const u32 n = *p >> 16, op = *p & 0xffff;
        if (!n || size_t(end - p) < n) return false;
        if (op == OpFunction && !functions) {
            if (!cube) return true;
            functions = p;
        }
        if (plain_cube(p)) cube = true;
        if (sample(op)) dref = true;
    }
    if (!functions || !dref) return true;

    // Tag only the relevant type IDs and values. A result type can be
    // used by loads, parameters, phi nodes, composites, copies, etc.
    enum Kind : uint8_t { Other, Scalar, Vec3, Vec4, Cube, SampledCube, Coord3, Coord4, Sampler };
    const u32 bound = words[3];
    std::vector<Kind> ids(bound);
    auto kind = [&](u32 id) { return id < bound ? ids[id] : Other; };
    auto mark = [&](u32 id, Kind value) { if (id < bound) ids[id] = value; };
    u32 float_type = 0, vec4_type = 0, next = bound;
    auto start = words;
    for (auto p = begin; p < end; p += *p >> 16) {
        const u32 n = *p >> 16, op = *p & 0xffff;
        if (op == OpTypeFloat && n == 3 && p[2] == 32) {
            float_type = p[1];
            mark(p[1], Scalar);
        } else if (op == OpTypeVector && n == 4 && kind(p[2]) == Scalar) {
            if (p[3] == 3) mark(p[1], Vec3);
            if (p[3] == 4) {
                vec4_type = p[1];
                mark(p[1], Vec4);
            }
        } else if (plain_cube(p)) {
            mark(p[1], Cube);
        } else if (op == OpTypeSampledImage && n == 3 && kind(p[2]) == Cube) {
            mark(p[1], SampledCube);
        } else if (n >= 3) {
            switch (kind(p[1])) {
            case Vec3: mark(p[2], Coord3); break;
            case Vec4: mark(p[2], Coord4); break;
            case SampledCube: mark(p[2], Sampler); break;
            default: break;
            }
        }
        if (!sample(op) || n < 6 || kind(p[3]) != Sampler) continue;
        const Kind coord = kind(p[4]);
        if (p < functions || !float_type || (coord != Coord3 && coord != Coord4)) return false;
        if (start == words) {
            out.reserve(count + 32);
            out.insert(out.end(), words, functions);
            start = functions;
            if (!vec4_type) {
                vec4_type = next++;
                out.insert(out.end(), {(4u << 16) | OpTypeVector, vec4_type, float_type, 4});
            }
        }
        if (next >= max_bound) return false;
        out.insert(out.end(), start, p);
        if (coord == Coord3)
            out.insert(out.end(), {(5u << 16) | OpCompositeConstruct, vec4_type, next, p[4], p[5]});
        else
            out.insert(out.end(), {(6u << 16) | OpCompositeInsert, vec4_type, next, p[5], p[4], 3});
        out.insert(out.end(), p, p + n);
        out[out.size() - n + 4] = next++;
        start = p + n;
    }
    if (start != words) {
        out.insert(out.end(), start, end);
        out[3] = next;
    }
    return true;
}
}  // namespace pntvk::cube_reference
