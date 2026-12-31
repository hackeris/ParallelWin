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
template<typename T> struct Com {
    T* ptr = nullptr;
    ~Com() { if (ptr) ptr->Release(); }
    T* operator->() const { return ptr; }
};

bool check(HRESULT hr, const char* step)
{
    if (SUCCEEDED(hr)) return true;
    std::printf("D3D11_DUAL_SOURCE_FAIL %s HRESULT=%08lx\n", step, static_cast<unsigned long>(hr));
    return false;
}

using Color = std::array<float, 4>;
constexpr Color clear{0.125f, 0.25f, 0.375f, 0.625f};
constexpr Color source[] = {{0.25f, 0.5f, 0.125f, 0.25f}, {0.375f, 0.125f, 0.5f, 0.375f}};
constexpr Color second[] = {{0.5f, 0.25f, 0.75f, 0.5f}, {0.25f, 0.75f, 0.5f, 0.25f}};

constexpr char shaders[] = R"(
struct Vertex { float4 position : SV_Position; nointerpolation float second : TEXCOORD0; };
Vertex vs(uint id : SV_VertexID, uint instance : SV_InstanceID) {
    Vertex v;
    v.second = id >= 3 ? 1 : instance * 2;
    if (id >= 3) id -= 3;
    v.position = float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0, 1);
    return v;
}
struct Outputs { float4 color : SV_Target0; float4 weight : SV_Target1; };
Outputs ps(Vertex v, uint primitive : SV_PrimitiveID) {
    Outputs p;
    p.color = v.second == 0 ? float4(.25, .5, .125, .25) : float4(.375, .125, .5, .375);
    p.weight = v.second == 0 ? float4(.5, .25, .75, .5) : float4(.25, .75, .5, .25);
    // Vertex and primitive IDs advance together for the list. The
    // instanced draw starts at primitive zero again for each instance.
    if (v.second + primitive != 0 && v.second + primitive != 2) p.color = float4(1,0,1,1);
    return p;
}
)";

bool make_shaders(ID3D11Device* device, ID3D11VertexShader** vs, ID3D11PixelShader** ps)
{
    static const auto dll = LoadLibraryW(L"d3dcompiler_47.dll");
    const auto compile = dll ? reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(dll, "D3DCompile")) : nullptr;
    if (!compile) return check(HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND), "D3DCompile");
    Com<ID3DBlob> vertex, pixel;
    return check(compile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr,
                                  "vs", "vs_5_0", 0, 0, &vertex.ptr, nullptr), "compile vertex shader") &&
        check(compile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr,
                      "ps", "ps_5_0", 0, 0, &pixel.ptr, nullptr), "compile pixel shader") &&
        check(device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, vs), "create vertex shader") &&
        check(device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, ps), "create pixel shader");
}

float factor(D3D11_BLEND mode, int channel, int primitive, const Color& constant)
{
    switch (mode) {
    case D3D11_BLEND_ONE: return 1;
    case D3D11_BLEND_SRC1_COLOR: return second[primitive][channel];
    case D3D11_BLEND_INV_SRC1_COLOR: return 1 - second[primitive][channel];
    case D3D11_BLEND_SRC1_ALPHA: return second[primitive][3];
    case D3D11_BLEND_INV_SRC1_ALPHA: return 1 - second[primitive][3];
    case D3D11_BLEND_BLEND_FACTOR: return constant[channel];
    default: return 0;
    }
}

int unorm(float channel, bool srgb)
{
    channel = std::clamp(channel, 0.f, 1.f);
    if (srgb) channel = channel <= 0.0031308f ? channel * 12.92f : 1.055f * std::pow(channel, 1.f / 2.4f) - 0.055f;
    return int(std::lround(channel * 255.f));
}

float color_value(int stored, bool srgb)
{
    const float value = stored / 255.f;
    if (!srgb) return value;
    return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
}

std::array<int, 4> expected(const D3D11_RENDER_TARGET_BLEND_DESC& blend, const Color& constant, bool srgb)
{
    std::array<int, 4> stored{};
    for (int channel = 0; channel < 4; ++channel) stored[channel] = unorm(clear[channel], srgb && channel != 3);
    for (int primitive = 0; primitive < 2; ++primitive) {
        for (int channel = 0; channel < 4; ++channel) {
            if (!(blend.RenderTargetWriteMask & (1 << channel))) continue;
            const bool alpha = channel == 3;
            const auto op = alpha ? blend.BlendOpAlpha : blend.BlendOp;
            const float src = source[primitive][channel] * factor(alpha ? blend.SrcBlendAlpha : blend.SrcBlend, channel, primitive, constant);
            const float dst = color_value(stored[channel], srgb && !alpha) *
                factor(alpha ? blend.DestBlendAlpha : blend.DestBlend, channel, primitive, constant);
            stored[channel] = unorm(op == D3D11_BLEND_OP_REV_SUBTRACT ? dst - src : src + dst, srgb && !alpha);
        }
    }
    return stored;
}

bool probe(ID3D11Device* device, ID3D11DeviceContext* context, DXGI_FORMAT format)
{
    constexpr UINT side = 8;
    const bool srgb = format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    const bool bgra = format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = side;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = format;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    Com<ID3D11Texture2D> color, staging;
    Com<ID3D11RenderTargetView> target;
    if (!check(device->CreateTexture2D(&desc, nullptr, &color.ptr), "create color") ||
        !check(device->CreateRenderTargetView(color.ptr, nullptr, &target.ptr), "create render target")) return false;
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!check(device->CreateTexture2D(&desc, nullptr, &staging.ptr), "create staging")) return false;
    const D3D11_VIEWPORT viewport{0, 0, side, side, 0, 1};
    context->RSSetViewports(1, &viewport);
    context->OMSetRenderTargets(1, &target.ptr, nullptr);
    const unsigned short indices[] = {0, 1, 2, 3, 4, 5};
    D3D11_BUFFER_DESC index_desc{};
    index_desc.ByteWidth = sizeof(indices);
    index_desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA data{indices};
    Com<ID3D11Buffer> index;
    if (!check(device->CreateBuffer(&index_desc, &data, &index.ptr), "create index buffer")) return false;
    context->IASetIndexBuffer(index.ptr, DXGI_FORMAT_R16_UINT, 0);
    constexpr D3D11_RENDER_TARGET_BLEND_DESC cases[] = {
        {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_SRC1_COLOR, D3D11_BLEND_OP_ADD,
         D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC1_ALPHA, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL},
        {TRUE, D3D11_BLEND_SRC1_COLOR, D3D11_BLEND_INV_SRC1_COLOR, D3D11_BLEND_OP_ADD,
         D3D11_BLEND_SRC1_ALPHA, D3D11_BLEND_ONE, D3D11_BLEND_OP_REV_SUBTRACT, D3D11_COLOR_WRITE_ENABLE_ALL},
        {TRUE, D3D11_BLEND_BLEND_FACTOR, D3D11_BLEND_SRC1_COLOR, D3D11_BLEND_OP_ADD,
         D3D11_BLEND_SRC1_ALPHA, D3D11_BLEND_BLEND_FACTOR, D3D11_BLEND_OP_ADD,
         D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_BLUE | D3D11_COLOR_WRITE_ENABLE_ALPHA},
    };
    constexpr Color constants[] = {{0.25f, 0.5f, 0.75f, 1.f}, {0.75f, 0.5f, 0.25f, 0.5f}};
    for (UINT test = 0; test < std::size(cases); ++test) {
        D3D11_BLEND_DESC blend_desc{};
        blend_desc.RenderTarget[0] = cases[test];
        Com<ID3D11BlendState> blend;
        if (!check(device->CreateBlendState(&blend_desc, &blend.ptr), "create blend state")) return false;
        for (const auto& constant : constants) {
            for (UINT draw = 0; draw < 4; ++draw) {
                context->ClearRenderTargetView(target.ptr, clear.data());
                context->OMSetBlendState(blend.ptr, constant.data(), ~0u);
                switch (draw) {
                case 0: context->Draw(6, 0); break;
                case 1: context->DrawIndexed(6, 0, 0); break;
                case 2: context->DrawInstanced(3, 2, 0, 0); break;
                case 3: context->DrawIndexedInstanced(3, 2, 0, 0, 0); break;
                }
                context->CopyResource(staging.ptr, color.ptr);
                D3D11_MAPPED_SUBRESOURCE map{};
                if (!check(context->Map(staging.ptr, 0, D3D11_MAP_READ, 0, &map), "map color")) return false;
                const auto want = expected(cases[test], constant, srgb);
                for (UINT y = 0; y < side; ++y) {
                    const auto* row = static_cast<const unsigned char*>(map.pData) + y * map.RowPitch;
                    for (UINT x = 0; x < side; ++x) {
                        std::array<int, 4> pixel{row[4 * x], row[4 * x + 1], row[4 * x + 2], row[4 * x + 3]};
                        if (bgra) std::swap(pixel[0], pixel[2]);
                        for (UINT channel = 0; channel < 4; ++channel) {
                            if (std::abs(pixel[channel] - want[channel]) <= 2) continue;
                            std::printf("D3D11_DUAL_SOURCE_FAIL format=%u blend=%u draw=%u x=%u y=%u rgba=%d,%d,%d,%d expected=%d,%d,%d,%d\n",
                                        unsigned(format), test, draw, x, y, pixel[0], pixel[1], pixel[2], pixel[3], want[0], want[1], want[2], want[3]);
                            context->Unmap(staging.ptr, 0);
                            return false;
                        }
                    }
                }
                context->Unmap(staging.ptr, 0);
            }
        }
    }
    std::printf("D3D11_DUAL_SOURCE format=%u overlapping primitives, blend factors and masks passed\n", unsigned(format));
    return true;
}
}

int main(int argc, char** argv)
{
    const bool warp = argc == 2 && std::strcmp(argv[1], "warp") == 0;
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    if (!check(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                 0, nullptr, 0, D3D11_SDK_VERSION, &device.ptr, nullptr, &context.ptr), "create device")) return 1;
    Com<ID3D11VertexShader> vs;
    Com<ID3D11PixelShader> ps;
    if (!make_shaders(device.ptr, &vs.ptr, &ps.ptr)) return 1;
    D3D11_RASTERIZER_DESC raster_desc{};
    raster_desc.FillMode = D3D11_FILL_SOLID;
    raster_desc.CullMode = D3D11_CULL_NONE;
    raster_desc.DepthClipEnable = TRUE;
    Com<ID3D11RasterizerState> raster;
    if (!check(device->CreateRasterizerState(&raster_desc, &raster.ptr), "create rasterizer state")) return 1;
    context->RSSetState(raster.ptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs.ptr, nullptr, 0);
    context->PSSetShader(ps.ptr, nullptr, 0);
    bool ok = true;
    for (const DXGI_FORMAT format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM,
                                    DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB})
        ok = probe(device.ptr, context.ptr, format) && ok;
    if (!ok) return 1;
    std::printf("D3D11_DUAL_SOURCE_OK %s\n", warp ? "WARP" : "hardware");
    return 0;
}
