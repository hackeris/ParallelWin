// Build with C++20 and link d3d11 and d3dcompiler_47. Pass "warp" for a software reference.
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
float4 ps() : SV_Target { return float4(1,0,0,1); }
float4 psLinked(V input) : SV_Target { return float4(input.t.z-7.25,0,0,1); }
)";

struct Probe {
    enum Stage { Pass, Position, Linked };
    enum Declaration { None, XYZW, Tex, YZ, TexZW, Both, Reversed, Mixed };
    static constexpr UINT side = 16;
    Com<ID3D11Device> d;
    Com<ID3D11DeviceContext> c;
    Com<ID3DBlob> code[3];
    Com<ID3D11Texture2D> color, depth, pixels, z;
    Com<ID3D11RenderTargetView> rtv;
    Com<ID3D11DepthStencilView> dsv;
    Com<ID3D11PixelShader> ps[2];
    Com<ID3D11Query> occ, stats;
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
            !compile("gsLinked", "gs_5_0", code[Linked])) return false;
        Com<ID3D11VertexShader> vs;
        auto& v = code[Pass];
        if (!check(d->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs.ptr), "VS")) return false;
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
        c->VSSetShader(vs.ptr, nullptr, 0);
        return true;
    }

    bool draw(Stage stage, Declaration layout, bool raster, bool pixel, bool bound, bool query) {
        ++tests;
        D3D11_SO_DECLARATION_ENTRY elements[]{{0,"SV_Position",0,0,4,0}, {0,"TEXCOORD",0,0,4,0}};
        UINT count = 1;
        switch (layout) {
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
        } else if (!check(d->CreateGeometryShader(bytes, n, nullptr, &gs.ptr), "GS")) return false;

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
        c->Begin(occ.ptr);
        if (query) c->Begin(stats.ptr);
        c->Draw(3, 0);
        if (query) c->End(stats.ptr);
        c->End(occ.ptr);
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
        constexpr float positions[][4]{{-1,1,.25f,1},{3,1,.25f,1},{-1,-3,.25f,1}};
        Data expected{};
        UINT at = 0;
        if (bound) for (auto& p : positions) for (UINT j=0; j<count; ++j) {
            auto& e = elements[j];
            for (UINT i=0; i<e.ComponentCount; ++i) {
                const auto f = e.StartComponent + i;
                expected[at++] = p[f] + (e.SemanticName[0] == 'T' ? float(2u << f) : 0.f);
            }
        }
        D3D11_MAPPED_SUBRESOURCE m{};
        if (!check(c->Map(readback.ptr, 0, D3D11_MAP_READ, 0, &m), "map stream")) return false;
        const bool captured = !std::memcmp(m.pData, expected.data(), sizeof(expected));
        c->Unmap(readback.ptr, 0);
        if (!check(c->Map(pixels.ptr, 0, D3D11_MAP_READ, 0, &m), "map color")) return false;
        const UINT rgba = *static_cast<const UINT*>(m.pData);
        c->Unmap(pixels.ptr, 0);
        if (!check(c->Map(z.ptr, 0, D3D11_MAP_READ, 0, &m), "map depth")) return false;
        const float depthValue = *static_cast<const float*>(m.pData);
        c->Unmap(z.ptr, 0);
        if (!captured || visible != (raster ? side*side : 0u) || depthValue != (raster ? .25f : 1.f) ||
            (pixel && rgba != (raster ? 0xff0000ffu : 0xffff0000u)) ||
            (query && (q.IAVertices != 3 || (pixel && bool(q.PSInvocations) != raster)))) {
            ++misses;
            std::printf("stage=%u layout=%u raster=%u ps=%u bound=%u query=%u SO=%u rgba=%08x depth=%.2f occ=%llu IA=%llu PS=%llu\n",
                        stage, layout, raster, pixel, bound, query, captured, rgba, depthValue,
                        visible, q.IAVertices, q.PSInvocations);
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
