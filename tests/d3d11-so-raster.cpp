// Build with C++20 and link d3d11 and d3dcompiler_47. Pass "warp" for a software reference.
// Cover 56 raster and declaration combinations, 40 clip/cull cases,
// 16 partial or uneven two-buffer bindings and 12 two-stream draws.
// Check SO counts and overflow alongside visibility, captured values, color and depth.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <utility>

namespace {
template<class T> struct Com {
    T* ptr = nullptr;
    ~Com() { if (ptr) ptr->Release(); }
    T* operator->() const { return ptr; }
};

bool check(HRESULT hr, const char* step) {
    if (hr == S_OK) return true;
    std::printf("%s HRESULT=%08lx\n", step, static_cast<unsigned long>(hr));
    return false;
}

template<class T>
bool read(ID3D11DeviceContext* c, ID3D11Asynchronous* q, T& result) {
    const DWORD start = GetTickCount();
    HRESULT hr;
    while ((hr = c->GetData(q, &result, sizeof(result), 0)) == S_FALSE) {
        if (GetTickCount() - start > 10000) break;
        Sleep(1);
    }
    return check(hr, "query result");
}

constexpr char source[] = R"(
struct V { float4 p : SV_Position; float4 t : TEXCOORD0; };
struct P { float4 p : SV_Position; };
V vs(uint id : SV_VertexID) {
    V v;
    v.p = float4(id==1 ? 3 : -1, id==2 ? -3 : 1, .25, 1);
    v.t = v.p + float4(2,4,8,16);
    return v;
}
[maxvertexcount(3)]
void gsPosition(triangle V input[3], inout TriangleStream<P> output) {
    for (uint i=0; i<3; ++i) {
        P v;
        v.p = input[i].p;
        output.Append(v);
    }
}
[maxvertexcount(3)]
void gsLinked(triangle V input[3], inout TriangleStream<V> output) {
    [unroll] for (uint i=0; i<3; ++i) output.Append(input[i]);
}
cbuffer Mode : register(b0) { float4 control; };
struct D { float4 p : SV_Position; float4 t : TEXCOORD0; float clip : SV_ClipDistance0; float cull : SV_CullDistance0; };
D distances(V v) {
    D o;
    o.p = v.p; o.t = v.t;
    o.clip = control.z*v.p.x + control.w;
    o.cull = control.x*v.p.x + control.y;
    return o;
}
D vsDistances(uint id : SV_VertexID) { return distances(vs(id)); }
[maxvertexcount(3)]
void gsDistances(triangle V input[3], inout TriangleStream<D> output) {
    [unroll] for (uint i=0; i<3; ++i) output.Append(distances(input[i]));
}
P vsPoint(uint id : SV_VertexID) {
    P v;
    v.p = float4(-.9375+id*.125, .9375, .25, 1);
    return v;
}
[maxvertexcount(3)]
void gsPoints(point P input[1], inout PointStream<P> top, inout PointStream<P> bottom) {
    P v = input[0];
    top.Append(v);
    v.p.y -= .5;
    bottom.Append(v);
    v.p.y -= .5;
    bottom.Append(v);
}
float4 ps() : SV_Target { return float4(1,0,0,1); }
float4 psLinked(V input) : SV_Target { return float4(input.t.z-7.25,0,0,1); }
)";

struct Probe {
    enum Stage { Pass, Position, Linked, VSClip, GSClip, Points };
    enum Declaration { None, XYZW, Tex, YZ, TexZW, Both, Reversed, Mixed, Distances };
    static constexpr UINT side = 16;
    Com<ID3D11Device> d;
    Com<ID3D11DeviceContext> c;
    Com<ID3DBlob> code[6];
    Com<ID3D11VertexShader> vs, clipVS, pointVS;
    Com<ID3D11Buffer> settings;
    Com<ID3D11Texture2D> color, depth, pixels, z;
    Com<ID3D11RenderTargetView> rtv;
    Com<ID3D11DepthStencilView> dsv;
    Com<ID3D11PixelShader> ps[2];
    Com<ID3D11Query> occ, stats, soStats, soFull;
    Com<ID3D11Buffer> output, readback;
    using Data = std::array<float, 32>;
    UINT tests = 0, misses = 0;

    bool init(D3D_DRIVER_TYPE driver) {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        if (!check(D3D11CreateDevice(nullptr, driver, nullptr, 0, &level, 1, D3D11_SDK_VERSION,
                                     &d.ptr, nullptr, &c.ptr), "device")) return false;
        auto compile = [&](const char* name, const char* profile, Com<ID3DBlob>& bytecode) {
            Com<ID3DBlob> log;
            const auto hr = D3DCompile(source, sizeof(source)-1, nullptr, nullptr, nullptr, name, profile,
                                       0, 0, &bytecode.ptr, &log.ptr);
            if (log.ptr) std::puts(static_cast<const char*>(log->GetBufferPointer()));
            return check(hr, name);
        };
        if (!compile("vs", "vs_5_0", code[Pass]) || !compile("gsPosition", "gs_5_0", code[Position]) ||
            !compile("gsLinked", "gs_5_0", code[Linked]) || !compile("vsDistances", "vs_5_0", code[VSClip]) ||
            !compile("gsDistances", "gs_5_0", code[GSClip]) || !compile("gsPoints", "gs_5_0", code[Points])) return false;
        auto vertex = [&](Com<ID3DBlob>& v, Com<ID3D11VertexShader>& target) {
            return check(d->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &target.ptr), "VS");
        };
        Com<ID3DBlob> point;
        if (!compile("vsPoint", "vs_5_0", point) || !vertex(point, pointVS) ||
            !vertex(code[Pass], vs) || !vertex(code[VSClip], clipVS)) return false;
        D3D11_BUFFER_DESC args{16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        if (!check(d->CreateBuffer(&args, nullptr, &settings.ptr), "mode")) return false;
        c->VSSetConstantBuffers(0, 1, &settings.ptr);
        c->GSSetConstantBuffers(0, 1, &settings.ptr);
        for (UINT i=0; i<2; ++i) {
            Com<ID3DBlob> b;
            if (!compile(i ? "psLinked" : "ps", "ps_5_0", b) ||
                !check(d->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &ps[i].ptr), "PS")) return false;
        }
        D3D11_TEXTURE2D_DESC td{side, side, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1,0}, D3D11_USAGE_DEFAULT,
                                D3D11_BIND_RENDER_TARGET, 0, 0};
        if (!check(d->CreateTexture2D(&td, nullptr, &color.ptr), "color") ||
            !check(d->CreateRenderTargetView(color.ptr, nullptr, &rtv.ptr), "RTV")) return false;
        td.Format = DXGI_FORMAT_R32_TYPELESS;
        td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        D3D11_DEPTH_STENCIL_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_D32_FLOAT;
        view.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        if (!check(d->CreateTexture2D(&td, nullptr, &depth.ptr), "depth") ||
            !check(d->CreateDepthStencilView(depth.ptr, &view, &dsv.ptr), "DSV")) return false;
        td.BindFlags = 0;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (!check(d->CreateTexture2D(&td, nullptr, &z.ptr), "read depth")) return false;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        if (!check(d->CreateTexture2D(&td, nullptr, &pixels.ptr), "read color")) return false;
        D3D11_BUFFER_DESC bd{sizeof(Data), D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0};
        if (!check(d->CreateBuffer(&bd, nullptr, &output.ptr), "output")) return false;
        bd.Usage = D3D11_USAGE_STAGING;
        bd.BindFlags = 0;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (!check(d->CreateBuffer(&bd, nullptr, &readback.ptr), "readback")) return false;
        D3D11_QUERY_DESC qd{D3D11_QUERY_OCCLUSION,0};
        if (!check(d->CreateQuery(&qd, &occ.ptr), "occlusion")) return false;
        qd.Query = D3D11_QUERY_PIPELINE_STATISTICS;
        if (!check(d->CreateQuery(&qd, &stats.ptr), "statistics")) return false;
        qd.Query = D3D11_QUERY_SO_STATISTICS;
        if (!check(d->CreateQuery(&qd, &soStats.ptr), "SO statistics")) return false;
        qd.Query = D3D11_QUERY_SO_OVERFLOW_PREDICATE;
        if (!check(d->CreateQuery(&qd, &soFull.ptr), "SO overflow")) return false;
        D3D11_RASTERIZER_DESC rs{};
        rs.FillMode = D3D11_FILL_SOLID;
        rs.CullMode = D3D11_CULL_NONE;
        rs.DepthClipEnable = TRUE;
        Com<ID3D11RasterizerState> raster;
        if (!check(d->CreateRasterizerState(&rs, &raster.ptr), "rasterizer")) return false;
        c->RSSetState(raster.ptr);
        const D3D11_VIEWPORT vp{0, 0, float(side), float(side), 0, 1};
        c->RSSetViewports(1, &vp);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        return true;
    }

    bool draw(Stage stage, Declaration layout, bool raster, bool pixel, bool bound, bool query, UINT mode=0) {
        ++tests;
        // One fully visible, one culled, a partially negative cull plane (still visible),
        // a half-screen clip and a rejected primitive crossing the clip plane.
        constexpr float controls[][4]{{0,1,0,1},{0,-1,0,1},{1,0,0,1},{1,0,1,0},{0,-1,1,0}};
        const auto& ctrl = controls[mode];
        if (stage == VSClip || stage == GSClip) c->UpdateSubresource(settings.ptr, 0, nullptr, ctrl, 0, 0);
        c->VSSetShader(stage == VSClip ? clipVS.ptr : vs.ptr, nullptr, 0);
        D3D11_SO_DECLARATION_ENTRY elements[]{{0,"SV_Position",0,0,4,0}, {0,"TEXCOORD",0,0,4,0},
                                              {0,"SV_ClipDistance",0,0,1,0}, {0,"SV_CullDistance",0,0,1,0}};
        UINT count = 1;
        switch (layout) {
        case Distances: count = 4; break;
        case None: count = 0; break;
        case XYZW: break;
        case Tex: elements[0] = elements[1]; break;
        case YZ: elements[0].StartComponent = 1; elements[0].ComponentCount = 2; break;
        case TexZW: elements[0] = elements[1]; elements[0].StartComponent = 2; elements[0].ComponentCount = 2; break;
        case Both: count = 2; break;
        case Reversed: count = 2; std::swap(elements[0], elements[1]); break;
        case Mixed:
            count = 2;
            elements[0].ComponentCount = 1;
            elements[1].StartComponent = 2;
            elements[1].ComponentCount = 2;
            break;
        }
        UINT stride = 0;
        for (UINT j=0; j<count; ++j) stride += elements[j].ComponentCount * sizeof(float);
        auto& b = code[stage];
        auto* bytes = b->GetBufferPointer();
        const auto n = b->GetBufferSize();
        Com<ID3D11GeometryShader> gs;
        if (count) {
            if (!check(d->CreateGeometryShaderWithStreamOutput(bytes, n, elements, count, &stride, 1,
                       raster ? 0 : D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &gs.ptr), "SO")) return false;
        } else if (stage != VSClip && !check(d->CreateGeometryShader(bytes, n, nullptr, &gs.ptr), "GS")) return false;

        const Data empty{};
        c->UpdateSubresource(output.ptr, 0, nullptr, empty.data(), 0, 0);
        const FLOAT blue[]{0,0,1,1};
        c->ClearRenderTargetView(rtv.ptr, blue);
        c->ClearDepthStencilView(dsv.ptr, D3D11_CLEAR_DEPTH, 1, 0);
        c->OMSetRenderTargets(1, &rtv.ptr, dsv.ptr);
        c->PSSetShader(pixel ? ps[stage == Linked].ptr : nullptr, nullptr, 0);
        c->GSSetShader(gs.ptr, nullptr, 0);
        const UINT zero = 0;
        if (bound) c->SOSetTargets(1, &output.ptr, &zero);
        c->Begin(soStats.ptr);
        c->Begin(soFull.ptr);
        c->Begin(occ.ptr);
        if (query) c->Begin(stats.ptr);
        c->Draw(3, 0);
        if (query) c->End(stats.ptr);
        c->End(occ.ptr);
        c->End(soStats.ptr);
        c->End(soFull.ptr);
        c->SOSetTargets(0, nullptr, nullptr);
        c->GSSetShader(nullptr, nullptr, 0);
        c->OMSetRenderTargets(0, nullptr, nullptr);
        c->CopyResource(readback.ptr, output.ptr);
        c->CopyResource(pixels.ptr, color.ptr);
        c->CopyResource(z.ptr, depth.ptr);
        c->Flush();

        D3D11_QUERY_DATA_PIPELINE_STATISTICS q{};
        UINT64 visible = 0;
        if (!read(c.ptr, occ.ptr, visible) || (query && !read(c.ptr, stats.ptr, q))) return false;
        D3D11_QUERY_DATA_SO_STATISTICS stream{};
        BOOL full = FALSE;
        if (!read(c.ptr, soStats.ptr, stream) || !read(c.ptr, soFull.ptr, full)) return false;
        // A declared stream still needs space with no target. With no declaration,
        // internal position capture for pipeline statistics must leave SO counts at zero.
        const bool declared = count != 0;
        const bool geometry = stage != VSClip && stage != Pass;
        const bool counted = stream.NumPrimitivesWritten == UINT(declared && bound) &&
                             stream.PrimitivesStorageNeeded == UINT(declared) && bool(full) == (declared && !bound) &&
                             (!query || (q.GSInvocations == UINT(geometry) && q.GSPrimitives == UINT(geometry)));
        constexpr float positions[][4]{{-1,1,.25f,1},{3,1,.25f,1},{-1,-3,.25f,1}};
        Data expected{};
        UINT at = 0;
        if (bound) for (auto& p : positions) for (UINT j=0; j<count; ++j) {
            auto& e = elements[j];
            for (UINT i=0; i<e.ComponentCount; ++i) {
                const auto f = e.StartComponent + i;
                if (j == 2) expected[at++] = ctrl[2]*p[0] + ctrl[3];
                else if (j == 3) expected[at++] = ctrl[0]*p[0] + ctrl[1];
                else expected[at++] = p[f] + (e.SemanticName[0] == 'T' ? float(2u << f) : 0.f);
            }
        }
        D3D11_MAPPED_SUBRESOURCE m{};
        if (!check(c->Map(readback.ptr, 0, D3D11_MAP_READ, 0, &m), "map stream")) return false;
        const bool captured = !std::memcmp(m.pData, expected.data(), sizeof(expected));
        c->Unmap(readback.ptr, 0);
        if (!check(c->Map(pixels.ptr, 0, D3D11_MAP_READ, 0, &m), "map color")) return false;
        const bool drawn = raster && mode != 1 && mode != 4;
        const UINT left = mode == 3 ? side/2 : 0;
        UINT badColor = 0, badDepth = 0;
        if (pixel) for (UINT y=0; y<side; ++y) {
            const auto* row = reinterpret_cast<const UINT*>(static_cast<const unsigned char*>(m.pData) + y*m.RowPitch);
            for (UINT x=0; x<side; ++x)
                if (row[x] != (drawn && x>=left ? 0xff0000ffu : 0xffff0000u)) ++badColor;
        }
        c->Unmap(pixels.ptr, 0);
        if (!check(c->Map(z.ptr, 0, D3D11_MAP_READ, 0, &m), "map depth")) return false;
        for (UINT y=0; y<side; ++y) {
            const auto* row = reinterpret_cast<const float*>(static_cast<const unsigned char*>(m.pData) + y*m.RowPitch);
            for (UINT x=0; x<side; ++x)
                if (row[x] != (drawn && x>=left ? .25f : 1.f)) ++badDepth;
        }
        c->Unmap(z.ptr, 0);
        if (!counted || !captured || visible != (drawn ? (side-left)*side : 0u) || badDepth || badColor ||
            (query && (q.IAVertices != 3 || (pixel && bool(q.PSInvocations) != drawn)))) {
            ++misses;
            std::printf("stream=%llu/%llu overflow=%d GS=%llu/%llu ", stream.NumPrimitivesWritten,
                        stream.PrimitivesStorageNeeded, full, q.GSInvocations, q.GSPrimitives);
            std::printf("stage=%u layout=%u mode=%u raster=%u ps=%u bound=%u query=%u SO=%u badColor=%u badDepth=%u occ=%llu IA=%llu PS=%llu\n",
                        stage, layout, mode, raster, pixel, bound, query, captured, badColor, badDepth,
                        visible, q.IAVertices, q.PSInvocations);
        }
        return true;
    }

    bool sparse_slots() {
        // A missing output makes the whole stream full. When both outputs
        // are supplied the shorter range limits how many points both store.
        const D3D11_SO_DECLARATION_ENTRY fields[]{{0,"SV_Position",0,0,4,0}, {0,"TEXCOORD",0,0,4,1}};
        const UINT strides[]{16,16};
        Com<ID3D11GeometryShader> so;
        auto& b = code[Pass];
        if (!check(d->CreateGeometryShaderWithStreamOutput(b->GetBufferPointer(), b->GetBufferSize(), fields, 2,
                   strides, 2, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &so.ptr), "two targets")) return false;
        D3D11_BUFFER_DESC bd{sizeof(Data), D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0};
        Com<ID3D11Buffer> second;
        if (!check(d->CreateBuffer(&bd, nullptr, &second.ptr), "second target")) return false;
        c->VSSetShader(vs.ptr, nullptr, 0);
        c->GSSetShader(so.ptr, nullptr, 0);
        for (UINT mask : {3u,2u,1u,0u}) for (UINT x : {0u,6u}) for (UINT y : {0u,7u}) {
            ++tests;
            const Data empty{};
            c->UpdateSubresource(output.ptr, 0, nullptr, empty.data(), 0, 0);
            c->UpdateSubresource(second.ptr, 0, nullptr, empty.data(), 0, 0);
            ID3D11Buffer* buffers[]{mask & 1 ? output.ptr : nullptr, mask & 2 ? second.ptr : nullptr};
            const UINT starts[]{x*16,y*16};
            c->SOSetTargets(2, buffers, starts);
            c->Begin(soStats.ptr);
            c->Begin(soFull.ptr);
            c->Draw(3, 0);
            c->End(soFull.ptr);
            c->End(soStats.ptr);
            c->SOSetTargets(0, nullptr, nullptr);
            c->Flush();
            D3D11_QUERY_DATA_SO_STATISTICS stats{};
            BOOL full = FALSE;
            if (!read(c.ptr, soStats.ptr, stats) || !read(c.ptr, soFull.ptr, full)) return false;
            const UINT written = mask != 3 ? 0 : y ? 1 : x ? 2 : 3;
            bool ok = stats.NumPrimitivesWritten == written && stats.PrimitivesStorageNeeded == 3 &&
                      bool(full) == (written != 3);
            for (UINT slot=0; slot<2; ++slot) {
                Data expected{};
                for (UINT j=0; j<written; ++j) {
                    const float position[]{j==1 ? 3.f : -1.f, j==2 ? -3.f : 1.f, .25f, 1.f};
                    for (UINT k=0; k<4; ++k)
                        expected[4*((slot ? y : x) + j)+k] = position[k] + (slot ? float(2u<<k) : 0);
                }
                c->CopyResource(readback.ptr, slot ? second.ptr : output.ptr);
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (!check(c->Map(readback.ptr, 0, D3D11_MAP_READ, 0, &mapped), "slot readback")) return false;
                ok &= !std::memcmp(mapped.pData, expected.data(), sizeof(expected));
                c->Unmap(readback.ptr, 0);
            }
            if (!ok) {
                ++misses;
                std::printf("bound=%u offsets=%u/%u expected=%u SO=%llu/%llu overflow=%d\n",
                            mask, x, y, written, stats.NumPrimitivesWritten, stats.PrimitivesStorageNeeded, full);
            }
        }
        c->GSSetShader(nullptr, nullptr, 0);
        return true;
    }

    bool points(UINT raster, UINT first, UINT second) {
        ++tests;
        const D3D11_SO_DECLARATION_ENTRY layout[]{{0,"SV_Position",0,0,4,0}, {1,"SV_Position",0,0,4,1}};
        const UINT strides[]{16,16}, capacities[]{first,second}, needed[]{3,6}, zero[]{0,0};
        auto& b = code[Points];
        Com<ID3D11GeometryShader> gs;
        if (!check(d->CreateGeometryShaderWithStreamOutput(b->GetBufferPointer(), b->GetBufferSize(), layout, 2,
                   strides, 2, raster<2 ? raster : D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &gs.ptr), "point streams")) return false;
        Com<ID3D11Buffer> targets[2], data[2];
        for (UINT i=0; i<2; ++i) {
            D3D11_BUFFER_DESC bd{capacities[i]*16, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0};
            if (!check(d->CreateBuffer(&bd, nullptr, &targets[i].ptr), "point output")) return false;
            bd.Usage = D3D11_USAGE_STAGING;
            bd.BindFlags = 0;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (!check(d->CreateBuffer(&bd, nullptr, &data[i].ptr), "point readback")) return false;
        }
        constexpr D3D11_QUERY kinds[]{D3D11_QUERY_SO_STATISTICS_STREAM0, D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM0,
                                      D3D11_QUERY_SO_STATISTICS_STREAM1, D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM1,
                                      D3D11_QUERY_SO_STATISTICS, D3D11_QUERY_SO_OVERFLOW_PREDICATE,
                                      D3D11_QUERY_SO_STATISTICS_STREAM2, D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM3};
        Com<ID3D11Query> queries[8];
        for (UINT i=0; i<8; ++i) {
            D3D11_QUERY_DESC desc{kinds[i],0};
            if (!check(d->CreateQuery(&desc, &queries[i].ptr), "point query")) return false;
        }
        const FLOAT blue[]{0,0,1,1};
        c->ClearRenderTargetView(rtv.ptr, blue);
        c->OMSetRenderTargets(1, &rtv.ptr, nullptr);
        c->VSSetShader(pointVS.ptr, nullptr, 0);
        c->GSSetShader(gs.ptr, nullptr, 0);
        c->PSSetShader(ps[0].ptr, nullptr, 0);
        ID3D11Buffer* outputBuffers[]{targets[0].ptr, targets[1].ptr};
        c->SOSetTargets(2, outputBuffers, zero);
        if (first == 3) c->Begin(occ.ptr);
        for (auto& q : queries) c->Begin(q.ptr);
        if (first != 3) c->Begin(occ.ptr);
        c->Begin(stats.ptr);
        c->Draw(3, 0);
        c->End(stats.ptr);
        if (first != 3) c->End(occ.ptr);
        for (auto& q : queries) c->End(q.ptr);
        if (first == 3) c->End(occ.ptr);
        c->SOSetTargets(0, nullptr, nullptr);
        c->GSSetShader(nullptr, nullptr, 0);
        c->OMSetRenderTargets(0, nullptr, nullptr);
        for (UINT i=0; i<2; ++i) c->CopyResource(data[i].ptr, targets[i].ptr);
        c->CopyResource(pixels.ptr, color.ptr);
        c->Flush();

        UINT64 visible = 0;
        D3D11_QUERY_DATA_PIPELINE_STATISTICS q{};
        if (!read(c.ptr, occ.ptr, visible) || !read(c.ptr, stats.ptr, q)) return false;
        // The GS emits three points on stream zero and six on stream one, including overflow.
        bool ok = visible == (raster<2 ? needed[raster] : 0) && q.IAVertices == 3 && q.IAPrimitives == 3 &&
                  q.GSInvocations == 3 && q.GSPrimitives == needed[0] + needed[1];
        // The legacy count describes stream zero, but its predicate detects overflow on any stream.
        D3D11_QUERY_DATA_SO_STATISTICS counts[4]{};
        BOOL overflow[4]{};
        for (UINT i=0; i<4; ++i) {
            if (!read(c.ptr, queries[2*i].ptr, counts[i]) || !read(c.ptr, queries[2*i+1].ptr, overflow[i])) return false;
            const UINT written = i == 3 ? 0 : capacities[i%2];
            const UINT required = i == 3 ? 0 : needed[i%2];
            ok &= counts[i].NumPrimitivesWritten == written && counts[i].PrimitivesStorageNeeded == required;
            ok &= bool(overflow[i]) == (i == 2 ? first<3 || second<6 : written<required);
        }
        D3D11_MAPPED_SUBRESOURCE m{};
        for (UINT i=0; i<2; ++i) {
            if (!check(c->Map(data[i].ptr, 0, D3D11_MAP_READ, 0, &m), "map points")) return false;
            for (UINT j=0; j<capacities[i]; ++j) {
                const UINT id = i ? j/2 : j, row = i ? 1 + j%2 : 0;
                const float expected[]{-.9375f+id*.125f, .9375f-row*.5f, .25f, 1.f};
                ok &= !std::memcmp(static_cast<const float*>(m.pData)+4*j, expected, sizeof(expected));
            }
            c->Unmap(data[i].ptr, 0);
        }
        if (!check(c->Map(pixels.ptr, 0, D3D11_MAP_READ, 0, &m), "map point pixels")) return false;
        for (UINT y=0; y<side; ++y) {
            const auto* row = reinterpret_cast<const UINT*>(static_cast<const unsigned char*>(m.pData) + y*m.RowPitch);
            for (UINT x=0; x<side; ++x) {
                const bool red = x<3 && (raster == 0 ? y == 0 : raster == 1 && (y == 4 || y == 8));
                ok &= row[x] == (red ? 0xff0000ffu : 0xffff0000u);
            }
        }
        c->Unmap(pixels.ptr, 0);
        if (!ok) {
            ++misses;
            std::printf("GS=%llu/%llu ", q.GSInvocations, q.GSPrimitives);
            std::printf("raster=%u cap=%u/%u SO0=%llu/%llu,%d SO1=%llu/%llu,%d occ=%llu IA=%llu\n",
                        raster, first, second, counts[0].NumPrimitivesWritten, counts[0].PrimitivesStorageNeeded,
                        overflow[0], counts[1].NumPrimitivesWritten, counts[1].PrimitivesStorageNeeded, overflow[1],
                        visible, q.IAVertices);
        }
        return true;
    }

    bool exercise(D3D_DRIVER_TYPE driver) {
        if (!init(driver)) return false;
        // Discard is a property of the declaration, independent of the output buffer and pixel shader.
        for (auto stage : {Pass, Position}) for (bool bound : {true,false}) for (bool pixel : {true,false})
            for (bool raster : {false,true,false}) if (!draw(stage, XYZW, raster, pixel, bound, true)) return false;
        // Exercise instrumentation and real SO with both a position and a varying consumed by the PS.
        for (auto stage : {Position, Linked}) for (bool query : {false,true}) {
            if (!draw(stage, None, true, true, false, query)) return false;
            for (auto layout : {XYZW, Tex}) for (bool bound : {true,false})
                if ((stage == Linked || layout == XYZW) && !draw(stage, layout, true, true, bound, query)) return false;
        }
        // A new declaration can reuse a DDI number while the vertex shader's variants remain cached.
        for (auto stage : {Pass, Linked}) for (auto layout : {XYZW, Tex, YZ, TexZW, Both, Reversed, Mixed, XYZW})
            if (!draw(stage, layout, false, true, true, false)) return false;
        // Capture before clipping even when Position is followed by scalar SO entries.
        for (auto stage : {VSClip, GSClip}) for (UINT mode=0; mode<5; ++mode)
            for (bool query : {false,true}) for (bool bound : {false,true})
                if (!draw(stage, bound ? Distances : None, true, true, bound, query, mode)) return false;
        // A stream may overflow without suppressing another stream or the selected raster output.
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
        if (!sparse_slots()) return false;
        for (UINT raster : {2u,0u,1u}) for (UINT first : {3u,2u}) for (UINT second : {6u,4u})
            if (!points(raster, first, second)) return false;
        std::printf("D3D11 stream raster tests=%u misses=%u\n", tests, misses);
        return misses == 0;
    }
};
}

int main(int argc, char** argv) {
    Probe p;
    bool warp = argc == 2 && !std::strcmp(argv[1], "warp");
    bool ok = p.exercise(warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE);
    std::puts(ok ? "D3D11_SO_RASTER_OK" : "D3D11_SO_RASTER_FAIL");
    return ok ? 0 : 1;
}
