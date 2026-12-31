#pragma once

#include "spirv.hpp"

namespace hondows::graphics {
// The canonical image stores DXGI's four bytes, including across typed and
// typeless copies. Only the working attachment of a signed view is FP16.
enum class SnormPass { Load, Store, Resolve };

inline std::vector<uint32_t> snorm_vertex()
{
    using namespace spv;
    Module m;
    m.cap(1);  // Shader
    const auto vertex = m.global(Input, m.sint());
    const auto position = m.global(Output, m.f32(4));
    m.decorate(vertex, BuiltIn, {BVertexIndex});
    m.decorate(position, BuiltIn, {BPosition});
    const auto fn = m.id();
    m.put(OpFunction, {m.void_(), fn, 0, m.type(OpTypeFunction, {m.void_()})});
    m.label(m.id());
    const auto index = m.op(OpLoad, m.sint(), {vertex});
    auto axis = [&](int n) {
        const auto high = m.op(OpIEqual, m.bool_(), {index, m.ci(n)});
        return m.op(OpSelect, m.f32(), {high, m.cf(3.f), m.cf(-1.f)});
    };
    m.put(OpStore, {position, m.op(OpCompositeConstruct, m.f32(4), {axis(1), axis(2), m.cf(0.f), m.cf(1.f)})});
    m.put(OpReturn, {});
    m.put(OpFunctionEnd, {});
    return m.finish(0, fn);  // Vertex
}

inline std::vector<uint32_t> snorm_fragment(SnormPass pass, uint32_t samples)
{
    using namespace spv;
    // GLSL.std.450 fixed-point conversions. Each pair preserves the byte
    // order and changes only the signed interpretation of each channel.
    Module m;
    m.cap(1);  // Shader
    m.mode(7); // OriginUpperLeft
    const auto vec = m.f32(4);
    const auto coord = m.global(Input, vec);
    const auto result = m.global(Output, vec);
    m.decorate(coord, BuiltIn, {BFragCoord});
    m.decorate(result, Location, {0});
    const auto image = m.type(OpTypeImage, {m.f32(), 1, 0, 0, samples > 1 ? 1u : 0u, 1, 0});
    const auto source = m.global(UniformConstant, image);
    m.decorate(source, DescriptorSet, {0});
    m.decorate(source, Binding, {0});
    const bool per_sample = samples > 1 && pass != SnormPass::Resolve;
    const auto index = per_sample ? m.global(Input, m.sint()) : 0;
    if (per_sample) {
        m.cap(35);  // SampleRateShading
        m.decorate(index, BuiltIn, {BSampleId});
        m.decorate(index, Flat);
    }

    const auto fn = m.id();
    m.put(OpFunction, {m.void_(), fn, 0, m.type(OpTypeFunction, {m.void_()})});
    m.label(m.id());
    const auto frag = m.op(OpLoad, vec, {coord});
    const auto xy = m.op(OpConvertFToS, m.sint(2), {m.op(OpVectorShuffle, m.f32(2), {frag, frag, 0, 1})});
    const auto src = m.op(OpLoad, image, {source});
    auto read = [&](uint32_t sample) {
        const auto raw = m.op(OpImageFetch, vec, {src, xy, samples > 1 ? 0x40u : 2u, sample}); // Sample or Lod
        if (pass == SnormPass::Store) return raw;
        return m.glsl(UnpackSnorm4x8, vec, {m.glsl(PackUnorm4x8, m.uint(), {raw})});
    };
    uint32_t color;
    if (pass == SnormPass::Resolve) {
        auto sum = m.null(vec);
        for (uint32_t i = 0; i < samples; ++i) sum = m.op(OpFAdd, vec, {sum, read(m.cu(i))});
        color = m.op(OpVectorTimesScalar, vec, {sum, m.cf(1.f / samples)});
    } else {
        color = read(per_sample ? m.op(OpLoad, m.sint(), {index}) : m.ci(0));
    }
    if (pass != SnormPass::Load)
        color = m.glsl(UnpackUnorm4x8, vec, {m.glsl(PackSnorm4x8, m.uint(), {color})});
    m.put(OpStore, {result, color});
    m.put(OpReturn, {});
    m.put(OpFunctionEnd, {});
    return m.finish(4, fn);  // Fragment
}
} // namespace hondows::graphics
