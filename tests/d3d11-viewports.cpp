// One draw writes up to sixteen D3D viewports. Read the actual rasterized
// colors, viewport index, remapped depth and interpolated coordinates.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace {
template<class T> struct Com {
    T* value = nullptr;
    T* operator->() const { return value; }
    ~Com() { if (value) value->Release(); }
};
#define OK(call) do { const HRESULT hr = (call); if (FAILED(hr)) { \
    std::printf("VIEWPORT_FAIL line %d hr=%08lx\n", __LINE__, hr); return false; \
} } while (0)

constexpr char program[] = R"(
struct V { float4 pos : SV_Position; nointerpolation uint index : INDEX; };
struct G {
    float4 pos : SV_Position;
    uint index : SV_ViewportArrayIndex;
    float2 uv : TEXCOORD0;
    float clip : SV_ClipDistance0;
};
cbuffer Parameters : register(b0) { float depth; float cut; };
V vs(uint id : SV_VertexID) {
    V v;
    v.pos = float4(0,0,0,1);
    v.index = id;
    return v;
}
[maxvertexcount(3)]
void gs(point V input[1], inout TriangleStream<G> stream) {
    for (uint i = 0; i < 3; ++i) {
        G g;
        g.index = input[0].index;
        float2 uv = float2(i == 1 ? 2 : 0, i == 2 ? 2 : 0);
        g.uv = uv;
        g.pos = float4(uv.x * 2 - 1, 1 - uv.y * 2, depth, 1);
        g.clip = uv.x - cut;
        stream.Append(g);
    }
}
float4 ps(G f) : SV_Target { return float4(f.index + 1, f.pos.z, f.uv.x, f.uv.y); }
)";

bool compile(const char* entry, const char* target, ID3DBlob** blob) {
    Com<ID3DBlob> errors;
    const auto hr = D3DCompile(program, sizeof program - 1, nullptr, nullptr, nullptr,
                               entry, target, 0, 0, blob, &errors.value);
    if (FAILED(hr) && errors.value) std::puts(static_cast<const char*>(errors->GetBufferPointer()));
    return SUCCEEDED(hr);
}

bool run(bool warp) {
    constexpr UINT w = 256, h = 128, cellW = w / 4, cellH = h / 4;
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> ctx;
    OK(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE,
                         nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device.value, nullptr, &ctx.value));
    Com<ID3DBlob> v, g, p;
    if (!compile("vs", "vs_5_0", &v.value) || !compile("gs", "gs_5_0", &g.value) ||
        !compile("ps", "ps_5_0", &p.value)) return false;
    Com<ID3D11VertexShader> vs;
    Com<ID3D11GeometryShader> gs;
    Com<ID3D11PixelShader> ps;
    OK(device->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs.value));
    OK(device->CreateGeometryShader(g->GetBufferPointer(), g->GetBufferSize(), nullptr, &gs.value));
    OK(device->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &ps.value));
    Com<ID3D11Texture2D> texture, staging;
    Com<ID3D11RenderTargetView> target;
    D3D11_TEXTURE2D_DESC desc{w,h,1,1,DXGI_FORMAT_R32G32B32A32_FLOAT,{1,0},
                              D3D11_USAGE_DEFAULT,D3D11_BIND_RENDER_TARGET,0,0};
    OK(device->CreateTexture2D(&desc, nullptr, &texture.value));
    OK(device->CreateRenderTargetView(texture.value, nullptr, &target.value));
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    OK(device->CreateTexture2D(&desc, nullptr, &staging.value));
    Com<ID3D11Buffer> cb;
    const D3D11_BUFFER_DESC buf{16,D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER,0,0,0};
    OK(device->CreateBuffer(&buf, nullptr, &cb.value));
    Com<ID3D11RasterizerState> rs;
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = raster.ScissorEnable = TRUE;
    OK(device->CreateRasterizerState(&raster, &rs.value));
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    ctx->VSSetShader(vs.value, nullptr, 0);
    ctx->GSSetShader(gs.value, nullptr, 0);
    ctx->GSSetConstantBuffers(0, 1, &cb.value);
    ctx->PSSetShader(ps.value, nullptr, 0);
    ctx->RSSetState(rs.value);
    ctx->OMSetRenderTargets(1, &target.value, nullptr);
    unsigned errors = 0, checks = 0;
    for (UINT views : {16u, 2u, 0u, 1u, 7u, 16u}) {
        for (UINT test = 0; test < 4; ++test) {
            const UINT rectangles = test == 1 ? views / 2 : views;
            D3D11_VIEWPORT vp[16]{};
            RECT rects[16]{};
            for (UINT i = 0; i < views; ++i) {
                const LONG x = (i % 4) * cellW, y = (i / 4) * cellH;
                vp[i] = {float(x),float(y),cellW,cellH,i/64.f,0.5f+i/32.f};
                rects[i] = {x + LONG(i % 5), y + 1, x + 61, y + 30 - LONG(i % 7)};
            }
            const float clear[] = {-1, -1, -1, -1};
            const struct { float depth, cut, padding[2]; } data{test == 2 ? 1.25f : 0.5f, test == 3 ? 0.5f : 0.f, {}};
            ctx->ClearRenderTargetView(target.value, clear);
            ctx->UpdateSubresource(cb.value, 0, nullptr, &data, 0, 0);
            ctx->RSSetViewports(views, views ? vp : nullptr);
            ctx->RSSetScissorRects(rectangles, rectangles ? rects : nullptr);
            ctx->Draw(16, 0);
            ctx->CopyResource(staging.value, texture.value);
            D3D11_MAPPED_SUBRESOURCE map{};
            OK(ctx->Map(staging.value, 0, D3D11_MAP_READ, 0, &map));
            for (LONG y = 0; y < LONG(h); ++y) {
                auto row = reinterpret_cast<const float*>(static_cast<const BYTE*>(map.pData) + y * map.RowPitch);
                for (LONG x = 0; x < LONG(w); ++x) {
                    const UINT i = x / cellW + 4 * (y / cellH);
                    const auto r = rects[i];
                    const float u = (x % cellW + 0.5f) / cellW, v = (y % cellH + 0.5f) / cellH;
                    const bool hit = i < rectangles && u >= data.cut && data.depth <= 1 &&
                                     x >= r.left && x < r.right && y >= r.top && y < r.bottom;
                    const float expected[] = {float(i + 1), (vp[i].MaxDepth + vp[i].MinDepth) / 2, u, v};
                    for (UINT c = 0; c < 4; ++c) {
                        const float want = (hit ? expected : clear)[c];
                        const float got = row[4*x+c];
                        if (!(std::abs(want - got) < 0.0001f)) {
                            if (errors++ < 5)
                                std::printf("views=%u case=%u x=%ld y=%ld c=%u got=%f expected=%f\n",
                                            views, test, x, y, c, got, want);
                            break;
                        }
                    }
                    ++checks;
                }
            }
            ctx->Unmap(staging.value, 0);
        }
    }
    std::printf("Viewport pixels %u mismatches %u\n", checks, errors);
    return !errors;
}
}
int main(int argc, char** argv) {
    const bool pass = run(argc > 1 && !std::strcmp(argv[1], "warp"));
    std::puts(pass ? "D3D11_VIEWPORTS_OK" : "D3D11_VIEWPORTS_FAIL");
    return pass ? 0 : 1;
}
