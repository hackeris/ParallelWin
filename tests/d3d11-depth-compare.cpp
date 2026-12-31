// zig c++ -std=c++20 -target aarch64-windows-gnu -O2 -s d3d11-depth-compare.cpp -o compare.exe -ld3d11
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {
template<class T> struct Com {
    T* ptr = nullptr;
    ~Com() { if (ptr) ptr->Release(); }
    T* operator->() const { return ptr; }
};

bool check(HRESULT hr, const char* step)
{
    if (SUCCEEDED(hr)) return true;
    std::printf("D3D11_DEPTH_COMPARE_FAIL %s HRESULT=%08lx\n", step, static_cast<unsigned long>(hr));
    return false;
}

constexpr char shaders[] = R"(
Texture2D<float> tex : register(t0);
SamplerComparisonState nearest : register(s0);
SamplerComparisonState shadowSampler : register(s1);
SamplerState ordinary : register(s2);

float4 vs(uint id : SV_VertexID) : SV_Position {
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0.5, 1);
}

float4 ps(float4 pos : SV_Position) : SV_Target {
    uint i = uint(pos.x);
    const float2 mid = float2(.5, .5);
    const float2 edge = float2(-1, .5);
    if (i == 0) return float4(tex.SampleCmpLevelZero(nearest, mid, .625), tex.SampleCmpLevelZero(nearest, mid, .875),
                              tex.SampleCmpLevelZero(shadowSampler, mid, .625), tex.SampleCmpLevelZero(shadowSampler, mid, .875));
    if (i == 1) return tex.GatherCmp(nearest, mid, .625);
    if (i == 2) return tex.GatherCmp(nearest, mid, .875);
    if (i == 3) return tex.GatherRed(ordinary, mid);
    if (i == 4) return float4(tex.Load(int3(1,1,0)), tex.Load(int3(-1,0,0)), tex.Load(int3(2,0,0)), tex.Load(int3(0,2,0)));
    if (i == 5) return float4(tex.Load(int3(0,1,0),int2(1,0)), tex.Load(int3(0,0,0),int2(0,-1)),
                              tex.Load(int3(1,1,0),int2(1,0)), tex.Load(int3(0,1,0),int2(0,1)));
    if (i == 6) return float4(tex.SampleCmpLevelZero(nearest, edge, .125), tex.SampleCmpLevelZero(nearest, edge, .5),
                              tex.SampleCmpLevelZero(shadowSampler, edge, .125), tex.SampleCmpLevelZero(shadowSampler, edge, .5));
    if (i == 7) return tex.GatherCmp(nearest, edge, .125);
    if (i == 8) return tex.GatherCmp(nearest, edge, .5);
    if (i == 9) return float4(tex.SampleCmpLevelZero(shadowSampler, float2(0,.5), .125),
                              tex.SampleCmpLevelZero(shadowSampler, float2(0,.5), .5),
                              tex.SampleCmpLevelZero(shadowSampler, float2(0,.5), .875), 1);
    return tex.SampleLevel(ordinary, mid, 0);
}
)";

using Color = std::array<float,4>;
struct Probe {
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    Com<ID3D11Texture2D> output, staging;
    Com<ID3D11RenderTargetView> target;
    Com<ID3D11VertexShader> vs;
    Com<ID3D11PixelShader> ps;
    static constexpr UINT width = 11;

    bool init(D3D_DRIVER_TYPE driver)
    {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        if (!check(D3D11CreateDevice(nullptr, driver, nullptr, 0, &level, 1, D3D11_SDK_VERSION,
                                     &device.ptr, nullptr, &context.ptr), "device")) return false;
        const auto dll = LoadLibraryW(L"d3dcompiler_47.dll");
        const auto compile = dll ? reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(dll, "D3DCompile")) : nullptr;
        if (!compile) return check(HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND), "D3DCompile");
        Com<ID3DBlob> vertex, pixel;
        auto build = [&](const char* name, const char* profile, ID3DBlob** result) {
            Com<ID3DBlob> log;
            const auto status = compile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr, name, profile,
                                        0, 0, result, &log.ptr);
            if (log.ptr) std::printf("%s %s\n", profile, static_cast<const char*>(log->GetBufferPointer()));
            return check(status, profile);
        };
        if (!build("vs", "vs_5_0", &vertex.ptr) || !build("ps", "ps_5_0", &pixel.ptr) ||
            !check(device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, &vs.ptr), "vs") ||
            !check(device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, &ps.ptr), "ps")) return false;

        D3D11_TEXTURE2D_DESC desc{width, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                  D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
        if (!check(device->CreateTexture2D(&desc, nullptr, &output.ptr), "output") ||
            !check(device->CreateRenderTargetView(output.ptr, nullptr, &target.ptr), "target")) return false;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (!check(device->CreateTexture2D(&desc, nullptr, &staging.ptr), "staging")) return false;
        const D3D11_VIEWPORT viewport{0, 0, float(width), 1, 0, 1};
        context->RSSetViewports(1, &viewport);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs.ptr, nullptr, 0);
        context->PSSetShader(ps.ptr, nullptr, 0);
        return true;
    }

    bool draw(const char* name, DXGI_FORMAT resource, DXGI_FORMAT sampled, DXGI_FORMAT depth, float border)
    {
        Com<ID3D11Texture2D> texture;
        Com<ID3D11ShaderResourceView> source;
        const float pixels[]{.75f, .75f, .75f, .75f};
        const D3D11_SUBRESOURCE_DATA data{pixels, sizeof(float) * 2, 0};
        D3D11_TEXTURE2D_DESC td{2, 2, 1, 1, resource, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        if (depth != DXGI_FORMAT_UNKNOWN) td.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
        if (!check(device->CreateTexture2D(&td, depth == DXGI_FORMAT_UNKNOWN ? &data : nullptr, &texture.ptr), "texture")) return false;
        if (depth != DXGI_FORMAT_UNKNOWN) {
            D3D11_DEPTH_STENCIL_VIEW_DESC ds{};
            ds.Format = depth;
            ds.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
            Com<ID3D11DepthStencilView> dsv;
            if (!check(device->CreateDepthStencilView(texture.ptr, &ds, &dsv.ptr), "dsv")) return false;
            context->ClearDepthStencilView(dsv.ptr, D3D11_CLEAR_DEPTH, .75f, 0);
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = sampled;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MipLevels = 1;
        if (!check(device->CreateShaderResourceView(texture.ptr, &sd, &source.ptr), "srv")) return false;
        context->PSSetShaderResources(0, 1, &source.ptr);
        D3D11_SAMPLER_DESC desc{};
        desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
        desc.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
        desc.MaxAnisotropy = 1;
        desc.MaxLOD = D3D11_FLOAT32_MAX;
        for (auto& c : desc.BorderColor) c = border;
        Com<ID3D11SamplerState> nearest, filtered, ordinary;
        desc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT;
        if (!check(device->CreateSamplerState(&desc, &nearest.ptr), "point sampler")) return false;
        desc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
        if (!check(device->CreateSamplerState(&desc, &filtered.ptr), "shadowSampler sampler")) return false;
        desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        if (!check(device->CreateSamplerState(&desc, &ordinary.ptr), "ordinary sampler")) return false;
        ID3D11SamplerState* samplers[]{nearest.ptr, filtered.ptr, ordinary.ptr};
        context->PSSetSamplers(0, 3, samplers);
        context->OMSetRenderTargets(1, &target.ptr, nullptr);
        context->Draw(3, 0);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->CopyResource(staging.ptr, output.ptr);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (!check(context->Map(staging.ptr, 0, D3D11_MAP_READ, 0, &map), "readback")) return false;

        const float a = border >= .125f, b = border >= .5f;
        const Color expected[width]{{1,0,1,0}, {1,1,1,1}, {}, {.75f,.75f,.75f,.75f}, {.75f,0,0,0}, {.75f,0,0,0},
            {a,b,a,b}, {a,a,a,a}, {b,b,b,b}, {(.5f + a*.5f), (.5f + b*.5f), border >= .875f ? .5f : 0.f,1}, {.75f,.75f,.75f,.75f}};
        bool ok = true;
        std::printf("%s border=%.3f ", name, border);
        for (UINT i = 0; i < width; ++i) {
            const BYTE* value = static_cast<const BYTE*>(map.pData) + i * 4;
            bool same = true;
            for (UINT c = 0; c < 4; ++c) {
                const long want = std::lround(255 * expected[i][c]);
                if (std::abs(want - value[c]) > 1) same = false;
            }
            if (!same) std::printf("[%u]=%02x%02x%02x%02x ", i, value[0], value[1], value[2], value[3]);
            ok &= same;
        }
        std::puts(ok ? "OK" : "FAIL");
        context->Unmap(staging.ptr, 0);
        return ok;
    }
};
}

int main(int argc, char** argv)
{
    Probe probe;
    const bool warp = argc == 2 && std::strcmp(argv[1], "warp") == 0;
    if (!probe.init(warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE)) return 2;
    bool ok = true;
    for (float border : {0.f, 1.f, .25f, .75f}) {
        ok &= probe.draw("D32", DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_D32_FLOAT, border);
        ok &= probe.draw("D16", DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_D16_UNORM, border);
        ok &= probe.draw("D24S8", DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, border);
        ok &= probe.draw("R32", DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_UNKNOWN, border);
    }
    std::puts(ok ? "D3D11_DEPTH_COMPARE_OK" : "D3D11_DEPTH_COMPARE_FAIL");
    return ok ? 0 : 1;
}
