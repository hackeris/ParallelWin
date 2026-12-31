#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <type_traits>

namespace {
template<class T>
struct Com {
    T* ptr = nullptr;
    ~Com() { if (ptr) ptr->Release(); }
};

bool check(HRESULT result, const char* operation)
{
    if (SUCCEEDED(result)) return true;
    std::printf("D3D11_UAV_CLEAR %s failed %#lx\n", operation, static_cast<unsigned long>(result));
    return false;
}

constexpr UINT side = 8, mips = 2, layers = 4;
constexpr UINT selected_mip = 1, first_layer = 1, layer_count = 2;

template<class Pixel, class Expected>
bool verify(ID3D11DeviceContext* context, ID3D11Resource* staging, const char* name,
            UINT sub, UINT width, UINT height, UINT depth, Expected expected)
{
    D3D11_MAPPED_SUBRESOURCE map{};
    if (!check(context->Map(staging, sub, D3D11_MAP_READ, 0, &map), name)) return false;
    const auto* data = static_cast<const uint8_t*>(map.pData);
    for (UINT z = 0; z < depth; ++z) {
        for (UINT y = 0; y < height; ++y) {
            for (UINT x = 0; x < width; ++x) {
                Pixel actual{};
                std::memcpy(&actual, data + z * map.DepthPitch + y * map.RowPitch + x * sizeof(Pixel), sizeof(Pixel));
                const Pixel want = expected(z);
                if (actual != want) {
                    const auto print = [](const Pixel& pixel) {
                        const auto* bytes = reinterpret_cast<const uint8_t*>(&pixel);
                        for (size_t i = 0; i < sizeof(pixel); ++i) std::printf(" %02x", unsigned(bytes[i]));
                    };
                    std::printf("D3D11_UAV_CLEAR %s subresource %u (%u,%u,%u) got", name, sub, x, y, z);
                    print(actual);
                    std::printf(" expected");
                    print(want);
                    std::putchar('\n');
                    context->Unmap(staging, sub);
                    return false;
                }
            }
        }
    }
    context->Unmap(staging, sub);
    return true;
}

template<class Pixel, class Value>
bool clear_array(ID3D11Device* device, ID3D11DeviceContext* context, const char* name,
                 DXGI_FORMAT resource_format, DXGI_FORMAT view_format,
                 const std::array<Value, 4>& values, const Pixel& sentinel, const Pixel& cleared)
{
    std::array<Pixel, side * side> initial_texels;
    initial_texels.fill(sentinel);
    std::array<D3D11_SUBRESOURCE_DATA, layers * mips> initial{};
    for (UINT layer = 0; layer < layers; ++layer) {
        for (UINT mip = 0; mip < mips; ++mip) {
            const UINT width = side >> mip, pitch = width * sizeof(Pixel);
            initial[D3D11CalcSubresource(mip, layer, mips)] = {initial_texels.data(), pitch, pitch * width};
        }
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = side;
    desc.MipLevels = mips;
    desc.ArraySize = layers;
    desc.Format = resource_format;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    Com<ID3D11Texture2D> texture;
    if (!check(device->CreateTexture2D(&desc, initial.data(), &texture.ptr), name)) return false;

    D3D11_UNORDERED_ACCESS_VIEW_DESC view_desc{};
    view_desc.Format = view_format;
    view_desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
    view_desc.Texture2DArray = {selected_mip, first_layer, layer_count};
    Com<ID3D11UnorderedAccessView> view;
    if (!check(device->CreateUnorderedAccessView(texture.ptr, &view_desc, &view.ptr), name)) return false;
    if constexpr (std::is_same_v<Value, float>)
        context->ClearUnorderedAccessViewFloat(view.ptr, values.data());
    else
        context->ClearUnorderedAccessViewUint(view.ptr, values.data());

    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Com<ID3D11Texture2D> staging;
    if (!check(device->CreateTexture2D(&desc, nullptr, &staging.ptr), name)) return false;
    context->CopyResource(staging.ptr, texture.ptr);
    for (UINT layer = 0; layer < layers; ++layer) {
        for (UINT mip = 0; mip < mips; ++mip) {
            const UINT sub = D3D11CalcSubresource(mip, layer, mips), width = side >> mip;
            const bool touched = mip == selected_mip && layer >= first_layer && layer < first_layer + layer_count;
            if (!verify<Pixel>(context, staging.ptr, name, sub, width, width, 1,
                               [&](UINT) { return touched ? cleared : sentinel; })) return false;
        }
    }
    std::printf("D3D11_UAV_CLEAR %s passed\n", name);
    return true;
}

bool clear_volume(ID3D11Device* device, ID3D11DeviceContext* context)
{
    constexpr const char* name = "Texture3D partial depth R32_UINT";
    constexpr UINT sentinel = 0x11223344, cleared = 0xdeadbeef;
    std::array<UINT, side * side * side> initial_texels;
    initial_texels.fill(sentinel);
    std::array<D3D11_SUBRESOURCE_DATA, mips> initial{};
    for (UINT mip = 0; mip < mips; ++mip) {
        const UINT width = side >> mip;
        initial[mip] = {initial_texels.data(), width * 4, width * width * 4};
    }
    D3D11_TEXTURE3D_DESC desc{};
    desc.Width = desc.Height = desc.Depth = side;
    desc.MipLevels = mips;
    desc.Format = DXGI_FORMAT_R32_UINT;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    Com<ID3D11Texture3D> texture;
    if (!check(device->CreateTexture3D(&desc, initial.data(), &texture.ptr), name)) return false;
    D3D11_UNORDERED_ACCESS_VIEW_DESC view_desc{};
    view_desc.Format = DXGI_FORMAT_R32_UINT;
    view_desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D;
    view_desc.Texture3D = {selected_mip, first_layer, layer_count};
    Com<ID3D11UnorderedAccessView> view;
    if (!check(device->CreateUnorderedAccessView(texture.ptr, &view_desc, &view.ptr), name)) return false;
    const UINT values[4] = {cleared, 0, 0, 0};
    context->ClearUnorderedAccessViewUint(view.ptr, values);
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Com<ID3D11Texture3D> staging;
    if (!check(device->CreateTexture3D(&desc, nullptr, &staging.ptr), name)) return false;
    context->CopyResource(staging.ptr, texture.ptr);
    for (UINT mip = 0; mip < mips; ++mip) {
        const UINT width = side >> mip;
        if (!verify<UINT>(context, staging.ptr, name, mip, width, width, width, [&](UINT z) {
            return mip == selected_mip && z >= first_layer && z < first_layer + layer_count ? cleared : sentinel;
        })) return false;
    }
    std::printf("D3D11_UAV_CLEAR %s passed\n", name);
    return true;
}
}

int main(int argc, char** argv)
{
    const auto driver = argc > 1 && std::strcmp(argv[1], "warp") == 0 ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE;
    constexpr D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    if (!check(D3D11CreateDevice(nullptr, driver, nullptr, 0, &level, 1, D3D11_SDK_VERSION,
                                 &device.ptr, nullptr, &context.ptr), "D3D11CreateDevice")) return 1;

    bool passed = clear_array(device.ptr, context.ptr, "Uint into RGBA8_UNORM",
        DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM,
        std::array<UINT, 4>{0x17f, 0x2b2, 0x305, 0x4ff},
        std::array<uint8_t, 4>{1, 2, 3, 4}, std::array<uint8_t, 4>{0x7f, 0xb2, 5, 0xff});
    passed = clear_array(device.ptr, context.ptr, "Uint into RGBA8_UINT",
        DXGI_FORMAT_R8G8B8A8_UINT, DXGI_FORMAT_R8G8B8A8_UINT,
        std::array<UINT, 4>{0x17f, 0x2b2, 0x305, 0x4ff},
        std::array<uint8_t, 4>{1, 2, 3, 4}, std::array<uint8_t, 4>{0x7f, 0xb2, 5, 0xff}) && passed;
    passed = clear_array(device.ptr, context.ptr, "Uint into R32_FLOAT",
        DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT,
        std::array<UINT, 4>{0x7fc12345, 0, 0, 0}, UINT(0x3f800000), UINT(0x7fc12345)) && passed;
    passed = clear_array(device.ptr, context.ptr, "Uint into RGBA16_SINT",
        DXGI_FORMAT_R16G16B16A16_SINT, DXGI_FORMAT_R16G16B16A16_SINT,
        std::array<UINT, 4>{0xffff8001, 0x00003fad, 0x12345678, 0x25cc0000},
        std::array<uint16_t, 4>{1, 2, 3, 4}, std::array<uint16_t, 4>{0x8001, 0x3fad, 0x5678, 0}) && passed;
    passed = clear_array(device.ptr, context.ptr, "Float into typeless RGBA16 with FLOAT view",
        DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_FLOAT,
        std::array<float, 4>{0.25f, 0.5f, 1.0f, 2.0f},
        std::array<uint16_t, 4>{1, 2, 3, 4}, std::array<uint16_t, 4>{0x3400, 0x3800, 0x3c00, 0x4000}) && passed;
    passed = clear_volume(device.ptr, context.ptr) && passed;
    std::printf("D3D11_UAV_CLEAR %s\n", passed ? "passed" : "failed");
    return passed ? 0 : 2;
}
