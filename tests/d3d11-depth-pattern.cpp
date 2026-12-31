// zig c++ -std=c++20 -target aarch64-windows-gnu -O2 -s d3d11-depth-pattern.cpp -o compare.exe -ld3d11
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
    std::printf("D3D11_DEPTH_PATTERN_FAIL %s HRESULT=%08lx\n", step, static_cast<unsigned long>(hr));
    return false;
}

constexpr char shaders[] = R"(
Texture2D<float> tex : register(t0);
Texture2DArray<float> layers : register(t1);
Texture2D<float> depth : register(t2);
SamplerComparisonState nearest : register(s0);
SamplerComparisonState filtered : register(s1);
SamplerComparisonState lastLevel : register(s2);

float4 vs(uint id : SV_VertexID) : SV_Position {
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0.5, 1);
}
float4 ps(float4 pos : SV_Position) : SV_Target {
    uint i = uint(pos.x);
    const float2 mid = float2(.5,.5);
    const float2 upper = float2(.25,.25);
    const float2 edge = float2(-.25,.25);
    const float2 opposite = float2(1.25,.25);
    if (i == 0) return float4(tex.SampleCmpLevelZero(nearest, upper, .375),tex.SampleCmpLevelZero(nearest,float2(.75,.25),.375),
                              tex.SampleCmpLevelZero(nearest,float2(.25,.75),.375),tex.SampleCmpLevelZero(nearest,float2(.75,.75),.375));
    if (i == 1) return tex.GatherCmp(nearest, mid, .375);
    if (i == 2) return tex.GatherCmp(nearest, mid, .375, int2(1,0));
    if (i == 3) return float4(tex.SampleCmpLevelZero(filtered,mid,.375), tex.SampleCmpLevelZero(filtered,mid,.125),
                              tex.SampleCmpLevelZero(filtered,mid,.875), tex.SampleCmpLevelZero(filtered,mid,.5));
    if (i == 4) return float4(tex.SampleCmpLevelZero(filtered,float2(.125,.25),.375),
                              tex.SampleCmpLevelZero(filtered,float2(0,.25),.375),
                              tex.SampleCmpLevelZero(filtered,edge,.375), tex.SampleCmpLevelZero(filtered,opposite,.375));
    if (i == 5) return float4(tex.SampleCmpLevelZero(nearest,upper,.375,int2(0,1)),
                              tex.SampleCmpLevelZero(nearest,upper,.375,int2(1,1)),
                              tex.SampleCmpLevelZero(nearest,upper,.375,int2(-2,0)),
                              tex.SampleCmpLevelZero(nearest,upper,.375,int2(3,0)));
    if (i == 6) return layers.GatherCmp(nearest,float3(mid,1),.375);
    if (i == 7) return float4(depth.SampleCmpLevelZero(nearest,edge,.375),depth.SampleCmpLevelZero(nearest,mid,.375),
                              depth.SampleCmpLevelZero(filtered,float2(0,.25),.375),depth.SampleCmpLevelZero(filtered,mid,.625));
    if (i == 8) return float4(tex.SampleCmp(nearest,upper,.375),tex.SampleCmp(filtered,mid,.375),
                              tex.SampleCmpLevelZero(lastLevel,upper,.375),tex.SampleCmp(lastLevel,upper,.375));
    return tex.GatherCmp(filtered,mid,.375,int2(-1,0));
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
    static constexpr UINT width = 10;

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

    bool draw(D3D11_COMPARISON_FUNC func, D3D11_TEXTURE_ADDRESS_MODE mode)
    {
        Com<ID3D11Texture2D> texture, layers, depth;
        Com<ID3D11ShaderResourceView> source, array, z;
        const float pixels[]{.125f, .375f, .625f, .875f};
        const float solid[]{.875f,.875f,.875f,.875f};
        const D3D11_SUBRESOURCE_DATA data[]{{pixels, 8, 0}, {solid,4,0}};
        D3D11_TEXTURE2D_DESC td{2,2,2,1,DXGI_FORMAT_R32_FLOAT,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE,0,0};
        if (!check(device->CreateTexture2D(&td,data,&texture.ptr),"texture") ||
            !check(device->CreateShaderResourceView(texture.ptr,nullptr,&source.ptr),"srv")) return false;
        td.ArraySize = 2;
        td.MipLevels = 1;
        const D3D11_SUBRESOURCE_DATA arrayData[]{{pixels,8,0},{solid,8,0}};
        if (!check(device->CreateTexture2D(&td,arrayData,&layers.ptr),"array") ||
            !check(device->CreateShaderResourceView(layers.ptr,nullptr,&array.ptr),"array srv")) return false;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R32_TYPELESS;
        td.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
        if (!check(device->CreateTexture2D(&td,nullptr,&depth.ptr),"depth")) return false;
        D3D11_DEPTH_STENCIL_VIEW_DESC ds{};
        ds.Format = DXGI_FORMAT_D32_FLOAT;
        ds.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        Com<ID3D11DepthStencilView> dsv;
        if (!check(device->CreateDepthStencilView(depth.ptr,&ds,&dsv.ptr),"dsv")) return false;
        context->ClearDepthStencilView(dsv.ptr,D3D11_CLEAR_DEPTH,.625f,0);
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_R32_FLOAT;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MipLevels = 1;
        if (!check(device->CreateShaderResourceView(depth.ptr,&sd,&z.ptr),"depth srv")) return false;
        ID3D11ShaderResourceView* views[]{source.ptr,array.ptr,z.ptr};
        context->PSSetShaderResources(0,3,views);
        D3D11_SAMPLER_DESC desc{};
        desc.AddressU = desc.AddressV = desc.AddressW = mode;
        desc.ComparisonFunc = func;
        desc.MaxAnisotropy = 1;
        desc.MaxLOD = D3D11_FLOAT32_MAX;
        for (auto& c : desc.BorderColor) c = .375f;
        Com<ID3D11SamplerState> nearest, filtered, last;
        desc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT;
        if (!check(device->CreateSamplerState(&desc,&nearest.ptr),"point")) return false;
        desc.MinLOD = desc.MaxLOD = 1;
        if (!check(device->CreateSamplerState(&desc,&last.ptr),"mip")) return false;
        desc.MinLOD = 0;
        desc.MaxLOD = D3D11_FLOAT32_MAX;
        desc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
        if (!check(device->CreateSamplerState(&desc,&filtered.ptr),"linear")) return false;
        ID3D11SamplerState* samplers[]{nearest.ptr,filtered.ptr,last.ptr};
        context->PSSetSamplers(0,3,samplers);
        context->OMSetRenderTargets(1, &target.ptr, nullptr);
        context->Draw(3, 0);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->CopyResource(staging.ptr, output.ptr);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (!check(context->Map(staging.ptr, 0, D3D11_MAP_READ, 0, &map), "readback")) return false;

        auto pass = [&](float v, float ref = .375f) -> float {
            switch (func) {
            case D3D11_COMPARISON_NEVER: return 0;
            case D3D11_COMPARISON_LESS: return ref<v;
            case D3D11_COMPARISON_EQUAL: return ref==v;
            case D3D11_COMPARISON_LESS_EQUAL: return ref<=v;
            case D3D11_COMPARISON_GREATER: return ref>v;
            case D3D11_COMPARISON_NOT_EQUAL: return ref!=v;
            case D3D11_COMPARISON_GREATER_EQUAL: return ref>=v;
            default: return 1;
            }
        };
        const float a=pass(.125f), b=pass(.375f), c=pass(.625f), d=pass(.875f);
        const bool border = mode == D3D11_TEXTURE_ADDRESS_BORDER;
        const bool wrap = mode == D3D11_TEXTURE_ADDRESS_WRAP;
        const bool mirror = mode == D3D11_TEXTURE_ADDRESS_MIRROR;
        const float left=wrap||border ? b : a, right=wrap ? a : b;
        const float left2=border||mirror||mode==D3D11_TEXTURE_ADDRESS_MIRROR_ONCE ? b : a;
        const float right2=mirror ? a : b;
        const float lowerLeft=border ? b : wrap ? d : c, lowerRight=border ? b : wrap ? c : d;
        auto mid = [&](float ref) { return .25f*(pass(.125f,ref)+pass(.375f,ref)+pass(.625f,ref)+pass(.875f,ref)); };
        const float e = border ? b : c;
        const Color expected[width]{
            {a,b,c,d}, {c,d,b,a}, {d,lowerRight,right,b}, {mid(.375f),mid(.125f),mid(.875f),mid(.5f)},
            {.25f*left+.75f*a,.5f*(left+a),left,right}, {c,d,left2,right2}, {d,d,d,d},
            {e,c,.5f*(e+c),pass(.625f,.625f)}, {a,mid(.375f),d,d}, {lowerLeft,c,a,left}};
        bool ok = true;
        std::printf("compare=%d mode=%d ", int(func), int(mode));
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
    for (int f=1; f<=8; ++f) ok &= probe.draw(D3D11_COMPARISON_FUNC(f), D3D11_TEXTURE_ADDRESS_BORDER);
    for (int a=1; a<=5; ++a) if (a != 4) ok &= probe.draw(D3D11_COMPARISON_LESS_EQUAL, D3D11_TEXTURE_ADDRESS_MODE(a));
    std::puts(ok ? "D3D11_DEPTH_PATTERN_OK" : "D3D11_DEPTH_PATTERN_FAIL");
    return ok ? 0 : 1;
}
