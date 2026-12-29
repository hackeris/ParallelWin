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
    std::printf("D3D11_BORDER_FAIL %s HRESULT=%08lx\n", step, static_cast<unsigned long>(hr));
    return false;
}

constexpr char shaders[] = R"(
Texture2D<float4> tex : register(t0);
SamplerState pointSampler : register(s0);
SamplerState linearSampler : register(s1);

float4 vs(uint id : SV_VertexID) : SV_Position {
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0.5, 1);
}

float4 ps(float4 pos : SV_Position) : SV_Target {
    uint i = uint(pos.x);
    if (i < 2) return tex.SampleLevel(pointSampler, float2(i == 0 ? -.75 : .375, .5), 0);
    if (i == 2) return tex.SampleLevel(linearSampler, float2(-.75, .5), 0);
    if (i == 3) return tex.SampleLevel(linearSampler, float2(0, .5), 0);
    if (i == 4) return tex.SampleLevel(linearSampler, float2(.375, .5), 0);
    if (i == 5) return tex.SampleGrad(linearSampler, float2(1, .5), float2(.1, 0), float2(0, .1));
    if (i == 6) return tex.SampleLevel(linearSampler, float2(0, 0), 0);
    if (i == 7) return tex.SampleLevel(pointSampler, float2(.25, .5), 0, int2(-1, 0)).wzyx;
    return tex.GatherGreen(pointSampler, float2(-1, .5));
}
)";

using Color = std::array<float, 4>;
constexpr Color red{1, 0, 0, 1}, blue{0, 0, 1, 1};
Color mix(Color a, Color b, float weight)
{
    for (unsigned i = 0; i < 4; ++i) a[i] = a[i] * (1 - weight) + b[i] * weight;
    return a;
}

struct Probe {
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    Com<ID3D11Texture2D> texture, output, staging;
    Com<ID3D11ShaderResourceView> source;
    Com<ID3D11RenderTargetView> target;
    Com<ID3D11VertexShader> vs;
    Com<ID3D11PixelShader> ps;
    static constexpr UINT width = 9;

    bool init(D3D_DRIVER_TYPE driver)
    {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        if (!check(D3D11CreateDevice(nullptr, driver, nullptr, 0, &level, 1, D3D11_SDK_VERSION,
                                     &device.ptr, nullptr, &context.ptr), "device")) return false;
        const auto dll = LoadLibraryW(L"d3dcompiler_47.dll");
        const auto compile = dll ? reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(dll, "D3DCompile")) : nullptr;
        if (!compile) return check(HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND), "D3DCompile");
        Com<ID3DBlob> vertex, pixel;
        if (!check(compile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr,
                           "vs", "vs_5_0", 0, 0, &vertex.ptr, nullptr), "compile vs") ||
            !check(compile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr,
                           "ps", "ps_5_0", 0, 0, &pixel.ptr, nullptr), "compile ps") ||
            !check(device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, &vs.ptr), "vs") ||
            !check(device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, &ps.ptr), "ps")) return false;

        const BYTE pixels[] = {255, 0, 0, 255, 0, 0, 255, 255};
        const D3D11_SUBRESOURCE_DATA data{pixels, sizeof(pixels), 0};
        D3D11_TEXTURE2D_DESC desc{2, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                  D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        if (!check(device->CreateTexture2D(&desc, &data, &texture.ptr), "texture") ||
            !check(device->CreateShaderResourceView(texture.ptr, nullptr, &source.ptr), "srv")) return false;
        desc.Width = width;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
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
        context->PSSetShaderResources(0, 1, &source.ptr);
        return true;
    }

    bool draw(const char* name, Color point, Color linear)
    {
        D3D11_SAMPLER_DESC desc{};
        desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
        desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
        desc.MaxAnisotropy = 1;
        desc.MaxLOD = D3D11_FLOAT32_MAX;
        Com<ID3D11SamplerState> nearest, filtered;
        desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        std::copy(point.begin(), point.end(), desc.BorderColor);
        if (!check(device->CreateSamplerState(&desc, &nearest.ptr), "point sampler")) return false;
        desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        std::copy(linear.begin(), linear.end(), desc.BorderColor);
        if (!check(device->CreateSamplerState(&desc, &filtered.ptr), "linear sampler")) return false;
        ID3D11SamplerState* samplers[]{nearest.ptr, filtered.ptr};
        context->PSSetSamplers(0, 2, samplers);
        context->OMSetRenderTargets(1, &target.ptr, nullptr);
        context->Draw(3, 0);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->CopyResource(staging.ptr, output.ptr);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (!check(context->Map(staging.ptr, 0, D3D11_MAP_READ, 0, &map), "readback")) return false;

        const Color expected[width]{point, red, linear, mix(red, linear, .5f), mix(red, blue, .25f),
                                    mix(blue, linear, .5f), mix(red, linear, .75f),
                                    {point[3], point[2], point[1], point[0]}, {point[1], point[1], point[1], point[1]}};
        bool ok = true;
        for (UINT i = 0; i < width; ++i) {
            const BYTE* value = static_cast<const BYTE*>(map.pData) + i * 4;
            for (UINT c = 0; c < 4; ++c) {
                const long want = std::lround(255 * expected[i][c]);
                if (std::abs(want - value[c]) > 1) {
                    std::printf("%s pixel %u channel %u got %u expected %ld\n", name, i, c, value[c], want);
                    ok = false;
                    break;
                }
            }
        }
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
    const Color green{.25f, .75f, .5f, 1}, pink{1, .5f, .75f, .25f};
    bool ok = probe.draw("standard", {0, 0, 0, 0}, {1, 1, 1, 1});
    ok &= probe.draw("custom", green, pink);
    ok &= probe.draw("rebind", pink, green);
    ok &= probe.draw("mixed", {0, 0, 0, 1}, pink);
    ok &= probe.draw("restore", {1, 1, 1, 1}, {0, 0, 0, 0});
    std::puts(ok ? "D3D11_BORDER_OK" : "D3D11_BORDER_FAIL");
    return ok ? 0 : 1;
}
