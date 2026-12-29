#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace {
template<class T>
struct Com {
    T* ptr = nullptr;
    ~Com() { if (ptr) ptr->Release(); }
    T* operator->() const { return ptr; }
};

bool check_d3d(HRESULT result, const char* operation)
{
    if (SUCCEEDED(result)) return true;
    std::printf("%s: %#lx\n", operation, static_cast<unsigned long>(result));
    return false;
}

bool signed_views(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11VertexShader* vertex,
                  ID3D11PixelShader* pixel, ID3D11PixelShader* overlap, int dimension, bool typeless)
{
    const auto format = typeless ? DXGI_FORMAT_R8G8B8A8_TYPELESS : DXGI_FORMAT_R8G8B8A8_SNORM;
    auto create = [&](Com<ID3D11Resource>& resource, bool staging) {
        const auto usage = staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
        const auto type = staging ? DXGI_FORMAT_R8G8B8A8_SNORM : format;
        const UINT flags = staging ? 0 : D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        const UINT read = staging ? D3D11_CPU_ACCESS_READ : 0;
        HRESULT hr;
        if (dimension == 1) {
            D3D11_TEXTURE1D_DESC desc{16, 2, 2, type, usage, flags, read, 0};
            ID3D11Texture1D* t = nullptr;
            hr = device->CreateTexture1D(&desc, nullptr, &t);
            resource.ptr = t;
        } else if (dimension == 2) {
            D3D11_TEXTURE2D_DESC desc{16, 8, 2, 2, type, {1, 0}, usage, flags, read, 0};
            ID3D11Texture2D* t = nullptr;
            hr = device->CreateTexture2D(&desc, nullptr, &t);
            resource.ptr = t;
        } else {
            D3D11_TEXTURE3D_DESC desc{16, 8, 4, 2, type, usage, flags, read, 0};
            ID3D11Texture3D* t = nullptr;
            hr = device->CreateTexture3D(&desc, nullptr, &t);
            resource.ptr = t;
        }
        return check_d3d(hr, staging ? "CreateTexture (staging)" : "CreateTexture (signed)");
    };
    Com<ID3D11Resource> texture, staging;
    if (!create(texture, false) || !create(staging, true)) return false;
    D3D11_RENDER_TARGET_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R8G8B8A8_SNORM;
    if (dimension == 1) {
        view.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE1DARRAY;
        view.Texture1DArray = {1, 1, 1};
    } else if (dimension == 2) {
        view.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
        view.Texture2DArray = {1, 1, 1};
    } else {
        view.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE3D;
        view.Texture3D = {1, 1, 1};
    }
    Com<ID3D11RenderTargetView> target;
    if (!check_d3d(device->CreateRenderTargetView(texture.ptr, &view, &target.ptr), "CreateRenderTargetView (signed)")) return false;
    const auto index = D3D11CalcSubresource(1, dimension == 3 ? 0 : 1, 2);
    const UINT height = dimension == 1 ? 1 : 4;
    using Pixel = std::array<int, 4>;
    auto verify = [&](const char* operation, Pixel left, Pixel right) {
        context->CopyResource(staging.ptr, texture.ptr);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (!check_d3d(context->Map(staging.ptr, index, D3D11_MAP_READ, 0, &mapped), "Map (signed staging)")) return false;
        bool ok = true;
        for (unsigned y = 0; y < height; ++y) {
            const auto* row = static_cast<const signed char*>(mapped.pData) + y * mapped.RowPitch +
                              (dimension == 3 ? mapped.DepthPitch : 0);
            for (unsigned x = 0; x < 8; ++x) {
                const auto& expected = x < 4 ? left : right;
                for (unsigned c = 0; c < 4; ++c) {
                    if (std::abs(int(row[4 * x + c]) - expected[c]) <= 1) continue;
                    if (ok) std::printf("SNORM %s (%u,%u) channel %u got %d expected %d\n", operation, x, y, c, row[4*x+c], expected[c]);
                    ok = false;
                }
            }
        }
        context->Unmap(staging.ptr, index);
        return ok;
    };
    const float clear[] = {-0.5f, 0.25f, 0.75f, 1.0f};
    const Pixel cleared{-64, 32, 95, 127};
    context->ClearRenderTargetView(target.ptr, clear);
    if (!verify("clear", cleared, cleared)) return false;

    // Upload raw signed bytes after the clear. A partial additive draw must
    // see these values, preserve the other half and retain the layer/mip.
    std::array<std::array<signed char, 4>, 8 * 4> input{};
    auto upload = [&] {
        D3D11_BOX slice{0, 0, 1, 8, height, 2};
        context->UpdateSubresource(texture.ptr, index, dimension == 3 ? &slice : nullptr, input.data(), 8 * 4, height * 8 * 4);
    };
    input.fill({-32, -64, 96, 127});
    upload();
    D3D11_BLEND_DESC blend_desc{};
    blend_desc.RenderTarget[0] = {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD,
                                  D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    Com<ID3D11BlendState> blend;
    if (!check_d3d(device->CreateBlendState(&blend_desc, &blend.ptr), "CreateBlendState (signed)")) return false;
    const D3D11_VIEWPORT viewport{0, 0, 4, float(height), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->OMSetRenderTargets(1, &target.ptr, nullptr);
    context->OMSetBlendState(blend.ptr, nullptr, ~0u);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vertex, nullptr, 0);
    context->PSSetShader(pixel, nullptr, 0);
    context->Draw(3, 0);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->OMSetBlendState(nullptr, nullptr, ~0u);
    if (!verify("upload and blend", {-32, 63, 32, 127}, {-32, -64, 96, 127})) return false;

    // The accumulated green channel must saturate before the subtraction,
    // even when all three draws are submitted without an intervening flush.
    blend_desc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_REV_SUBTRACT;
    Com<ID3D11BlendState> subtract;
    if (!check_d3d(device->CreateBlendState(&blend_desc, &subtract.ptr), "CreateBlendState (subtract)")) return false;
    Com<ID3D11Query> samples;
    const D3D11_QUERY_DESC desc{D3D11_QUERY_OCCLUSION, 0};
    if (!check_d3d(device->CreateQuery(&desc, &samples.ptr), "CreateQuery (occlusion)")) return false;
    upload();
    // Use a strip here to cover adapters which need a temporary attachment.
    // Internal format conversions must not add any samples to the query.
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    context->OMSetRenderTargets(1, &target.ptr, nullptr);
    context->OMSetBlendState(blend.ptr, nullptr, ~0u);
    context->Begin(samples.ptr);
    context->Draw(3, 0);
    context->Draw(3, 0);
    context->OMSetBlendState(subtract.ptr, nullptr, ~0u);
    context->Draw(3, 0);
    context->End(samples.ptr);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->OMSetBlendState(nullptr, nullptr, ~0u);
    if (!verify("saturated blend", {-32, 0, 32, 127}, {-32, -64, 96, 127})) return false;
    UINT64 pixels = 0;
    HRESULT result = S_FALSE;
    for (int attempt = 0; result == S_FALSE && attempt < 5000; ++attempt) {
        result = context->GetData(samples.ptr, &pixels, sizeof(pixels), 0);
        if (result == S_FALSE) Sleep(1);
    }
    if (result != S_OK || pixels != 3 * 4 * height) {
        std::printf("occlusion result=%#lx pixels=%llu expected=%u\n", result, pixels, 3 * 4 * height);
        return false;
    }

    // Two triangles cover the same pixels. Their source values have opposite
    // signs, so a missing clamp or an incorrect primitive ID changes the sum.
    input.fill({-32, 63, 96, 127});
    upload();
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->OMSetRenderTargets(1, &target.ptr, nullptr);
    context->OMSetBlendState(blend.ptr, nullptr, ~0u);
    context->PSSetShader(overlap, nullptr, 0);
    context->Draw(6, 0);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->OMSetBlendState(nullptr, nullptr, ~0u);
    if (!verify("overlap", {-32, 0, 96, 127}, {-32, 63, 96, 127})) return false;
    std::printf("D3D11 SNORM %dD %s view, mip, layer, clear, upload, saturation and overlap passed\n",
                dimension, typeless ? "typeless" : "typed");
    return true;
}

int run(D3D_DRIVER_TYPE driver)
{
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    if (!check_d3d(D3D11CreateDevice(nullptr, driver, nullptr, 0, &level, 1, D3D11_SDK_VERSION,
                                    &device.ptr, nullptr, &context.ptr), "D3D11CreateDevice")) return 31;

    const auto library = LoadLibraryW(L"d3dcompiler_47.dll");
    const auto compile = library ? reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(library, "D3DCompile")) : nullptr;
    if (!compile) {
        std::puts("D3DCompile from d3dcompiler_47.dll is required");
        return 32;
    }
    const char shader[] = R"(
        float4 vs(uint id : SV_VertexID) : SV_Position {
            id %= 3;
            return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0.5, 1);
        }
        float4 ps() : SV_Target { return float4(0, 1, -0.5, 1); }
        float4 overlap(uint id : SV_PrimitiveID) : SV_Target {
            return float4(0, id == 0 ? 1 : -1, 0, 1);
        }
    )";
    Com<ID3DBlob> vs, ps;
    if (!check_d3d(compile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vs.ptr, nullptr), "D3DCompile (vertex)") ||
        !check_d3d(compile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &ps.ptr, nullptr), "D3DCompile (pixel)")) return 33;
    Com<ID3D11VertexShader> vertex;
    Com<ID3D11PixelShader> pixel;
    if (!check_d3d(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex.ptr), "CreateVertexShader") ||
        !check_d3d(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel.ptr), "CreatePixelShader")) return 34;

    Com<ID3DBlob> bytecode;
    Com<ID3D11PixelShader> overlap;
    if (!check_d3d(compile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "overlap", "ps_5_0", 0, 0,
                           &bytecode.ptr, nullptr), "D3DCompile (overlap)") ||
        !check_d3d(device->CreatePixelShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr,
                                            &overlap.ptr), "CreatePixelShader (overlap)")) return 35;
    bool ok = true;
    for (int dimension : {1, 2, 3}) {
        for (bool typeless : {false, true}) {
            if (!signed_views(device.ptr, context.ptr, vertex.ptr, pixel.ptr, overlap.ptr, dimension, typeless)) {
                std::printf("D3D11_SNORM_FAIL %dD %s\n", dimension, typeless ? "typeless" : "typed");
                ok = false;
            }
        }
    }
    if (ok) std::puts("D3D11_SNORM_OK");
    return ok ? 0 : 1;
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc == 1 || std::strcmp(argv[1], "hardware") == 0) return run(D3D_DRIVER_TYPE_HARDWARE);
    if (std::strcmp(argv[1], "warp") == 0) return run(D3D_DRIVER_TYPE_WARP);
    return 2;
}
