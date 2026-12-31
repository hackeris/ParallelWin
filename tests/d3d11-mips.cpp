// Check that GenerateMips uses the shader resource view's color space and subresources.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace {
template<class T>
struct Com {
    T* ptr = nullptr;
    ~Com() { if (ptr) ptr->Release(); }
    T* operator->() const { return ptr; }
};

bool check(HRESULT result, const char* operation)
{
    if (SUCCEEDED(result)) return true;
    std::printf("D3D11_MIPS %s failed: %#lx\n", operation, static_cast<unsigned long>(result));
    return false;
}

constexpr UINT kSide = 16, kMips = 5, kLayers = 4;
constexpr UINT kBaseMip = 1, kViewMips = 3, kFirstLayer = 1, kViewLayers = 2;

struct FormatCase {
    const char* name;
    DXGI_FORMAT resource, view;
    unsigned white, filtered, alpha;
};

unsigned initial_texel(const FormatCase& format, UINT layer, UINT mip, UINT x, UINT y)
{
    if (mip == kBaseMip) {
        if (layer == kFirstLayer) return ((x ^ y) & 1) ? format.white : 0;
        if (layer == kFirstLayer + 1) return format.white;
    }
    return 32 + layer * 48 + mip * 9;
}

template<class Channel>
bool generate(ID3D11Device* device, ID3D11DeviceContext* context, const FormatCase& format)
{
    using Pixel = std::array<Channel, 4>;
    std::array<std::array<Pixel, kSide * kSide>, kLayers * kMips> texels{};
    std::array<D3D11_SUBRESOURCE_DATA, kLayers * kMips> initial{};
    for (UINT layer = 0; layer < kLayers; ++layer) {
        for (UINT mip = 0; mip < kMips; ++mip) {
            const UINT sub = D3D11CalcSubresource(mip, layer, kMips), side = kSide >> mip;
            for (UINT y = 0; y < side; ++y) {
                for (UINT x = 0; x < side; ++x) {
                    const auto gray = static_cast<Channel>(initial_texel(format, layer, mip, x, y));
                    texels[sub][side * y + x] = {gray, gray, gray, static_cast<Channel>(format.alpha)};
                }
            }
            const UINT pitch = side * sizeof(Pixel);
            initial[sub] = {texels[sub].data(), pitch, pitch * side};
        }
    }

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = kSide;
    desc.MipLevels = kMips;
    desc.ArraySize = kLayers;
    desc.Format = format.resource;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    Com<ID3D11Texture2D> texture;
    if (!check(device->CreateTexture2D(&desc, initial.data(), &texture.ptr), "CreateTexture2D")) return false;

    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
    srv_desc.Format = format.view;
    srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    srv_desc.Texture2DArray = {kBaseMip, kViewMips, kFirstLayer, kViewLayers};
    Com<ID3D11ShaderResourceView> view;
    if (!check(device->CreateShaderResourceView(texture.ptr, &srv_desc, &view.ptr), "CreateShaderResourceView")) return false;
    context->GenerateMips(view.ptr);

    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Com<ID3D11Texture2D> staging;
    if (!check(device->CreateTexture2D(&desc, nullptr, &staging.ptr), "CreateTexture2D staging")) return false;
    context->CopyResource(staging.ptr, texture.ptr);

    unsigned filtered = 0;
    for (UINT layer = 0; layer < kLayers; ++layer) {
        for (UINT mip = 0; mip < kMips; ++mip) {
            const UINT sub = D3D11CalcSubresource(mip, layer, kMips), side = kSide >> mip;
            const bool generated = layer >= kFirstLayer && layer < kFirstLayer + kViewLayers &&
                mip > kBaseMip && mip < kBaseMip + kViewMips;
            D3D11_MAPPED_SUBRESOURCE map{};
            if (!check(context->Map(staging.ptr, sub, D3D11_MAP_READ, 0, &map), "Map staging")) return false;
            for (UINT y = 0; y < side; ++y) {
                const auto* row = static_cast<const uint8_t*>(map.pData) + y * map.RowPitch;
                const auto* pixels = reinterpret_cast<const Pixel*>(row);
                for (UINT x = 0; x < side; ++x) {
                    const bool averaged = generated && layer == kFirstLayer;
                    const unsigned expected = averaged ? format.filtered : generated ? format.white :
                        initial_texel(format, layer, mip, x, y);
                    const auto& pixel = pixels[x];
                    const int tolerance = averaged && sizeof(Channel) == 1 ? 1 : 0;
                    const auto matches = [expected, tolerance](Channel value) {
                        return std::abs(int(value) - int(expected)) <= tolerance;
                    };
                    if (!matches(pixel[0]) || !matches(pixel[1]) || !matches(pixel[2]) || pixel[3] != format.alpha) {
                        std::printf("D3D11_MIPS %s layer=%u mip=%u at=%u,%u: %u,%u,%u,%u expected %u,%u,%u,%u\n",
                                    format.name, layer, mip, x, y, unsigned(pixel[0]), unsigned(pixel[1]),
                                    unsigned(pixel[2]), unsigned(pixel[3]), expected, expected, expected, format.alpha);
                        context->Unmap(staging.ptr, sub);
                        return false;
                    }
                    if (averaged) filtered = pixel[0];
                }
            }
            context->Unmap(staging.ptr, sub);
        }
    }
    std::printf("D3D11_MIPS %s PASS filtered=%u; layer and mip ranges verified\n", format.name, filtered);
    return true;
}
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    if (!check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1, D3D11_SDK_VERSION,
                                &device.ptr, nullptr, &context.ptr), "D3D11CreateDevice")) return 1;
    constexpr FormatCase formats[] = {
        {"RGBA typeless/UNORM", DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM, 255, 128, 213},
        {"RGBA typed/sRGB", DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 255, 188, 213},
        {"RGBA typeless/sRGB", DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 255, 188, 213},
        {"BGRA typeless/sRGB", DXGI_FORMAT_B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, 255, 188, 213},
    };
    bool ok = true;
    for (const auto& format : formats) {
        if (!generate<uint8_t>(device.ptr, context.ptr, format)) ok = false;
    }
    // Half-float texels store 2.0, 1.0 and 0.5 in the three fields below.
    constexpr FormatCase half{"RGBA16 typeless/FLOAT", DXGI_FORMAT_R16G16B16A16_TYPELESS,
                              DXGI_FORMAT_R16G16B16A16_FLOAT, 0x4000, 0x3c00, 0x3800};
    if (!generate<uint16_t>(device.ptr, context.ptr, half)) ok = false;
    return ok ? 0 : 1;
}
