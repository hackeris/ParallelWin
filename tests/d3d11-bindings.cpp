// Compile with -ld3d11 -ld3dcompiler_47 -luuid. Pass "warp" for a reference run.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstring>
#include <cmath>

namespace {
template <class T> struct Com {
    T *ptr = nullptr;
    void reset() {
        if (ptr) ptr->Release();
        ptr = nullptr;
    }
    ~Com() { reset(); }
    T *operator->() const { return ptr; }
};
#define TRY(expr)                                                                                                    \
    do {                                                                                                             \
        const HRESULT hr_ = (expr);                                                                                  \
        if (FAILED(hr_)) {                                                                                           \
            std::printf("line %d failed %08lx\n", __LINE__, (unsigned long)hr_);                                     \
            return false;                                                                                            \
        }                                                                                                            \
    } while (0)
constexpr UINT N = 128;
constexpr UINT width = N * 8, height = 8;
constexpr char source[] = R"(
struct V { float4 p : SV_Position; float g : G; };
V vertex(float2 position : P, float value : C) { V o; o.p=float4(position,0.25,1); o.g=value; return o; }
Texture2D tex : register(t2);
SamplerState smp : register(s2);
cbuffer Color : register(b0) { float4 tint; };
float4 sampled(V v) : SV_Target { return float4(tex.Sample(smp,float2(1.25,0.5)).r, v.g, tint.x, 1); }
float4 solid(V v) : SV_Target { return float4(0.25, v.g, tint.x, 1); }
)";
bool test(bool warp) {
    Com<ID3D11Device> d;
    Com<ID3D11DeviceContext> c;
    TRY(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                          D3D11_SDK_VERSION, &d.ptr, nullptr, &c.ptr));
    Com<ID3D11DeviceContext1> c1;
    c->QueryInterface(__uuidof(ID3D11DeviceContext1), reinterpret_cast<void **>(&c1.ptr));
    Com<ID3DBlob> code;
    TRY(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "vertex", "vs_5_0", 0, 0, &code.ptr,
                   nullptr));
    Com<ID3D11VertexShader> vs;
    TRY(d->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs.ptr));
    D3D11_INPUT_ELEMENT_DESC input[] = {{"P", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0},
                                        {"C", 0, DXGI_FORMAT_R32_FLOAT, 0, 8}};
    Com<ID3D11InputLayout> layout;
    TRY(d->CreateInputLayout(input, 2, code->GetBufferPointer(), code->GetBufferSize(), &layout.ptr));
    Com<ID3D11PixelShader> ps[2];
    for (int i = 0; i < 2; ++i) {
        code.reset();
        TRY(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, i ? "solid" : "sampled", "ps_5_0", 0, 0,
                       &code.ptr, nullptr));
        TRY(d->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &ps[i].ptr));
    }
    D3D11_TEXTURE2D_DESC t{
        width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    Com<ID3D11Texture2D> target, staging, depth;
    Com<ID3D11RenderTargetView> rtv;
    Com<ID3D11DepthStencilView> dsv;
    TRY(d->CreateTexture2D(&t, nullptr, &target.ptr));
    TRY(d->CreateRenderTargetView(target.ptr, nullptr, &rtv.ptr));
    t.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    t.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    TRY(d->CreateTexture2D(&t, nullptr, &depth.ptr));
    TRY(d->CreateDepthStencilView(depth.ptr, nullptr, &dsv.ptr));
    t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    t.BindFlags = 0;
    t.Usage = D3D11_USAGE_STAGING;
    t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    TRY(d->CreateTexture2D(&t, nullptr, &staging.ptr));
    t.Width = 2;
    t.Height = 1;
    t.Usage = D3D11_USAGE_IMMUTABLE;
    t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    t.CPUAccessFlags = 0;
    Com<ID3D11ShaderResourceView> texture[2];
    Com<ID3D11SamplerState> sampler[2];
    Com<ID3D11DepthStencilState> z[2];
    for (int i = 0; i < 2; ++i) {
        const unsigned values[] = {0xff000000u + UINT(17 + 80 * i), 0xff000000u + UINT(31 + 80 * i)};
        D3D11_SUBRESOURCE_DATA data{values, 8};
        Com<ID3D11Texture2D> tex;
        TRY(d->CreateTexture2D(&t, &data, &tex.ptr));
        TRY(d->CreateShaderResourceView(tex.ptr, nullptr, &texture[i].ptr));
        D3D11_SAMPLER_DESC s{};
        s.AddressU = s.AddressV = s.AddressW = i ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;
        s.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        s.MaxLOD = 16;
        s.MaxAnisotropy = 1;
        s.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
        TRY(d->CreateSamplerState(&s, &sampler[i].ptr));
        D3D11_DEPTH_STENCIL_DESC ds{};
        ds.DepthEnable = TRUE;
        ds.DepthFunc = i ? D3D11_COMPARISON_GREATER : D3D11_COMPARISON_LESS;
        ds.StencilEnable = TRUE;
        ds.StencilReadMask = 255;
        ds.FrontFace = ds.BackFace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP,
                                      D3D11_COMPARISON_EQUAL};
        TRY(d->CreateDepthStencilState(&ds, &z[i].ptr));
    }
    D3D11_RASTERIZER_DESC r{};
    r.FillMode = D3D11_FILL_SOLID;
    r.CullMode = D3D11_CULL_NONE;
    r.ScissorEnable = TRUE;
    r.DepthClipEnable = TRUE;
    Com<ID3D11RasterizerState> raster;
    TRY(d->CreateRasterizerState(&r, &raster.ptr));
    const UINT strides[] = {12, 16, 16}, bases[] = {0, 48, 112};
    unsigned char bytes[160]{};
    for (UINT b = 0; b < 3; ++b)
        for (UINT v = 0; v < 3; ++v) {
            const float p[] = {v == 1 ? 3.f : -1.f, v == 2 ? 3.f : -1.f, float(24 + 80 * b) / 255.f};
            std::memcpy(bytes + bases[b] + strides[b] * v, p, sizeof p);
        }
    D3D11_BUFFER_DESC bd{sizeof bytes, D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER};
    D3D11_SUBRESOURCE_DATA data{bytes};
    Com<ID3D11Buffer> vertices, constants;
    TRY(d->CreateBuffer(&bd, &data, &vertices.ptr));
    bd = {512, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE};
    TRY(d->CreateBuffer(&bd, nullptr, &constants.ptr));
    const float black[4]{};
    c->ClearRenderTargetView(rtv.ptr, black);
    c->ClearDepthStencilView(dsv.ptr, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, .5f, 5);
    unsigned char expected[N][4]{};
    for (UINT i = 0; i < N; ++i) {
        const UINT vertex = i % 3, view = (i / 2) & 1, smp = (i / 4) & 1, flat = (i / 5) % 3 == 1;
        const UINT reject = i % 9 == 7, ref = i % 11 == 9 ? 7 : 5;
        const D3D11_VIEWPORT vp{float(i * 8), 0, 8, 8, 0, 1};
        const D3D11_RECT rect{LONG(i * 8 + (i & 1) * 4), 0, LONG(i * 8 + (i & 1) * 4 + 4), 8};
        const UINT first = 16, count = 16;
        const bool partial = c1.ptr && (i % 4 < 2);
        D3D11_MAPPED_SUBRESOURCE m{};
        TRY(c->Map(constants.ptr, 0, D3D11_MAP_WRITE_DISCARD, 0, &m));
        const float base = float(128 + i) / 255.f, next = float(127 - i) / 255.f;
        std::memcpy(m.pData, &base, 4);
        std::memcpy(static_cast<char *>(m.pData) + 256, &next, 4);
        c->Unmap(constants.ptr, 0);
        for (int repeat = 0; repeat < 2; ++repeat) {
            c->IASetInputLayout(layout.ptr);
            c->IASetVertexBuffers(0, 1, &vertices.ptr, &strides[vertex], &bases[vertex]);
            c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            c->OMSetRenderTargets(1, &rtv.ptr, dsv.ptr);
            c->OMSetDepthStencilState(z[reject].ptr, ref);
            c->VSSetShader(vs.ptr, nullptr, 0);
            c->PSSetShader(ps[flat].ptr, nullptr, 0);
            c->VSSetShaderResources(2, 1, &texture[view].ptr);
            c->PSSetShaderResources(2, 1, &texture[view].ptr);
            c->PSSetSamplers(2, 1, &sampler[smp].ptr);
            if (partial)
                c1->PSSetConstantBuffers1(0, 1, &constants.ptr, &first, &count);
            else
                c->PSSetConstantBuffers(0, 1, &constants.ptr);
            c->RSSetState(raster.ptr);
            c->RSSetViewports(1, &vp);
            c->RSSetScissorRects(1, &rect);
        }
        c->Draw(3, 0);
        if (i % 33 == 21) c->Flush();
        if (!reject && ref == 5) {
            expected[i][0] = flat ? 64 : 17 + 80 * view + 14 * smp;
            expected[i][1] = 24 + 80 * vertex;
            expected[i][2] = partial ? 127 - i : 128 + i;
            expected[i][3] = 255;
        }
    }
    c->CopyResource(staging.ptr, target.ptr);
    D3D11_MAPPED_SUBRESOURCE m{};
    TRY(c->Map(staging.ptr, 0, D3D11_MAP_READ, 0, &m));
    UINT misses = 0;
    for (UINT i = 0; i < N; ++i)
        for (UINT half = 0; half < 2; ++half) {
            auto p = static_cast<const unsigned char *>(m.pData) + 4 * m.RowPitch + (8 * i + 4 * half + 1) * 4;
            const unsigned char zero[4]{};
            const auto *e = (i & 1) == half ? expected[i] : zero;
            bool bad = false;
            for (int j = 0; j < 4; ++j)
                bad |= std::abs(int(p[j]) - int(e[j])) > 1;
            if (bad && misses++ < 10)
                std::printf("draw %u half %u got=%u,%u,%u,%u expected=%u,%u,%u,%u\n", i, half, p[0], p[1], p[2], p[3],
                            e[0], e[1], e[2], e[3]);
        }
    c->Unmap(staging.ptr, 0);
    std::printf("context1=%d tests=%u misses=%u\n", !!c1.ptr, N * 2, misses);
    return !misses;
}
} // namespace
int main(int argc, char **argv) {
    bool ok = test(argc == 2 && !std::strcmp(argv[1], "warp"));
    std::puts(ok ? "D3D11_BINDINGS_OK" : "D3D11_BINDINGS_FAIL");
    return ok ? 0 : 1;
}
