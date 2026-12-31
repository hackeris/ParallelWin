// Check quad diagonals, winding, non-unit tessellation and per-control-point clip distances.
// Link d3d11 and d3dcompiler_47. Pass "warp" to use the software driver.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {
template <typename T> struct Com {
    T* ptr = nullptr;
    ~Com() {
        if (ptr) ptr->Release();
    }
    T* operator->() const { return ptr; }
};

bool check(HRESULT hr, const char* step) {
    if (hr == S_OK) return true;
    std::printf("D3D11_TESSELLATION_FAIL %s HRESULT=%08lx\n", step, static_cast<unsigned long>(hr));
    return false;
}

template <typename T> bool read(ID3D11DeviceContext* context, ID3D11Asynchronous* query, T& data) {
    const auto start = GetTickCount();
    HRESULT hr = S_FALSE;
    while ((hr = context->GetData(query, &data, sizeof(data), 0)) == S_FALSE) {
        if (GetTickCount() - start >= 10000) break;
        Sleep(1);
    }
    return check(hr, "GetData");
}

constexpr char source[] = R"HLSL(
struct V { float4 p : SV_Position; float value : TEXCOORD; float distance : SV_ClipDistance; };
struct P { float4 p : SV_Position; };
struct Edges { float outside[4] : SV_TessFactor; float inside[2] : SV_InsideTessFactor; };
cbuffer Options : register(b0) { uint force; float fixedDistance; float extra; float level; };

V vs(float2 pos : POSITION, float value : VALUE) {
    V o;
    o.p = float4(pos, 0, 1);
    o.value = value;
    o.distance = force ? fixedDistance : value;
    return o;
}

Edges edges() {
    Edges e;
    e.outside[0] = level + extra;
    e.outside[1] = e.outside[2] = e.outside[3] = level;
    e.inside[0] = e.inside[1] = level;
    return e;
}
#ifndef WINDING
#define WINDING "triangle_cw"
#endif
#ifndef SPACING
#define SPACING "integer"
#endif
[domain("quad")]
[partitioning(SPACING)]
[outputtopology(WINDING)]
[outputcontrolpoints(4)]
[patchconstantfunc("edges")]
V hs(InputPatch<V, 4> src, uint i : SV_OutputControlPointID) {
    V o = src[i];
    o.distance = o.value;
    return o;
}
[domain("quad")]
V ds(Edges e, float2 uv : SV_DomainLocation, const OutputPatch<V, 4> src) {
    V o;
    o.p = lerp(lerp(src[0].p, src[1].p, uv.x), lerp(src[2].p, src[3].p, uv.x), uv.y);
    o.value = lerp(lerp(src[0].value, src[1].value, uv.x), lerp(src[2].value, src[3].value, uv.x), uv.y);
    o.distance = lerp(lerp(src[0].distance, src[1].distance, uv.x), lerp(src[2].distance, src[3].distance, uv.x), uv.y);
    if (force) o.distance = fixedDistance;
    return o;
}
[maxvertexcount(3)]
void gs(triangle V src[3], inout TriangleStream<V> result) {
    [unroll] for (uint i=0; i<3; ++i) {
        V o=src[i];
        o.distance = o.value;
        result.Append(o);
    }
}
[maxvertexcount(3)]
void capture(triangle V src[3], inout TriangleStream<P> result) {
    [unroll] for (uint i=0; i<3; ++i) {
        P o;
        o.p = src[i].p;
        result.Append(o);
    }
}
float4 ps() : SV_Target { return float4(0,1,0,1); }
)HLSL";
struct Probe {
    Com<ID3D11Device> d;
    Com<ID3D11DeviceContext> c;
    Com<ID3D11Texture2D> color, staging;
    Com<ID3D11RenderTargetView> target;
    Com<ID3D11InputLayout> layout;
    Com<ID3D11Buffer> position, distances, vcb, tcb;
    Com<ID3D11VertexShader> vs;
    Com<ID3D11HullShader> hs, ccw, odd, even;
    Com<ID3D11GeometryShader> capture;
    Com<ID3D11Buffer> stream, readback;
    Com<ID3D11Query> stats;
    Com<ID3D11DomainShader> ds;
    Com<ID3D11GeometryShader> gs;
    Com<ID3D11PixelShader> ps;
    struct Ctrl {
        UINT force;
        float clip, extra, factor;
    };
    static constexpr UINT size = 64;
    UINT total = 0, misses = 0;
    bool init(bool warp) {
        const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
        if (!check(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                     &fl, 1, D3D11_SDK_VERSION, &d.ptr, nullptr, &c.ptr),
                   "device"))
            return false;
        auto compile = [&](const char* name, const char* profile, Com<ID3DBlob>& blob,
                           const char* winding = "\"triangle_cw\"", const char* spacing = "\"integer\"") {
            D3D_SHADER_MACRO macros[] = {{"WINDING", winding}, {"SPACING", spacing}, {nullptr, nullptr}};
            Com<ID3DBlob> log;
            const auto hr = D3DCompile(source, sizeof(source) - 1, nullptr, macros, nullptr, name, profile, 0, 0,
                                       &blob.ptr, &log.ptr);
            if (log.ptr) std::puts(static_cast<const char*>(log->GetBufferPointer()));
            return check(hr, name);
        };
        auto hull = [&](Com<ID3D11HullShader>& dst, const char* winding, const char* spacing) {
            Com<ID3DBlob> b;
            return compile("hs", "hs_5_0", b, winding, spacing) &&
                   check(d->CreateHullShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &dst.ptr), "hs");
        };
        if (!hull(hs, "\"triangle_cw\"", "\"integer\"") || !hull(ccw, "\"triangle_ccw\"", "\"integer\"") ||
            !hull(odd, "\"triangle_cw\"", "\"fractional_odd\"") ||
            !hull(even, "\"triangle_cw\"", "\"fractional_even\""))
            return false;
        Com<ID3DBlob> v, s, g, r, f;
        if (!compile("vs", "vs_5_0", v) || !compile("ds", "ds_5_0", s) || !compile("gs", "gs_5_0", g) ||
            !compile("capture", "gs_5_0", r) || !compile("ps", "ps_5_0", f))
            return false;
        const UINT stride = 16;
        const D3D11_SO_DECLARATION_ENTRY out{0, "SV_Position", 0, 0, 4, 0};
        if (!check(d->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs.ptr), "VS") ||
            !check(d->CreateDomainShader(s->GetBufferPointer(), s->GetBufferSize(), nullptr, &ds.ptr), "DS") ||
            !check(d->CreateGeometryShader(g->GetBufferPointer(), g->GetBufferSize(), nullptr, &gs.ptr), "GS") ||
            !check(d->CreateGeometryShaderWithStreamOutput(r->GetBufferPointer(), r->GetBufferSize(), &out, 1,
                                                           &stride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr,
                                                           &capture.ptr),
                   "capture") ||
            !check(d->CreatePixelShader(f->GetBufferPointer(), f->GetBufferSize(), nullptr, &ps.ptr), "PS"))
            return false;
        const D3D11_INPUT_ELEMENT_DESC fields[]{
            {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"VALUE", 0, DXGI_FORMAT_R32_FLOAT, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}};
        if (!check(d->CreateInputLayout(fields, 2, v->GetBufferPointer(), v->GetBufferSize(), &layout.ptr),
                   "layout"))
            return false;
        const float positions[4][2]{{-1, -1}, {-1, 1}, {1, -1}, {1, 1}};
        D3D11_SUBRESOURCE_DATA data{positions, 0, 0};
        D3D11_BUFFER_DESC bd{sizeof(positions), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
        if (!check(d->CreateBuffer(&bd, &data, &position.ptr), "position") ||
            !check(d->CreateBuffer(&bd, nullptr, &distances.ptr), "distances"))
            return false;
        bd = {sizeof(Ctrl), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        for (auto* ptr : {&vcb.ptr, &tcb.ptr})
            if (!check(d->CreateBuffer(&bd, nullptr, ptr), "cb")) return false;
        D3D11_TEXTURE2D_DESC td{
            size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET,
            0,    0};
        if (!check(d->CreateTexture2D(&td, nullptr, &color.ptr), "rt") ||
            !check(d->CreateRenderTargetView(color.ptr, nullptr, &target.ptr), "rtv"))
            return false;
        td.BindFlags = 0;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (!check(d->CreateTexture2D(&td, nullptr, &staging.ptr), "staging")) return false;
        D3D11_VIEWPORT vp{0, 0, float(size), float(size), 0, 1};
        c->RSSetViewports(1, &vp);
        c->IASetInputLayout(layout.ptr);
        const UINT strides[]{8, 8}, offsets[]{0, 0};
        ID3D11Buffer* bufs[]{position.ptr, distances.ptr};
        c->IASetVertexBuffers(0, 2, bufs, strides, offsets);
        c->VSSetConstantBuffers(0, 1, &vcb.ptr);
        c->HSSetConstantBuffers(0, 1, &tcb.ptr);
        c->DSSetConstantBuffers(0, 1, &tcb.ptr);
        bd = {1024, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0};
        if (!check(d->CreateBuffer(&bd, nullptr, &stream.ptr), "SO target")) return false;
        bd.Usage = D3D11_USAGE_STAGING;
        bd.BindFlags = 0;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (!check(d->CreateBuffer(&bd, nullptr, &readback.ptr), "SO readback")) return false;
        D3D11_QUERY_DESC q{D3D11_QUERY_SO_STATISTICS, 0};
        if (!check(d->CreateQuery(&q, &stats.ptr), "SO statistics")) return false;
        c->VSSetShader(vs.ptr, nullptr, 0);
        c->PSSetShader(ps.ptr, nullptr, 0);
        c->OMSetRenderTargets(1, &target.ptr, nullptr);
        return true;
    }
    bool diagonal(ID3D11HullShader* shader, float factor, float extra, UINT expected) {
        ++total;
        const float values[4][2]{{1, 0}, {1, 0}, {1, 0}, {1, 0}};
        const Ctrl control{0, 0, extra, factor};
        c->UpdateSubresource(vcb.ptr, 0, nullptr, &control, 0, 0);
        c->UpdateSubresource(tcb.ptr, 0, nullptr, &control, 0, 0);
        c->UpdateSubresource(distances.ptr, 0, nullptr, values, 0, 0);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
        c->HSSetShader(shader, nullptr, 0);
        c->DSSetShader(ds.ptr, nullptr, 0);
        c->GSSetShader(capture.ptr, nullptr, 0);
        const UINT zero = 0;
        c->SOSetTargets(1, &stream.ptr, &zero);
        c->Begin(stats.ptr);
        c->Draw(4, 0);
        c->End(stats.ptr);
        c->SOSetTargets(0, nullptr, nullptr);
        c->CopyResource(readback.ptr, stream.ptr);
        c->Flush();
        D3D11_QUERY_DATA_SO_STATISTICS q{};
        if (!read(c.ptr, stats.ptr, q)) return false;
        D3D11_MAPPED_SUBRESOURCE m{};
        if (!check(c->Map(readback.ptr, 0, D3D11_MAP_READ, 0, &m), "map stream")) return false;
        const auto* v = static_cast<const float*>(m.pData);
        bool bad = q.NumPrimitivesWritten != expected || q.PrimitivesStorageNeeded != expected;
        if (expected == 2) {
            // Number the corners bottom left, top left, bottom right, top right.
            // Rotation within one triangle is legal. Reversing it changes culling.
            constexpr UINT corners[][6]{{0, 1, 2, 1, 3, 2}, {0, 2, 1, 1, 2, 3}};
            const auto* want = corners[shader == ccw.ptr];
            for (UINT t : {0u, 3u}) {
                UINT got[3]{};
                for (UINT i = 0; i < 3; ++i) {
                    const float* p = v + (t + i) * 4;
                    if ((p[0] != 1 && p[0] != -1) || (p[1] != 1 && p[1] != -1)) bad = true;
                    got[i] = (p[0] > 0 ? 2 : 0) | (p[1] > 0 ? 1 : 0);
                }
                bool matched = false;
                for (UINT start = 0; start < 3; ++start)
                    matched |= got[0] == want[t + start] && got[1] == want[t + (start + 1) % 3] &&
                               got[2] == want[t + (start + 2) % 3];
                if (!matched) bad = true;
            }
        }
        if (bad) {
            ++misses;
            std::printf("diagonal case=%u SO=%llu/%llu expected=%u first=", total, q.NumPrimitivesWritten,
                        q.PrimitivesStorageNeeded, expected);
            for (UINT i = 0; i < 6; ++i)
                std::printf("(%g,%g)", double(v[4 * i]), double(v[4 * i + 1]));
            std::puts("");
        }
        c->Unmap(readback.ptr, 0);
        return true;
    }

    bool check_clipping(bool geometry, UINT factor, bool force) {
        c->IASetPrimitiveTopology(factor ? D3D11_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST
                                         : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        c->HSSetShader(factor ? hs.ptr : nullptr, nullptr, 0);
        c->DSSetShader(factor ? ds.ptr : nullptr, nullptr, 0);
        c->GSSetShader(geometry ? gs.ptr : nullptr, nullptr, 0);
        // Only the final pre-raster stage can clip. Force negative
        // distances in the earlier stages while passing the same data.
        const Ctrl v{UINT((geometry || factor) && force), -1, 0, 1},
            t{UINT(geometry && force), -1, 0, float(factor)};
        c->UpdateSubresource(vcb.ptr, 0, nullptr, &v, 0, 0);
        c->UpdateSubresource(tcb.ptr, 0, nullptr, &t, 0, 0);
        constexpr float planes[][4]{{1, 1, 1, 1}, {0, 0, 0, 0}, {-1, -1, -1, -1}, {1, 1, -1, -1}, {-1, 1, -1, 1}};
        constexpr float white[]{1, 1, 1, 1};
        for (UINT mode = 0; mode < 5; ++mode) {
            ++total;
            float values[4][2]{};
            for (UINT i = 0; i < 4; ++i)
                values[i][0] = planes[mode][i];
            c->UpdateSubresource(distances.ptr, 0, nullptr, values, 0, 0);
            c->ClearRenderTargetView(target.ptr, white);
            c->Draw(4, 0);
            c->CopyResource(staging.ptr, color.ptr);
            c->Flush();
            D3D11_MAPPED_SUBRESOURCE m{};
            if (!check(c->Map(staging.ptr, 0, D3D11_MAP_READ, 0, &m), "map")) return false;
            UINT bad = 0;
            for (UINT y = 0; y < size; ++y) {
                const auto* row =
                    reinterpret_cast<const UINT*>(static_cast<const unsigned char*>(m.pData) + m.RowPitch * y);
                for (UINT x = 0; x < size; ++x) {
                    const bool visible = mode <= 1 || (mode == 3 && x < size / 2) || (mode == 4 && y < size / 2);
                    bad += row[x] != (visible ? 0xff00ff00 : 0xffffffff);
                }
            }
            c->Unmap(staging.ptr, 0);
            if (bad) {
                ++misses;
                std::printf("GS=%u factor=%u force=%u plane=%u bad pixels=%u\n", geometry, factor, force, mode,
                            bad);
            }
        }
        return true;
    }

    bool run(bool warp) {
        if (!init(warp)) return false;
        // Reuse one domain shader while changing the hull partitioning,
        // winding and factors. A single edge can add extra triangles.
        if (!diagonal(hs.ptr, 1, 0, 2) || !diagonal(ccw.ptr, 1, 0, 2) || !diagonal(odd.ptr, 1, 0, 2) ||
            !diagonal(even.ptr, 1, 0, 8) || !diagonal(hs.ptr, 2, 0, 8) || !diagonal(hs.ptr, 2, 3, 11))
            return false;
        for (bool geometry : {false, true})
            for (UINT factor : {0u, 1u, 2u, 4u})
                for (bool force : {false, true})
                    if (!check_clipping(geometry, factor, force)) return false;

        std::printf("D3D11 tessellation tests=%u misses=%u\n", total, misses);
        return !misses;
    }
};
} // namespace
int main(int argc, char** argv) {
    Probe p;
    bool ok = p.run(argc == 2 && !std::strcmp(argv[1], "warp"));
    std::puts(ok ? "D3D11_TESSELLATION_OK" : "D3D11_TESSELLATION_FAIL");
    return ok ? 0 : 1;
}
