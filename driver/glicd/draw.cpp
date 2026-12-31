// Drawing: OpenGL's state and arrays as Direct3D's.
#include "gl.hpp"

#include <math.h>
#include <string.h>

#include <algorithm>
#include <bit>
#include <string_view>
#include <utility>

namespace gl {

namespace {

// State objects, by what they were made of.
template <typename Object, typename Desc>
struct Cache {
    struct Less { bool operator()(const Desc& a, const Desc& b) const { return memcmp(&a, &b, sizeof a) < 0; } };
    std::map<Desc, Com<Object>, Less> all;
    template <typename Make>
    Object* get(const Desc& d, Make make) {
        auto [i, fresh] = all.try_emplace(d);
        if (fresh) make(&d, i->second.put());
        return i->second.get();
    }
};
Cache<ID3D11BlendState, D3D11_BLEND_DESC> blends;
Cache<ID3D11DepthStencilState, D3D11_DEPTH_STENCIL_DESC> depths;
Cache<ID3D11RasterizerState, D3D11_RASTERIZER_DESC> rasters;

// Room for what is written for one draw: vertices from memory, indices, constants.
struct Stream {
    UINT kind;
    UINT size = 0, at = 0;
    Com<ID3D11Buffer> buffer;
    // Place the whole draw before mapping. Overwriting the start of
    // a stream with WRITE_DISCARD invalidates all previous offsets.
    template<class Write>
    int write(Device& d, UINT n, UINT align, UINT minimum, Write fill) {
        auto aligned = [align](UINT value) { return (value + align - 1) / align * align; };
        minimum = aligned(minimum);
        if (minimum > INT_MAX || n > INT_MAX - minimum) return -1;
        const UINT required = minimum + n;
        UINT start = aligned(std::max(at, minimum));
        D3D11_MAP how = D3D11_MAP_WRITE_NO_OVERWRITE;
        if (!buffer || start > size || n > size - start) {
            how = D3D11_MAP_WRITE_DISCARD, start = minimum;
            if (required > size || !buffer) {
                size = std::max<UINT>(required <= INT_MAX / 2 ? 2 * required : required, 1 << 20);
                const D3D11_BUFFER_DESC b{size, D3D11_USAGE_DYNAMIC, kind, D3D11_CPU_ACCESS_WRITE, 0, 0};
                if (FAILED(d.device->CreateBuffer(&b, nullptr, buffer.put()))) return size = 0, -1;
            }
        }
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(d.context->Map(buffer.get(), 0, how, 0, &m))) return -1;
        fill(static_cast<u_char*>(m.pData) + start);
        d.context->Unmap(buffer.get(), 0);
        at = start + n;
        return int(start);
    }
    int put(Device& d, const void* data, size_t bytes, UINT align) {
        if (bytes > INT_MAX) return -1;
        return write(d, UINT(bytes), align, 0, [&](u_char* p) { memcpy(p, data, bytes); });
    }
};
Stream vertices{D3D11_BIND_VERTEX_BUFFER};

// Fans, quads and small client index arrays often repeat the same indices
// with new vertex data. Compare the final indices after conversion, including
// any changes to the provoking vertex, primitive restart or the client array.
struct IndexStream : Stream {
    u_int previous[32];
    size_t count = 0;

    int upload(Device& d, const std::vector<u_int>& list) {
        const size_t bytes = list.size() * sizeof(u_int);
        if (count && count == list.size() && !memcmp(previous, list.data(), bytes))
            return int(at - bytes);
        // Only the latest range is reusable. Even a failed write may discard
        // or replace the buffer, so invalidate before starting another.
        count = 0;
        const int offset = put(d, list.data(), bytes, 4);
        if (offset >= 0 && bytes <= sizeof(previous)) {
            memcpy(previous, list.data(), bytes);
            count = list.size();
        }
        return offset;
    }
};
IndexStream indices{{D3D11_BIND_INDEX_BUFFER}};

// Match Driver in glsl.cpp. Keep the common buffer and update size unchanged
// for programs which never sample an integer texture with normalized coordinates.
struct Values {
    int first_vertex;
    float size, window[2], clip[8];
    UINT swizzles[16][4];
    struct PointSampler { UINT modes; float bias, lo, hi; UINT border[4]; } points[16];
};
struct Driver { Com<ID3D11Buffer> buffer; Values data = {INT_MIN}; } drivers[2];

D3D11_BLEND blend_of(GLenum f, bool alpha) {
    switch (f) {
    case GL_ZERO: return D3D11_BLEND_ZERO;
    case GL_ONE: return D3D11_BLEND_ONE;
    case GL_SRC_COLOR: return alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    case GL_ONE_MINUS_SRC_COLOR: return alpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
    case GL_DST_COLOR: return alpha ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
    case GL_ONE_MINUS_DST_COLOR: return alpha ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
    case GL_SRC_ALPHA: return D3D11_BLEND_SRC_ALPHA;
    case GL_ONE_MINUS_SRC_ALPHA: return D3D11_BLEND_INV_SRC_ALPHA;
    case GL_DST_ALPHA: return D3D11_BLEND_DEST_ALPHA;
    case GL_ONE_MINUS_DST_ALPHA: return D3D11_BLEND_INV_DEST_ALPHA;
    case GL_SRC_ALPHA_SATURATE: return alpha ? D3D11_BLEND_ONE : D3D11_BLEND_SRC_ALPHA_SAT;
    case GL_SRC1_COLOR: return alpha ? D3D11_BLEND_SRC1_ALPHA : D3D11_BLEND_SRC1_COLOR;
    case GL_ONE_MINUS_SRC1_COLOR: return alpha ? D3D11_BLEND_INV_SRC1_ALPHA : D3D11_BLEND_INV_SRC1_COLOR;
    case GL_SRC1_ALPHA: return D3D11_BLEND_SRC1_ALPHA;
    case GL_ONE_MINUS_SRC1_ALPHA: return D3D11_BLEND_INV_SRC1_ALPHA;
    case GL_CONSTANT_COLOR: case GL_CONSTANT_ALPHA: return D3D11_BLEND_BLEND_FACTOR;
    case GL_ONE_MINUS_CONSTANT_COLOR: case GL_ONE_MINUS_CONSTANT_ALPHA: return D3D11_BLEND_INV_BLEND_FACTOR;
    default: return D3D11_BLEND_ONE;
    }
}
D3D11_BLEND_OP blend_op(GLenum f) {
    return f == GL_FUNC_SUBTRACT ? D3D11_BLEND_OP_SUBTRACT : f == GL_FUNC_REVERSE_SUBTRACT ? D3D11_BLEND_OP_REV_SUBTRACT : f == GL_MIN ? D3D11_BLEND_OP_MIN : f == GL_MAX ? D3D11_BLEND_OP_MAX : D3D11_BLEND_OP_ADD;
}
D3D11_COMPARISON_FUNC compare(GLenum f) { return f >= GL_NEVER && f <= GL_ALWAYS ? D3D11_COMPARISON_FUNC(f - GL_NEVER + 1) : D3D11_COMPARISON_ALWAYS; }
D3D11_STENCIL_OP stencil_op(GLenum f) {
    switch (f) {
    case GL_ZERO: return D3D11_STENCIL_OP_ZERO;
    case GL_REPLACE: return D3D11_STENCIL_OP_REPLACE;
    case GL_INCR: return D3D11_STENCIL_OP_INCR_SAT;
    case GL_DECR: return D3D11_STENCIL_OP_DECR_SAT;
    case GL_INCR_WRAP: return D3D11_STENCIL_OP_INCR;
    case GL_DECR_WRAP: return D3D11_STENCIL_OP_DECR;
    case GL_INVERT: return D3D11_STENCIL_OP_INVERT;
    default: return D3D11_STENCIL_OP_KEEP;
    }
}

// These bindings live on the one immediate context, under Device::lock.
// D3D holds the references while bound. Forget them on context switches,
// internal draws or ClearState. Vertex buffers can be unbound implicitly
// by stream output, so keep rebinding them.
template <typename T>
struct Binding {
    T value{};
    bool valid = false;
    bool changed(T next) {
        if (valid && value == next) return false;
        value = next;
        return valid = true;
    }
};
// Sampler, texture and uniform-block runs need not start at slot zero.
// The mask distinguishes a known null binding from a slot we never set.
template <typename T>
struct Slots {
    T values[16]{};
    UINT known = 0;
    bool changed(UINT first, UINT count, T* next) {
        const UINT run = ((1u << count) - 1) << first;
        const size_t bytes = count * sizeof(T);
        if ((known & run) == run && !memcmp(values + first, next, bytes)) return false;
        memcpy(values + first, next, bytes);
        known |= run;
        return true;
    }
};
struct Bindings {
    Binding<ID3D11VertexShader*> vertex;
    Binding<ID3D11GeometryShader*> geometry;
    Binding<ID3D11PixelShader*> pixel;
    Binding<D3D11_PRIMITIVE_TOPOLOGY> topology;
    Binding<ID3D11InputLayout*> layout;
    Binding<ID3D11Buffer*> uniforms, driver;
    Binding<ID3D11RasterizerState*> raster;
    Binding<ID3D11DepthStencilState*> depth;
    Binding<ID3D11BlendState*> blend;
    UINT mask = 0, reference = 0;
    float color[4]{};
    Targets targets{};
    D3D11_VIEWPORT viewport{};
    D3D11_RECT scissor{};
    bool valid = false;
    Slots<ID3D11SamplerState*> samplers[3];
    Slots<ID3D11ShaderResourceView*> textures[3];
    Slots<ID3D11Buffer*> blocks;
} bound_draw;

void state(Context& c, Device& d, const Targets& s, bool widened) {
    if (d.last != &c) {
        bound_draw = {};
        d.last = &c;
    }
    ID3D11DeviceContext& x = *d.context.get();
    auto& previous = bound_draw.targets;
    if (!bound_draw.valid || previous.depth != s.depth || previous.count != s.count ||
        memcmp(previous.color, s.color, sizeof(*s.color) * s.count)) {
        x.OMSetRenderTargets(s.count, s.color, s.depth);
        previous = s;
        for (auto& stage : bound_draw.textures) stage.known = 0;
    }

    D3D11_BLEND_DESC b;
    memset(&b, 0, sizeof b);
    b.AlphaToCoverageEnable = c.enabled(GL_SAMPLE_ALPHA_TO_COVERAGE);
    auto& t = b.RenderTarget[0];
    t.SrcBlend = blend_of(c.blend_src, false), t.DestBlend = blend_of(c.blend_dst, false), t.BlendOp = blend_op(c.blend_op);
    t.SrcBlendAlpha = blend_of(c.blend_src_alpha, true), t.DestBlendAlpha = blend_of(c.blend_dst_alpha, true), t.BlendOpAlpha = blend_op(c.blend_op_alpha);
    for (int k = 0; k < 8; ++k) {
        if (k) b.RenderTarget[k] = t;
        b.RenderTarget[k].BlendEnable = c.on.blend[k];
        if (c.on.blend[k] != c.on.blend[0]) b.IndependentBlendEnable = TRUE;
        b.RenderTarget[k].RenderTargetWriteMask = 0;
        for (int i = 0; i < 4; ++i) b.RenderTarget[k].RenderTargetWriteMask |= c.color_mask[k][i] << i;
        if (memcmp(c.color_mask[k], c.color_mask[0], 4 * sizeof(bool))) b.IndependentBlendEnable = TRUE;
    }
    auto* blend = blends.get(b, [&](auto* p, auto** o) { d.device->CreateBlendState(p, o); });
    const UINT mask = c.enabled(GL_SAMPLE_MASK) ? c.sample_mask : ~0u;
    if (bound_draw.blend.changed(blend) || bound_draw.mask != mask ||
        memcmp(bound_draw.color, c.blend_color, sizeof c.blend_color)) {
        x.OMSetBlendState(blend, c.blend_color, mask);
        bound_draw.mask = mask;
        memcpy(bound_draw.color, c.blend_color, sizeof c.blend_color);
    }

    D3D11_DEPTH_STENCIL_DESC z;
    memset(&z, 0, sizeof z);
    z.DepthEnable = c.enabled(GL_DEPTH_TEST);
    z.DepthWriteMask = c.depth_mask ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    z.DepthFunc = compare(c.depth_func);
    z.StencilEnable = c.enabled(GL_STENCIL_TEST);
    z.StencilReadMask = UINT8(c.stencil[0].mask), z.StencilWriteMask = UINT8(c.stencil[0].write);
    auto side = [](const Context::Stencil& s) { return D3D11_DEPTH_STENCILOP_DESC{stencil_op(s.fail), stencil_op(s.depth_fail), stencil_op(s.pass), compare(s.func)}; };
    z.FrontFace = side(c.stencil[0]), z.BackFace = side(c.stencil[1]);
    auto* depth = depths.get(z, [&](auto* p, auto** o) { d.device->CreateDepthStencilState(p, o); });
    if (bound_draw.depth.changed(depth) || bound_draw.reference != UINT(c.stencil[0].ref)) {
        bound_draw.reference = UINT(c.stencil[0].ref);
        x.OMSetDepthStencilState(depth, bound_draw.reference);
    }

    D3D11_RASTERIZER_DESC r;
    memset(&r, 0, sizeof r);
    r.FillMode = c.polygon == GL_LINE ? D3D11_FILL_WIREFRAME : D3D11_FILL_SOLID;
    r.CullMode = widened || !c.enabled(GL_CULL_FACE) || c.cull == GL_FRONT_AND_BACK ? D3D11_CULL_NONE : c.cull == GL_FRONT ? D3D11_CULL_FRONT : D3D11_CULL_BACK;
    r.FrontCounterClockwise = c.front == GL_CW;  // the picture is upside down for Direct3D
    if (c.enabled(GL_POLYGON_OFFSET_FILL)) r.DepthBias = INT(lroundf(c.offset_units)), r.SlopeScaledDepthBias = c.offset_factor;
    r.DepthClipEnable = !c.enabled(GL_DEPTH_CLAMP);
    r.ScissorEnable = TRUE;
    r.MultisampleEnable = c.enabled(GL_MULTISAMPLE);
    auto* raster = rasters.get(r, [&](auto* p, auto** o) { d.device->CreateRasterizerState(p, o); });
    if (bound_draw.raster.changed(raster)) x.RSSetState(raster);

    const D3D11_VIEWPORT v{float(c.viewport[0]), float(c.viewport[1]), float(c.viewport[2]), float(c.viewport[3]), float(std::min(c.depth_range[0], c.depth_range[1])),
                           float(std::max(c.depth_range[0], c.depth_range[1]))};
    if (!bound_draw.valid || memcmp(&bound_draw.viewport, &v, sizeof v)) {
        x.RSSetViewports(1, &v);
        bound_draw.viewport = v;
    }
    D3D11_RECT cut{0, 0, s.w, s.h};
    if (c.enabled(GL_SCISSOR_TEST))
        cut = {std::max(c.scissor[0], 0), std::max(c.scissor[1], 0), std::max(c.scissor[0] + c.scissor[2], 0), std::max(c.scissor[1] + c.scissor[3], 0)};
    if (c.enabled(GL_RASTERIZER_DISCARD)) cut = {};
    if (!bound_draw.valid || memcmp(&bound_draw.scissor, &cut, sizeof cut)) {
        x.RSSetScissorRects(1, &cut);
        bound_draw.scissor = cut;
    }
    bound_draw.valid = true;
}

int bytes_of(GLenum type) {
    switch (type) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT: case GL_UNSIGNED_SHORT: case GL_HALF_FLOAT: return 2;
    case GL_DOUBLE: return 8;
    default: return 4;
    }
}
// Direct3D's format for an attribute, or unknown when it has none and the values are to be turned into float.
DXGI_FORMAT format_of(const Attribute& a) {
    const int n = a.size;
    auto pick = [&](DXGI_FORMAT one, DXGI_FORMAT two, DXGI_FORMAT four) { return n == 1 ? one : n == 2 ? two : n == 4 ? four : DXGI_FORMAT_UNKNOWN; };
#define PICK(bits, kind) pick(DXGI_FORMAT_R##bits##_##kind, DXGI_FORMAT_R##bits##G##bits##_##kind, DXGI_FORMAT_R##bits##G##bits##B##bits##A##bits##_##kind)
    if (n == GL_BGRA) return a.type == GL_UNSIGNED_BYTE && a.normalized ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_UNKNOWN;
    if (a.type == GL_FLOAT) return n == 3 ? DXGI_FORMAT_R32G32B32_FLOAT : PICK(32, FLOAT);
    if (a.type == GL_HALF_FLOAT) return PICK(16, FLOAT);
    if (a.integer) switch (a.type) {
        case GL_BYTE: return PICK(8, SINT);
        case GL_UNSIGNED_BYTE: return PICK(8, UINT);
        case GL_SHORT: return PICK(16, SINT);
        case GL_UNSIGNED_SHORT: return PICK(16, UINT);
        case GL_INT: return n == 3 ? DXGI_FORMAT_R32G32B32_SINT : PICK(32, SINT);
        case GL_UNSIGNED_INT: return n == 3 ? DXGI_FORMAT_R32G32B32_UINT : PICK(32, UINT);
        }
    if (a.normalized) switch (a.type) {
        case GL_BYTE: return PICK(8, SNORM);
        case GL_UNSIGNED_BYTE: return PICK(8, UNORM);
        case GL_SHORT: return PICK(16, SNORM);
        case GL_UNSIGNED_SHORT: return PICK(16, UNORM);
        case GL_UNSIGNED_INT_2_10_10_10_REV: return n == 4 ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_UNKNOWN;
        }
#undef PICK
    return DXGI_FORMAT_UNKNOWN;
}
template <typename T>
T read(const u_char* p) { T v; memcpy(&v, p, sizeof v); return v; }
}  // namespace

void unpack(GLenum type, bool normalized, u_int v, float* to) {
    const bool s = type == GL_INT_2_10_10_10_REV;
    for (int i = 0; i < 4; ++i) {
        const int bits = i == 3 ? 2 : 10;
        const u_int u = v >> 10 * i & ((1u << bits) - 1);
        const int w = s ? int(u << (32 - bits)) >> (32 - bits) : int(u);
        to[i] = normalized ? s ? std::max(float(w) / float((1 << (bits - 1)) - 1), -1.f) : float(u) / float((1u << bits) - 1) : float(w);
    }
}
// One vertex's attribute as four numbers: float, or int where the shader wants whole ones.
void convert(const Attribute& a, const u_char* p, void* to) {
    int whole[4] = {0, 0, 0, 1};
    float real[4] = {0, 0, 0, 1};
    if (a.type == GL_INT_2_10_10_10_REV || a.type == GL_UNSIGNED_INT_2_10_10_10_REV) {
        unpack(a.type, a.normalized, read<u_int>(p), real);
        if (a.size == GL_BGRA) std::swap(real[0], real[2]);
        memcpy(to, real, sizeof real);
        return;
    }
    const int n = a.size == GL_BGRA ? 4 : a.size, step = bytes_of(a.type);
    for (int i = 0; i < n; ++i, p += step) {
        double v = 0, most = 1;
        switch (a.type) {
        case GL_BYTE: v = read<signed char>(p), most = 127; break;
        case GL_UNSIGNED_BYTE: v = *p, most = 255; break;
        case GL_SHORT: v = read<short>(p), most = 32767; break;
        case GL_UNSIGNED_SHORT: v = read<u_short>(p), most = 65535; break;
        case GL_INT: v = read<int>(p), most = 2147483647.; break;
        case GL_UNSIGNED_INT: v = read<u_int>(p), most = 4294967295.; break;
        case GL_HALF_FLOAT: v = half(read<u_short>(p)); break;
        case GL_DOUBLE: v = read<double>(p); break;
        default: v = read<float>(p);
        }
        whole[i] = a.type == GL_UNSIGNED_INT ? int(u_int(v)) : a.integer ? int(v) : 0;
        real[i] = float(a.normalized ? std::max(v / most, -1.) : v);
    }
    if (a.size == GL_BGRA) std::swap(real[0], real[2]);
    a.integer ? memcpy(to, whole, sizeof whole) : memcpy(to, real, sizeof real);
}
int bytes_of(const Attribute& a) {
    return (a.type == GL_INT_2_10_10_10_REV || a.type == GL_UNSIGNED_INT_2_10_10_10_REV ? 1 : a.size == GL_BGRA ? 4 : a.size) * bytes_of(a.type);
}

namespace {

// D3D11 has no signed, normalized 10:10:10:2 input format. A scalar
// R32_UINT input and a specialized vertex shader avoid expanding the VBO
// every draw. Limit variants per linked program and use the CPU conversion
// for unusual layouts or if the optional shader cannot be made.
const Program::PackedInput* packed_input(Device& d, Program& p, bool swizzled, UINT mask) {
    const UINT key = mask | (UINT(swizzled) << 16) | (UINT(p.no_gradients) << 17);
    if (auto it = p.packed.find(key); it != p.packed.end()) return it->second.shader ? &it->second : nullptr;
    if (p.packed.size() >= 8) return nullptr;
    auto& v = p.packed[key];
    v.mask = mask;
    std::string source, errors;
    if (swizzled) source += "#define SWIZZLED\n";
    if (p.no_gradients) source += "#define NO_GRADIENTS\n";
    for (unsigned i = 0; i < 16; ++i)
        if (mask & (1u << i)) source += "#define PNT_SNORM_" + std::to_string(i) + "\n";
    auto code = compile(source + p.l.vertex, "main", "vs_5_0", &errors);
    if (!code || FAILED(d.device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, v.shader.put())))
        return nullptr;
    v.code = std::move(code);
    return &v;
}

// Adjacent client arrays can share a single upload. Only copy complete,
// tightly packed vertices, never a gap or the tail after the last field.
// Keep the normal input slots and spell their offsets relative to the copy.
UINT client_stride(const Context& c, int high) {
    const auto& attrs = c.program->l.attributes;
    if (attrs.size() < 2 || attrs.size() > 16 || high < 0) return 0;
    UINT stride = 0, bytes = 0;
    uintptr_t start = 0;
    for (const auto& v : attrs) {
        if (unsigned(v.location) >= 16 || v.type.cols != 1 || !v.type.dims.empty()) return 0;
        const Attribute& a = c.array->a[v.location];
        if (!a.on || a.buffer || !a.pointer || a.divisor || a.stride <= 0 || a.stride > 2048 ||
            a.integer != (v.type.base != glsl::Base::Float) || format_of(a) == DXGI_FORMAT_UNKNOWN) return 0;
        const auto address = reinterpret_cast<uintptr_t>(a.pointer);
        if (!bytes) start = address, stride = UINT(a.stride);
        if (UINT(a.stride) != stride || address - start != bytes) return 0;
        bytes += bytes_of(a);
        if (bytes % 4) return 0;
    }
    if (bytes != stride || UINT(high) >= INT_MAX / stride) return 0;
    return (UINT(high) + 1) * stride <= UINTPTR_MAX - start ? stride : 0;
}

// A draw can mix native buffers, disabled attributes, client arrays and
// attributes that require conversion. First describe all CPU copies, then
// write them directly into a single mapping. No pointer survives input().
struct VertexUploads {
    struct Field {
        const u_char* data;
        const Attribute* conversion;
        UINT stride, width, step, count, valid, begin, skip;
    } fields[16];
    UINT bytes = 0, minimum = 0, slots = 0;

    bool add(UINT slot, const u_char* data, const Attribute* conversion, UINT stride, UINT width,
             UINT step, UINT first, UINT count, UINT valid) {
        const UINT begin = (bytes + 15) & ~15u;
        const auto skip = 1ull * first * step;
        const auto end = begin + 1ull * count * step;
        if (end > INT_MAX || skip > INT_MAX) return false;
        // Preserve the original vertex indices. If the first copied vertex
        // is nonzero, leave enough space to back up its D3D binding.
        if (skip > begin) minimum = std::max(minimum, UINT(skip) - begin);
        fields[slot] = {data, conversion, stride, width, step, count, valid, begin, UINT(skip)};
        bytes = UINT(end);
        slots |= 1u << slot;
        return true;
    }

    bool submit(Device& d, ID3D11Buffer** buffers, UINT* offsets) {
        if (!slots) return true;
        const int start = vertices.write(d, bytes, 16, minimum, [&](u_char* out) {
            for (UINT mask = slots; mask; mask &= mask - 1) {
                const auto& f = fields[std::countr_zero(mask)];
                auto* dst = out + f.begin;
                if (f.valid && !f.conversion && f.stride == f.step && f.width == f.step) {
                    memcpy(dst, f.data, f.valid * f.step);
                } else {
                    for (UINT j = 0; j < f.valid; ++j) {
                        const auto* src = f.data + size_t(j) * f.stride;
                        if (f.conversion) convert(*f.conversion, src, dst + j * f.step);
                        else memcpy(dst + j * f.step, src, f.width);
                    }
                }
                if (f.valid < f.count) memset(dst + f.valid * f.step, 0, (f.count - f.valid) * f.step);
            }
        });
        if (start < 0) return false;
        for (UINT mask = slots; mask; mask &= mask - 1) {
            const UINT i = std::countr_zero(mask);
            buffers[i] = vertices.buffer.get();
            offsets[i] = UINT(start) + fields[i].begin - fields[i].skip;
        }
        return true;
    }
};

bool input(Context& c, Device& d, const Draw& w, int low, int high, const Program::PackedInput* packed, bool rebase) {
    Program& p = *c.program;
    ID3D11DeviceContext& x = *d.context.get();
    D3D11_INPUT_ELEMENT_DESC e[16];
    ID3D11Buffer* buffers[16] = {};
    UINT strides[16] = {}, offsets[16] = {};
    UINT n = 0;
    // The common case is a hit. Only allocate a string on a new layout.
    UINT format_key[16][3];
    VertexUploads uploads;
    const UINT shared = rebase && !low ? client_stride(c, high) : 0;
    UINT at_byte = 0;
    if (shared) {
        const auto* first = c.array->a[p.l.attributes.front().location].pointer;
        const int location = vertices.put(d, first, shared * (UINT(high) + 1), 16);
        if (location < 0) return c.fail(GL_OUT_OF_MEMORY), false;
        at_byte = UINT(location);
    }
    for (const glsl::Variable& v : p.l.attributes) {
        int places = v.type.cols;
        for (int k : v.type.dims) places *= k;
        for (int k = 0; k < places && n < 16; ++k, ++n) {
            const int at = v.location + k;
            if (unsigned(at) >= 16) return false;
            const Attribute& a = c.array->a[at];
            const bool whole = v.type.base != glsl::Base::Float;
            DXGI_FORMAT f = whole ? DXGI_FORMAT_R32G32B32A32_SINT : DXGI_FORMAT_R32G32B32A32_FLOAT;
            if (v.type.base == glsl::Base::Uint) f = DXGI_FORMAT_R32G32B32A32_UINT;
            UINT divisor = 0;
            if (shared) {
                f = format_of(a), buffers[n] = vertices.buffer.get(), strides[n] = shared, offsets[n] = at_byte;
                at_byte += bytes_of(a);
            } else if (!a.on || (!a.buffer && !a.pointer)) {  // the same for all
                if (!uploads.add(n, reinterpret_cast<const u_char*>(&c.attribute[at]), nullptr, 16, 16, 16, 0, 1, 1))
                    return c.fail(GL_OUT_OF_MEMORY), false;
            } else {
                divisor = a.divisor;
                if ((a.size != GL_BGRA && (a.size < 1 || a.size > 4)) || a.stride < 0)
                    return c.fail(GL_INVALID_OPERATION), false;
                const int size = bytes_of(a);
                const UINT stride = a.stride ? a.stride : size;
                const DXGI_FORMAT own = packed && (packed->mask & (1u << at)) ? DXGI_FORMAT_R32_UINT : format_of(a);
                // Converted attributes share a temporary stream starting at
                // instance zero. Rebase every instanced input together.
                const size_t original = reinterpret_cast<size_t>(a.pointer);
                const unsigned long long skip = rebase && divisor ? 1ull * w.base_instance * stride : 0;
                if (skip > SIZE_MAX - original) return c.fail(GL_INVALID_OPERATION), false;
                const size_t offset = original + size_t(skip);
                if (a.buffer && (offset > UINT_MAX || (skip && offset > a.buffer->data.size())))
                    return c.fail(GL_INVALID_OPERATION), false;
                const UINT align = std::min(size, 4);
                if (a.buffer && own != DXGI_FORMAT_UNKNOWN && a.integer == whole && offset % align == 0 && stride % align == 0 && stride <= 2048) {
                    f = own, buffers[n] = a.buffer->on_gpu(d), strides[n] = stride, offsets[n] = UINT(offset);
                    if (!buffers[n]) return false;
                } else {
                    const int from = divisor ? 0 : low, to = divisor ? int(UINT(w.instances - 1) / divisor) : high;
                    if (from < 0 || to < from) return c.fail(GL_INVALID_OPERATION), false;
                    const UINT count = UINT(to - from) + 1;
                    const bool raw = !a.buffer && !divisor && own != DXGI_FORMAT_UNKNOWN && a.integer == whole;
                    const UINT step = raw ? (UINT(size) + 3) & ~3u : 16;
                    const size_t limit = a.buffer ? a.buffer->data.size() : SIZE_MAX;
                    if (offset > limit) return c.fail(GL_INVALID_OPERATION), false;
                    const auto start = 1ull * from * stride;
                    const size_t room = start < limit - offset ? limit - offset - size_t(start) : 0;
                    const UINT valid = room < UINT(size) ? 0 : UINT(std::min<size_t>(count, 1 + (room - size) / stride));
                    if (!a.buffer && valid < count) return c.fail(GL_INVALID_OPERATION), false;
                    const auto* src = !valid ? nullptr : a.buffer ? a.buffer->data.data() + offset + size_t(start)
                                                                : a.pointer + size_t(skip) + size_t(start);
                    if (!uploads.add(n, src, raw ? nullptr : &a, stride, UINT(size), step, UINT(from), count, valid))
                        return c.fail(GL_OUT_OF_MEMORY), false;
                    if (raw) f = own;
                    strides[n] = step;
                }
            }
            e[n] = {"ATTR", UINT(at), f, n, 0, divisor ? D3D11_INPUT_PER_INSTANCE_DATA : D3D11_INPUT_PER_VERTEX_DATA, divisor};
            format_key[n][0] = UINT(at);
            format_key[n][1] = UINT(f);
            format_key[n][2] = divisor;
        }
    }
    if (!uploads.submit(d, buffers, offsets)) return c.fail(GL_OUT_OF_MEMORY), false;
    const std::string_view key(reinterpret_cast<const char*>(format_key), n * sizeof(format_key[0]));
    auto i = p.layouts.lower_bound(key);
    const bool fresh = i == p.layouts.end() || i->first != key;
    if (fresh) i = p.layouts.emplace_hint(i, std::string(key), Com<ID3D11InputLayout>{});
    const auto& code = packed ? packed->code : p.code;
    if (fresh && n && FAILED(d.device->CreateInputLayout(e, n, code->GetBufferPointer(), code->GetBufferSize(), i->second.put()))) say("[pntgl] no input layout for the program");
    if (bound_draw.layout.changed(i->second.get())) x.IASetInputLayout(i->second.get());
    if (n) x.IASetVertexBuffers(0, n, buffers, strides, offsets);
    return !n || i->second;
}

// Direct3D constant buffers must be separate resources. Reuse a bounded
// set under the device lock, without retaining GL objects or mapped pointers.
ID3D11Buffer* uniform_block(Context& c, Device& d, size_t slot, size_t want, const Range& r) {
    if (!r.buffer || !want || want > 65536 || r.offset >= r.buffer->data.size()) return nullptr;
    const size_t available = r.buffer->data.size() - r.offset;
    const size_t used = std::min(want, r.size ? std::min(r.size, available) : available);
    const auto* src = r.buffer->data.data() + r.offset;
    UINT size = 16, bucket = 0;
    while (size < want) size *= 2, ++bucket;
    auto& b = d.blocks[slot][bucket];

    // Tag immutable snapshots across all contexts, without retaining the
    // buffer or relying on its address or GL name. A write, including PBO
    // packing, copy and feedback, clears the tag. A writable map stays untagged.
    auto& revision = r.buffer->revision;
    if (!revision && !(r.buffer->mapped & GL_MAP_WRITE_BIT) && d.next_revision)
        revision = d.next_revision++;
    if (b.gpu && revision && b.revision == revision && b.offset == r.offset && b.used == used)
        return b.gpu.get();
    b.revision = revision;
    b.offset = r.offset;
    if (b.gpu && used == b.used && !memcmp(b.bytes.data(), src, used)) return b.gpu.get();
    if (!b.gpu) b.bytes.resize(size);
    memcpy(b.bytes.data(), src, used);
    if (used < b.used) memset(b.bytes.data() + used, 0, b.used - used);
    b.used = used;
    if (!b.gpu) {
        const D3D11_BUFFER_DESC desc{size, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        const D3D11_SUBRESOURCE_DATA data{b.bytes.data(), 0, 0};
        if (FAILED(d.device->CreateBuffer(&desc, &data, b.gpu.put()))) c.fail(GL_OUT_OF_MEMORY);
    } else {
        // A whole-buffer update lets the UMD rename the backing slice while
        // earlier draws are still using the old contents.
        d.context->UpdateSubresource(b.gpu.get(), 0, nullptr, b.bytes.data(), 0, 0);
    }
    return b.gpu.get();
}

void constants(Context& c, Device& d, const Values& values) {
    ID3D11DeviceContext& x = *d.context.get();
    Program& p = *c.program;
    if (p.constants) {
        if (p.dirty) x.UpdateSubresource(p.constants.get(), 0, nullptr, p.uniforms.data(), 0, 0);
        ID3D11Buffer* b = p.constants.get();
        if (bound_draw.uniforms.changed(b))
            x.VSSetConstantBuffers(0, 1, &b), x.GSSetConstantBuffers(0, 1, &b), x.PSSetConstantBuffers(0, 1, &b);
    }
    p.dirty = false;
    if (!p.l.blocks.empty()) {
        ID3D11Buffer* buffers[12];  // the linker reserves b0 and b13
        const auto n = UINT(p.l.blocks.size());
        for (UINT i = 0; i < n; ++i)
            buffers[i] = uniform_block(c, d, i, p.l.blocks[i].size, c.uniform_ranges[p.block_binding[i]]);
        if (bound_draw.blocks.changed(1, n, buffers))
            x.VSSetConstantBuffers(1, n, buffers), x.GSSetConstantBuffers(1, n, buffers), x.PSSetConstantBuffers(1, n, buffers);
    }
    auto& [driver_constants, driver_values] = drivers[p.l.point_sampling];
    const UINT bytes = p.l.point_sampling ? sizeof(Values) : offsetof(Values, points);
    if (!driver_constants) {
        const D3D11_BUFFER_DESC b{bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        d.device->CreateBuffer(&b, nullptr, driver_constants.put());
    }
    if (memcmp(&driver_values, &values, bytes)) {
        memcpy(&driver_values, &values, bytes);
        x.UpdateSubresource(driver_constants.get(), 0, nullptr, &driver_values, 0, 0);
    }
    ID3D11Buffer* b = driver_constants.get();
    if (bound_draw.driver.changed(b))
        x.VSSetConstantBuffers(13, 1, &b), x.GSSetConstantBuffers(13, 1, &b), x.PSSetConstantBuffers(13, 1, &b);
}

// The pictures the program looks at, for all of its shaders. True: some have their parts in another order.
bool pictures(Context& c, Device& d, Values* values) {
    ID3D11DeviceContext& x = *d.context.get();
    const Program& p = *c.program;
    ID3D11ShaderResourceView* views[16] = {};
    ID3D11SamplerState* samplers[16] = {};
    bool swizzled = false;
    for (auto& s : values->swizzles) for (UINT i = 0; i < 4; ++i) s[i] = i;
    for (const glsl::Variable& v : p.l.samplers) {
        const GLenum target = target_of(v.type.sampler);
        const int slot = target_slot(target), count = v.type.dims.empty() ? 1 : v.type.dims[0];
        const bool compares = v.type.sampler.size() > 6 && v.type.sampler.compare(v.type.sampler.size() - 6, 6, "Shadow") == 0;
        for (int k = 0; k < count && v.location + k < 16; ++k) {
            const int unit = p.units[v.location + k];
            if (unit < 0 || unit >= 32) continue;
            const Unit& u = c.units[unit];
            if (!u.t[slot]) continue;
            if (memcmp(u.t[slot]->swizzle, kStraight, sizeof kStraight)) {
                swizzled = true;
                for (int i = 0; i < 4; ++i) {
                    const GLenum e = u.t[slot]->swizzle[i];
                    values->swizzles[v.location + k][i] = e == GL_ZERO ? 4 : e == GL_ONE ? 5 : e - GL_RED;
                }
            }
            views[v.location + k] = u.t[slot]->view(d);
            const Sampling& s = u.sampler ? *u.sampler : u.t[slot]->s;
            samplers[v.location + k] = sampler(d, s, compares, target == GL_TEXTURE_RECTANGLE);
            if (p.l.point_sampling && u.t[slot]->f && u.t[slot]->f->whole()) {
                auto& a = values->points[v.location + k];
                a.modes = address_mode(s.wrap[0]) | (address_mode(s.wrap[1]) << 4);
                if (target != GL_TEXTURE_RECTANGLE && s.min == GL_NEAREST_MIPMAP_NEAREST) {
                    a.bias = s.bias, a.lo = s.min_lod, a.hi = s.max_lod;
                }
                const GLenum base = u.t[slot]->f->base;
                a.border[0] = s.integer_border[0];
                a.border[1] = base == GL_RED_INTEGER ? 0 : s.integer_border[1];
                a.border[2] = base == GL_RED_INTEGER || base == GL_RG_INTEGER ? 0 : s.integer_border[2];
                a.border[3] = base == GL_RGBA_INTEGER ? s.integer_border[3] : 1;
            }
        }
    }
    // Linkage assigns common registers across stages. Set only the runs
    // declared by this stage, including null views. A window cannot alias
    // a GL texture. With an FBO the runtime can reject a conflicting SRV
    // without retaining the view, so always bind those runs again.
    auto bind = [&](glsl::Stage stage, auto resources, auto sampling) {
        unsigned slots = p.l.sampler_slots[int(stage)];
        while (slots) {
            const UINT first = std::countr_zero(slots);
            const UINT count = std::countr_one(slots >> first);
            if (c.draw_to || bound_draw.textures[int(stage)].changed(first, count, views + first))
                (x.*resources)(first, count, views + first);
            if (bound_draw.samplers[int(stage)].changed(first, count, samplers + first))
                (x.*sampling)(first, count, samplers + first);
            slots &= ~(((1u << count) - 1) << first);
        }
    };
    bind(glsl::Stage::Vertex, &ID3D11DeviceContext::VSSetShaderResources, &ID3D11DeviceContext::VSSetSamplers);
    bind(glsl::Stage::Geometry, &ID3D11DeviceContext::GSSetShaderResources, &ID3D11DeviceContext::GSSetSamplers);
    bind(glsl::Stage::Fragment, &ID3D11DeviceContext::PSSetShaderResources, &ID3D11DeviceContext::PSSetSamplers);
    return swizzled;
}

}  // namespace

struct Indirect {
    const u_char* commands;
    size_t stride;
    GLsizei count;
    unsigned size;

    // GL buffers are backed by a host mirror, including transform
    // feedback output after EndTransformFeedback. No GPU mapping here.
    struct Command { GLuint count, instances, first, fourth, fifth; };
    Command at(GLsizei draw) const {
        Command cmd{};
        memcpy(&cmd, commands + size_t(draw) * stride, size ? 20 : 16);
        return cmd;
    }
};

// Share state setup within an indirect batch if the complete input can go
// straight to the GPU. Conversion, rewritten indices and stream output all
// need the ordinary per-draw handling.
static void issue_draw(const Draw& w, const Indirect* batch, GLsizei& next) {
    NEED(c);
    if (c->old.building) return c->fail(GL_INVALID_OPERATION);
    if (w.mode > GL_TRIANGLE_STRIP_ADJACENCY || (c->core && w.mode >= GL_QUADS && w.mode <= GL_POLYGON))
        return c->fail(GL_INVALID_ENUM);
    if (w.count > 0 && w.first > INT_MAX - w.count) return c->fail(GL_INVALID_OPERATION);
    if (w.count < 0 || w.instances < 0) return c->fail(GL_INVALID_VALUE);
    if (!w.count || !w.instances) return;
    if (c->old.render != GL_RENDER) return old_select(*c, w);
    if (c->enabled(GL_CULL_FACE) && c->cull == GL_FRONT_AND_BACK && w.mode >= GL_TRIANGLES) return;
    Device& d = *Device::get();
    Lock l(d);
    struct Own {  // without a program there is one for the state
        Context& c;
        bool own = !c.program;
        ~Own() { if (own) c.program.reset(); }
    } own{*c};
    if (own.own) c->program = old_program(*c);
    if (!c->program) return c->fail(GL_INVALID_OPERATION);
    old_uniforms(*c, *c->program);
    const Targets targets = drawn_on(*c, d);
    if (!targets.count && !targets.depth && !c->feedback.on) return;

    // Indices, as numbers of 32 bits: only where Direct3D cannot take what is there.
    const Buffer* elements = c->array->elements.get();
    const int size = w.type == GL_UNSIGNED_BYTE ? 1 : w.type == GL_UNSIGNED_SHORT ? 2 : 4;
    const u_char* from = nullptr;
    if (w.type) {
        const size_t offset = reinterpret_cast<size_t>(w.at);
        const size_t limit = elements ? elements->data.size() : SIZE_MAX;
        if ((elements && elements->mapped) || offset > limit || size_t(w.count) > (limit - offset) / size)
            return c->fail(GL_INVALID_OPERATION);
        from = elements ? elements->data.data() + offset : static_cast<const u_char*>(w.at);
        if (!from) return;
    }
    const bool restarts = w.type && (c->enabled(GL_PRIMITIVE_RESTART) || c->enabled(GL_PRIMITIVE_RESTART_FIXED_INDEX));
    const u_int all_ones = size == 1 ? 0xFF : size == 2 ? 0xFFFF : ~0u;
    const u_int restart = c->enabled(GL_PRIMITIVE_RESTART_FIXED_INDEX) ? all_ones : c->restart;
    auto index = [&](size_t i) -> u_int { return !from ? u_int(i) : size == 1 ? from[i] : size == 2 ? read<u_short>(from + i * 2) : read<u_int>(from + i * 4); };

    D3D11_PRIMITIVE_TOPOLOGY how;
    bool strip = false, build = false;
    switch (w.mode) {
    case GL_POINTS: how = D3D11_PRIMITIVE_TOPOLOGY_POINTLIST; break;
    case GL_LINES: how = D3D11_PRIMITIVE_TOPOLOGY_LINELIST; break;
    case GL_LINE_STRIP: how = D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP, strip = true; break;
    case GL_LINE_LOOP: how = D3D11_PRIMITIVE_TOPOLOGY_LINELIST, build = true; break;
    case GL_TRIANGLES: how = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
    case GL_QUAD_STRIP: case GL_TRIANGLE_STRIP: how = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, strip = true; break;
    case GL_TRIANGLE_FAN: case GL_POLYGON: case GL_QUADS: how = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, build = true; break;
    case GL_LINES_ADJACENCY: how = D3D11_PRIMITIVE_TOPOLOGY_LINELIST_ADJ; break;
    case GL_LINE_STRIP_ADJACENCY: how = D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ, strip = true; break;
    case GL_TRIANGLES_ADJACENCY: how = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ; break;
    case GL_TRIANGLE_STRIP_ADJACENCY: how = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ, strip = true; break;
    default: return c->fail(GL_INVALID_ENUM);
    }
    const bool lines = w.mode == GL_LINES || w.mode == GL_LINE_STRIP || w.mode == GL_LINE_LOOP, geometry = !c->program->l.geometry.empty();
    const bool triangles = w.mode == GL_TRIANGLES || w.mode == GL_TRIANGLE_STRIP || w.mode == GL_TRIANGLE_FAN;
    if (geometry) {
        const int corners = c->program->l.corners;
        if (corners != (w.mode == GL_POINTS ? 1 : lines ? 2 : triangles ? 3 : w.mode == GL_LINES_ADJACENCY || w.mode == GL_LINE_STRIP_ADJACENCY ? 4 : w.mode == GL_TRIANGLES_ADJACENCY || w.mode == GL_TRIANGLE_STRIP_ADJACENCY ? 6 : 0))
            return c->fail(GL_INVALID_OPERATION);
    }
    Program& p = *c->program;
    Widen widen = kNothing;  // pixels that Direct3D would leave out
    const bool own_size = c->enabled(GL_PROGRAM_POINT_SIZE) && p.l.sized;
    if (!geometry && !c->feedback.on) widen = w.mode == GL_POINTS && (own_size || c->point_size > 1) ? kPoints : lines && c->line_width >= 1.5f ? kLines : kNothing;
    Values values;
    values.first_vertex = 0;
    if (p.l.point_sampling) memset(values.points, 0, sizeof values.points);
    values.size = widen == kPoints ? own_size ? 0 : c->point_size : roundf(c->line_width);
    for (int i = 0; i < 2; ++i) values.window[i] = float(std::max(c->viewport[2 + i], 1));
    for (int i = 0; i < 8; ++i) values.clip[i] = c->on.clip[i];
    state(*c, d, targets, widen != kNothing);
    ID3D11DeviceContext& x = *d.context.get();
    const bool swizzled = pictures(*c, d, &values);
    const Program::Shaders* shaders = shaders_of(d, p, swizzled);
    if (!shaders) return say("[pntgl] a program with turned textures: %s", p.log.c_str()), c->fail(GL_INVALID_OPERATION);

    std::vector<u_int> list;
    // GL polygons always use the first corner. We advertise a fixed last
    // corner for quads: each of their two triangles needs that same corner.
    const bool flat = p.flat || shaders->flat;
    const bool quad = w.mode == GL_QUADS || w.mode == GL_QUAD_STRIP;
    const bool last = flat && (quad || c->provoking == GL_LAST_VERTEX_CONVENTION) &&
        (geometry || (w.mode != GL_POINTS && w.mode != GL_POLYGON));
    const bool native_last = last && d.raster_control && !quad;
    // With no negotiated extension, rotate complete primitives only. Never
    // reorder geometry shader inputs or transform feedback output records.
    const bool turn = last && !native_last && !geometry && !c->feedback.on;
    if (turn) {
        build = true;
        strip = false;
        how = lines || w.mode == GL_LINES_ADJACENCY || w.mode == GL_LINE_STRIP_ADJACENCY
            ? D3D11_PRIMITIVE_TOPOLOGY_LINELIST : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    }
    if (build) {
        // A fan needs at most three indices per vertex. Avoid growing the
        // temporary list repeatedly for short primitives.
        if (w.count <= 32) list.reserve(3 * w.count);
        for (int i = 0; i < w.count;) {  // each part up to a restart
            int end = i;
            while (end < w.count && !(restarts && index(end) == restart)) ++end;
            const int n = end - i;
            auto add = [&](int a) { list.push_back(index(i + a)); };
            auto three = [&](int a, int b, int l) { turn ? (add(l), add(a), add(b)) : (add(a), add(b), add(l)); };
            if (turn && w.mode == GL_LINES) for (int k = 0; k + 1 < n; k += 2) add(k + 1), add(k);
            else if (turn && w.mode == GL_LINE_STRIP) for (int k = 0; k + 1 < n; ++k) add(k + 1), add(k);
            else if (turn && (w.mode == GL_LINES_ADJACENCY || w.mode == GL_LINE_STRIP_ADJACENCY))
                for (int k = 0; k <= n - 4; k += w.mode == GL_LINES_ADJACENCY ? 4 : 1) add(k + 2), add(k + 1);
            else if (turn && w.mode == GL_TRIANGLES_ADJACENCY)
                for (int k = 0; k <= n - 6; k += 6) three(k, k + 2, k + 4);
            else if (turn && w.mode == GL_TRIANGLE_STRIP_ADJACENCY)
                for (int k = 0; k <= n - 6; k += 2) k & 2 ? three(k + 2, k, k + 4) : three(k, k + 2, k + 4);
            else if (turn && w.mode == GL_TRIANGLES) for (int k = 0; k + 2 < n; k += 3) three(k, k + 1, k + 2);
            else if (turn && w.mode == GL_TRIANGLE_STRIP) for (int k = 0; k + 2 < n; ++k) k % 2 ? three(k + 1, k, k + 2) : three(k, k + 1, k + 2);
            else if (turn && w.mode == GL_QUAD_STRIP) for (int k = 0; k + 3 < n; k += 2) three(k, k + 1, k + 3), three(k + 2, k, k + 3);
            else if (turn && w.mode == GL_TRIANGLE_FAN) for (int k = 1; k + 1 < n; ++k) three(0, k, k + 1);
            else if (flat && !last && w.mode == GL_TRIANGLE_FAN && !geometry && !c->feedback.on)
                for (int k = 1; k + 1 < n; ++k) three(k, k + 1, 0);  // first rim vertex, not the center
            else if (turn && w.mode == GL_QUADS) for (int q = 0; q + 3 < n; q += 4) three(q, q + 1, q + 3), three(q + 1, q + 2, q + 3);
            else if (turn) for (int k = 0; n > 1 && k < n; ++k) add((k + 1) % n), add(k);
            else if (w.mode == GL_QUADS) for (int q = 0; q + 3 < n; q += 4) add(q), add(q + 1), add(q + 2), add(q), add(q + 2), add(q + 3);
            else if (w.mode == GL_LINE_LOOP) { for (int k = 0; n > 1 && k < n; ++k) add(k), add((k + 1) % n); }
            else for (int k = 1; k + 1 < n; ++k) add(0), add(k), add(k + 1);
            i = end + 1;
        }
        if (list.empty()) return;
    } else if (from) {
        // For Direct3D the highest number of 16 or 32 bits always is a restart in a strip.
        bool rewrite = size == 1 || !elements || reinterpret_cast<size_t>(w.at) % size;
        if (!rewrite && strip && !restarts && size == 2)
            for (int i = 0; i < w.count && !rewrite; ++i) rewrite = index(i) == 0xFFFF;
        const unsigned group = w.mode == GL_POINTS ? 1 : w.mode == GL_TRIANGLES ? 3 :
            w.mode == GL_LINES_ADJACENCY ? 4 : w.mode == GL_TRIANGLES_ADJACENCY ? 6 : 2;
        if (!rewrite && restarts && (!strip || restart != all_ones || w.mode == GL_QUAD_STRIP)) {
            // Applications may leave restart enabled for every draw. A complete
            // list without a marker can use the original index buffer. Scan
            // just this command's validated range in the current CPU mirror.
            // Keep restarts set: later indirect commands need their own scan.
            rewrite = strip || w.count % group || elements->data.size() > UINT_MAX - 3u;
            if (!rewrite && restart <= all_ones) {
                for (int i = 0; i < w.count; ++i)
                    if (index(i) == restart) { rewrite = true; break; }
            }
            // The original EBO can be much larger than this draw. If its
            // upload fails, retain the existing per-draw conversion.
            if (!rewrite && !c->array->elements->on_gpu(d)) rewrite = true;
        }
        if (rewrite) {
            list.reserve(w.count);
            if (!restarts) {
                for (int i = 0; i < w.count; ++i) list.push_back(index(i));
            } else if (strip && w.mode != GL_QUAD_STRIP) {
                for (int i = 0; i < w.count; ++i) {
                    const u_int v = index(i);
                    list.push_back(v == restart ? ~0u : v);
                }
            } else {
                // Restart ends a sequence before the base vertex is added.
                // Drop its incomplete tail so it cannot join the next one.
                // A quad strip needs two pairs, then one pair per quad.
                size_t begin = 0;
                for (int i = 0;; ++i) {
                    if (i < w.count) {
                        const u_int v = index(i);
                        if (v != restart) {
                            list.push_back(v);
                            continue;
                        }
                    }
                    const size_t n = list.size() - begin;
                    const size_t complete = strip && n < 4 ? 0 : n - n % group;
                    list.resize(begin + complete);
                    if (i == w.count) break;
                    if (strip && complete) list.push_back(~0u);
                    begin = list.size();
                }
                if (list.empty()) return;
            }
        }
    }
    // Which vertices, for arrays that have to be copied.
    int low = w.first, high = w.first + w.count - 1;
    bool copied = false;
    UINT packed_mask = 0;
    for (const glsl::Variable& v : c->program->l.attributes) {
        if (v.type.cols > 1 || !v.type.dims.empty()) copied = true;
        const int location = std::clamp(v.location, 0, 15);
        const Attribute& a = c->array->a[location];
        if ((c->program->l.snorm_inputs & (1u << location)) && a.on && a.buffer && a.size == 4 &&
            a.type == GL_INT_2_10_10_10_REV && a.normalized && !a.integer && a.stride <= 2048 &&
            !(a.stride % 4) && !(reinterpret_cast<size_t>(a.pointer) % 4)) {
            packed_mask |= 1u << location;
            continue;
        }
        copied = copied || (a.on && (!a.buffer || format_of(a) == DXGI_FORMAT_UNKNOWN || a.stride % 4 || reinterpret_cast<size_t>(a.pointer) % 4 || a.stride > 2048 ||
                                     a.integer != (v.type.base != glsl::Base::Float) || v.type.cols > 1));
    }
    if (p.l.vertex_id) values.first_vertex = w.type ? w.base : build ? 0 : w.first;
    const auto* packed = packed_mask ? packed_input(d, p, swizzled, packed_mask) : nullptr;
    if (packed_mask && !packed) copied = true;
    if (from && copied) {
        low = INT_MAX, high = 0;
        for (int i = 0; i < w.count; ++i)
            if (const u_int v = index(i); !(restarts && v == restart)) {
                const long long vertex = static_cast<long long>(v) + w.base;
                if (vertex < 0 || vertex >= INT_MAX) return c->fail(GL_INVALID_OPERATION);
                low = std::min(low, int(vertex)), high = std::max(high, int(vertex));
            }
        if (low > high) return;
    }

    if (native_last != d.provoking_last) d.provoking(native_last);
    const bool captures = c->feedback.on && c->feedback.program == c->program;
    auto* vs = packed ? packed->shader.get() : shaders->vertex.get();
    auto* gs = captures ? capturing(d, p, swizzled) : widen != kNothing ? widening(d, p, widen) : shaders->geometry.get();
    if (bound_draw.vertex.changed(vs)) x.VSSetShader(vs, nullptr, 0);
    if (bound_draw.geometry.changed(gs)) x.GSSetShader(gs, nullptr, 0);
    if (bound_draw.pixel.changed(shaders->fragment.get())) x.PSSetShader(shaders->fragment.get(), nullptr, 0);
    if (bound_draw.topology.changed(how)) x.IASetPrimitiveTopology(how);
    constants(*c, d, values);
    if (!input(*c, d, w, low, high, packed, copied)) return;
    if (batch && !build && !copied && list.empty() && !restarts && !strip &&
        !c->feedback.on && c->program && w.mode <= GL_TRIANGLES) {
        // The command mirror supplies counts and indices. Pass firstInstance
        // to the normal D3D11 draw so divisors and gl_InstanceID keep their
        // different origins. No vertex expansion or argument upload is needed.
        if (from) x.IASetIndexBuffer(c->array->elements->on_gpu(d),
                                     size == 2 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT, 0);
        for (GLsizei i = next - 1; i < batch->count; ++i) {
            const auto cmd = batch->at(i);
            if (!cmd.count || !cmd.instances) continue;
            const GLint first = GLint(from ? cmd.fourth : cmd.first);
            auto& [driver_constants, driver_values] = drivers[p.l.point_sampling];
            if (p.l.vertex_id && driver_values.first_vertex != first) {
                driver_values.first_vertex = first;
                x.UpdateSubresource(driver_constants.get(), 0, nullptr, &driver_values, 0, 0);
            }
            if (from) x.DrawIndexedInstanced(cmd.count, cmd.instances, cmd.first, first, cmd.fifth);
            else x.DrawInstanced(cmd.count, cmd.instances, cmd.first, cmd.fourth);
        }
        next = batch->count;
        return;
    }
    // Converted attributes are packed starting at the requested base.
    const UINT first_instance = copied ? 0u : w.base_instance;
    if (captures && !begin_capture(*c, d)) return c->fail(GL_INVALID_OPERATION);
    struct Captured { ID3D11DeviceContext& x; bool on; ~Captured() { if (on) x.SOSetTargets(0, nullptr, nullptr); } } captured{x, captures};
    if (!list.empty()) {
        const int at = indices.upload(d, list);
        if (at < 0) return c->fail(GL_OUT_OF_MEMORY);
        x.IASetIndexBuffer(indices.buffer.get(), DXGI_FORMAT_R32_UINT, at);
        x.DrawIndexedInstanced(UINT(list.size()), w.instances, 0, build && !from ? w.first : w.base, first_instance);
    } else if (from) {
        x.IASetIndexBuffer(c->array->elements->on_gpu(d), size == 2 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT, UINT(reinterpret_cast<size_t>(w.at)));
        x.DrawIndexedInstanced(w.count, w.instances, 0, w.base, first_instance);
    } else x.DrawInstanced(w.count, w.instances, w.first, first_instance);
}

void draw(const Draw& w) {
    GLsizei next = 0;
    issue_draw(w, nullptr, next);
}

namespace {

bool good(GLenum type) {
    if (type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_SHORT || type == GL_UNSIGNED_INT) return true;
    if (Context* c = current()) c->fail(GL_INVALID_ENUM);
    return false;
}
void APIENTRY DrawArraysInstancedBaseInstance(GLenum mode, GLint first, GLsizei count, GLsizei instances, GLuint base) {
    draw({mode, first, count, 0, instances, nullptr, 0, base});
}
void APIENTRY DrawElementsInstancedBaseVertexBaseInstance(GLenum mode, GLsizei count, GLenum type, const void* indices,
                                                        GLsizei instances, GLint vertex, GLuint base) {
    if (good(type)) draw({mode, 0, count, vertex, instances, indices, type, base});
}
void APIENTRY DrawElementsInstancedBaseInstance(GLenum mode, GLsizei count, GLenum type, const void* indices,
                                              GLsizei instances, GLuint base) {
    DrawElementsInstancedBaseVertexBaseInstance(mode, count, type, indices, instances, 0, base);
}

void indirect(GLenum mode, GLenum type, const void* commands, GLsizei count, GLsizei stride) {
    NEED(c);
    if (mode > GL_TRIANGLE_STRIP_ADJACENCY || (c->core && mode >= GL_QUADS && mode <= GL_POLYGON))
        return c->fail(GL_INVALID_ENUM);
    if (count < 0 || stride < 0 || stride % 4) return c->fail(GL_INVALID_VALUE);
    if (c->old.building) return c->fail(GL_INVALID_OPERATION);
    const auto* elements = c->array->elements.get();
    if (type && (!elements || elements->mapped)) return c->fail(GL_INVALID_OPERATION);
    for (const auto& a : c->array->a)
        if (a.on && a.buffer && a.buffer->mapped) return c->fail(GL_INVALID_OPERATION);
    const auto* buffer = c->bound[GL_DRAW_INDIRECT_BUFFER].get();
    if ((!buffer && c->core) || (buffer && buffer->mapped)) return c->fail(GL_INVALID_OPERATION);
    if (!count) return;
    const unsigned size = !type ? 0 : type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : 4;
    const unsigned bytes = type ? 20 : 16;
    const size_t step = stride ? unsigned(stride) : bytes;
    const size_t offset = reinterpret_cast<size_t>(commands);
    const unsigned long long needed = (count - 1ull) * step + bytes;
    if (buffer) {
        if (offset % 4 || offset > buffer->data.size() || needed > buffer->data.size() - offset)
            return c->fail(GL_INVALID_OPERATION);
    } else if (!commands || needed > SIZE_MAX - offset) return c->fail(GL_INVALID_OPERATION);
    const Indirect batch{buffer ? buffer->data.data() + offset : static_cast<const u_char*>(commands),
                         step, count, size};
    // Check the entire sequence before submitting a partial batch, including
    // index ranges that the direct backend would otherwise truncate on x86.
    for (GLsizei i = 0; i < count; ++i) {
        const auto cmd = batch.at(i);
        if (!cmd.count || !cmd.instances) continue;
        if (cmd.count > INT_MAX || cmd.instances > INT_MAX ||
            (type ? (cmd.first + 0ull + cmd.count) * size > elements->data.size()
                  : cmd.first + 0ull + cmd.count > INT_MAX))
            return c->fail(GL_INVALID_OPERATION);
    }
    for (GLsizei next = 0; next < count;) {
        const auto cmd = batch.at(next++);
        if (!cmd.count || !cmd.instances) continue;
        const void* at = type ? reinterpret_cast<const void*>(size_t(cmd.first) * size) : nullptr;
        const Draw w{mode, type ? 0 : int(cmd.first), int(cmd.count), type ? int(cmd.fourth) : 0,
                     int(cmd.instances), at, type, type ? cmd.fifth : cmd.fourth};
        issue_draw(w, &batch, next);
    }
}

void APIENTRY DrawArraysIndirect(GLenum mode, const void* commands) { indirect(mode, 0, commands, 1, 0); }
void APIENTRY DrawElementsIndirect(GLenum mode, GLenum type, const void* commands) {
    if (good(type)) indirect(mode, type, commands, 1, 0);
}
void APIENTRY MultiDrawArraysIndirect(GLenum mode, const void* commands, GLsizei count, GLsizei stride) {
    indirect(mode, 0, commands, count, stride);
}
void APIENTRY MultiDrawElementsIndirect(GLenum mode, GLenum type, const void* commands, GLsizei count, GLsizei stride) {
    if (good(type)) indirect(mode, type, commands, count, stride);
}

void APIENTRY DrawArraysInstanced(GLenum mode, GLint first, GLsizei n, GLsizei instances) { draw({mode, first, n, 0, instances}); }
void APIENTRY DrawArrays(GLenum mode, GLint first, GLsizei n) { DrawArraysInstanced(mode, first, n, 1); }
void APIENTRY DrawElementsInstancedBaseVertex(GLenum mode, GLsizei n, GLenum type, const void* at, GLsizei instances, GLint base) { if (good(type)) draw({mode, 0, n, base, instances, at, type}); }
void APIENTRY DrawElementsInstanced(GLenum mode, GLsizei n, GLenum type, const void* at, GLsizei instances) { DrawElementsInstancedBaseVertex(mode, n, type, at, instances, 0); }
void APIENTRY DrawElementsBaseVertex(GLenum mode, GLsizei n, GLenum type, const void* at, GLint base) { DrawElementsInstancedBaseVertex(mode, n, type, at, 1, base); }
void APIENTRY DrawElements(GLenum mode, GLsizei n, GLenum type, const void* at) { DrawElementsInstancedBaseVertex(mode, n, type, at, 1, 0); }
void APIENTRY DrawRangeElements(GLenum mode, GLuint, GLuint, GLsizei n, GLenum type, const void* at) { DrawElements(mode, n, type, at); }
void APIENTRY DrawRangeElementsBaseVertex(GLenum mode, GLuint, GLuint, GLsizei n, GLenum type, const void* at, GLint base) { DrawElementsBaseVertex(mode, n, type, at, base); }
void APIENTRY MultiDrawArrays(GLenum mode, const GLint* first, const GLsizei* n, GLsizei draws) { for (GLsizei i = 0; i < draws; ++i) DrawArrays(mode, first[i], n[i]); }
void APIENTRY MultiDrawElements(GLenum mode, const GLsizei* n, GLenum type, const void* const* at, GLsizei draws) { for (GLsizei i = 0; i < draws; ++i) DrawElements(mode, n[i], type, at[i]); }
void APIENTRY MultiDrawElementsBaseVertex(GLenum mode, const GLsizei* n, GLenum type, const void* const* at, GLsizei draws, const GLint* base) {
    for (GLsizei i = 0; i < draws; ++i) DrawElementsBaseVertex(mode, n[i], type, at[i], base[i]);
}

}  // namespace

void forget(Device& d) { d.last = nullptr; }

// D3D11 clears cannot preserve selected color channels or stencil bits,
// ClearDepthStencilView cannot be clipped, and clearing through a
// float cannot preserve every integer. Only those cases draw.
bool draw_clear(Context& c, Device& d, const D3D11_RECT& area, const PartialClear& clear) {
    ID3D11DeviceContext& x = *d.context.get();
    ID3D11PixelShader* pixel = nullptr;
    if (clear.color) {
        auto& p = d.clear_shader[clear.type == GL_INT ? 1 : clear.type == GL_UNSIGNED_INT ? 2 : 0];
        if (!p) {
            const std::string type = clear.type == GL_INT ? "int4" : clear.type == GL_UNSIGNED_INT ? "uint4" : "float4";
            const std::string source = "cbuffer Data : register(b0) { " + type + " value; } " + type + " fill() : SV_Target { return value; }";
            std::string errors;
            const auto code = compile(source, "fill", "ps_4_0", &errors);
            if (!code || FAILED(d.device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, p.put()))) return false;
        }
        pixel = p.get();
        if (!d.clear_value) {
            const D3D11_BUFFER_DESC desc{16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
            if (FAILED(d.device->CreateBuffer(&desc, nullptr, d.clear_value.put()))) return false;
        }
    }

    D3D11_BLEND_DESC b{};
    b.RenderTarget[0].RenderTargetWriteMask = clear.channels;
    auto* blend = blends.get(b, [&](auto* p, auto** o) { d.device->CreateBlendState(p, o); });
    D3D11_DEPTH_STENCIL_DESC z{};
    z.DepthEnable = clear.write_z;
    z.DepthWriteMask = clear.write_z ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    z.DepthFunc = D3D11_COMPARISON_ALWAYS;
    z.StencilEnable = clear.write_stencil != 0;
    z.StencilReadMask = 255, z.StencilWriteMask = clear.write_stencil;
    z.FrontFace = z.BackFace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_REPLACE, D3D11_COMPARISON_ALWAYS};
    auto* depth = depths.get(z, [&](auto* p, auto** o) { d.device->CreateDepthStencilState(p, o); });
    D3D11_RASTERIZER_DESC r{};
    r.FillMode = D3D11_FILL_SOLID, r.CullMode = D3D11_CULL_NONE, r.ScissorEnable = r.MultisampleEnable = TRUE;
    auto* raster = rasters.get(r, [&](auto* p, auto** o) { d.device->CreateRasterizerState(p, o); });
    if (!blend || !depth || !raster) return false;

    // The helper triangle is not part of a guest's primitive or sample count.
    // Keep the parts on the GPU until the guest requests the query result.
    std::vector<std::pair<Query*, Com<ID3D11Query>>> resume;
    for (auto [target, name] : c.asking) {
        if (!name || target == GL_TIME_ELAPSED || target == GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN) continue;
        auto it = c.queries.find(name);
        if (it == c.queries.end() || !it->second->active) continue;
        auto& q = *it->second;
        D3D11_QUERY_DESC desc{};
        q.first->GetDesc(&desc);
        auto& next = resume.emplace_back(&q, Com<ID3D11Query>{});
        if (FAILED(d.device->CreateQuery(&desc, next.second.put()))) return false;
    }

    if (clear.color) {
        ID3D11Buffer* value = d.clear_value.get();
        x.UpdateSubresource(value, 0, nullptr, clear.value, 0, 0);
        x.PSSetConstantBuffers(0, 1, &value);
    }
    x.OMSetBlendState(blend, nullptr, ~0u);
    x.OMSetDepthStencilState(depth, clear.stencil);
    x.RSSetState(raster);
    // The existing full-screen triangle has z=0. Map it to the clear depth.
    const D3D11_VIEWPORT port{0, 0, float(area.right), float(area.bottom), clear.z, 1};
    x.RSSetViewports(1, &port);
    x.RSSetScissorRects(1, &area);
    x.IASetInputLayout(nullptr);
    x.IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    x.VSSetShader(d.over_all.get(), nullptr, 0);
    x.GSSetShader(nullptr, nullptr, 0);
    x.PSSetShader(pixel, nullptr, 0);
    for (auto& [q, next] : resume) {
        x.End(q->first.get());
        q->earlier.push_back(std::move(q->first));
        q->first = std::move(next);
    }
    auto draw = [&](ID3D11RenderTargetView* color, ID3D11DepthStencilView* depth) {
        x.OMSetRenderTargets(color ? 1 : 0, color ? &color : nullptr, depth);
        x.Draw(3, 0);
    };
    bool ok = true;
    // Clear affects every layer. A triangle without a geometry shader
    // writes only layer zero of its view, so use the cached slice views.
    if (const auto* a = clear.attachment; a && a->layer < 0) {
        auto& t = *a->t;
        const int layers = t.target == GL_TEXTURE_3D ? t.depth(a->level) : t.layers();
        const bool srgb = c.enabled(GL_FRAMEBUFFER_SRGB);
        for (int i = 0; i < layers; ++i) {
            auto* color = clear.color ? t.draw_on(d, a->level, i, srgb) : nullptr;
            auto* depth_view = clear.depth ? t.depth_of(d, a->level, i) : nullptr;
            if (!color && !depth_view) { ok = false; break; }
            draw(color, depth_view);
        }
    } else draw(clear.color, clear.depth);
    for (auto& [q, next] : resume) x.Begin(q->first.get());
    forget(d);
    return ok;
}

// In a list the arrays are kept as they are now.
std::shared_ptr<VertexArray> kept(const VertexArray& a, int low, int high) {
    auto k = std::make_shared<VertexArray>(a);
    k->elements.reset();
    for (Attribute& t : k->a) {
        if (!t.on || (!t.buffer && !t.pointer)) { t.on = false; continue; }
        const size_t size = size_t(bytes_of(t)), stride = t.stride ? size_t(t.stride) : size, step = (size + 3) & ~size_t(3), have = t.buffer ? t.buffer->data.size() : ~size_t(0) >> 1;
        auto b = std::make_shared<Buffer>();
        b->data.resize(size_t(high + 1) * step);
        const u_char* from = t.buffer ? t.buffer->data.data() + reinterpret_cast<size_t>(t.pointer) : t.pointer;
        for (size_t i = size_t(low); i <= size_t(high); ++i)
            if (!t.buffer || reinterpret_cast<size_t>(t.pointer) + i * stride + size <= have) memcpy(b->data.data() + i * step, from + i * stride, size);
        t.buffer = b, t.pointer = nullptr, t.stride = int(step);
    }
    return k;
}
bool listed(Draw w) {
    NEED(c) true;
    if (!c->old.list) return false;
    int low = w.first, high = w.first + w.count - 1;
    auto indices = std::make_shared<std::vector<u_int>>();
    if (w.type) {
        const u_char* from = c->array->elements ? c->array->elements->data.data() + reinterpret_cast<size_t>(w.at) : static_cast<const u_char*>(w.at);
        low = INT_MAX, high = 0;
        for (int i = 0; i < w.count; ++i) {
            const u_int v = w.type == GL_UNSIGNED_BYTE ? from[i] : w.type == GL_UNSIGNED_SHORT ? read<u_short>(from + i * 2) : read<u_int>(from + i * 4);
            indices->push_back(v), low = std::min(low, int(v) + w.base), high = std::max(high, int(v) + w.base);
        }
    }
    if (w.count <= 0 || low < 0 || low > high) return true;
    const auto arrays = kept(*c->array, low, high);
    auto run = [=]() mutable {
        NEED(c);
        const auto before = std::exchange(c->array, arrays);
        if (w.type) w.at = indices->data(), w.type = GL_UNSIGNED_INT;
        draw(w);
        c->array = before;
    };
    c->old.list->commands.push_back(run), c->old.list->open.reset();
    if (c->old.also_run) run();
    return true;
}
void APIENTRY ListedDrawArrays(GLenum mode, GLint first, GLsizei n) { if (!listed({mode, first, n})) DrawArrays(mode, first, n); }
void APIENTRY ListedDrawElements(GLenum mode, GLsizei n, GLenum type, const void* at) { if (good(type) && !listed({mode, 0, n, 0, 1, at, type})) DrawElements(mode, n, type, at); }

const Entry draw_functions[] = {
#define F(name) {"gl" #name, reinterpret_cast<PROC>(name)}
    {"glDrawArrays", reinterpret_cast<PROC>(ListedDrawArrays)}, {"glDrawElements", reinterpret_cast<PROC>(ListedDrawElements)},
    F(DrawArraysInstancedBaseInstance), F(DrawElementsInstancedBaseInstance), F(DrawElementsInstancedBaseVertexBaseInstance),
    F(DrawArraysIndirect), F(DrawElementsIndirect), F(MultiDrawArraysIndirect), F(MultiDrawElementsIndirect),
    F(DrawArraysInstanced), F(DrawElementsInstanced), F(DrawElementsBaseVertex), F(DrawElementsInstancedBaseVertex), F(DrawRangeElements),
    F(DrawRangeElementsBaseVertex), F(MultiDrawArrays), F(MultiDrawElements), F(MultiDrawElementsBaseVertex),
#undef F
    {}};

}  // namespace gl
