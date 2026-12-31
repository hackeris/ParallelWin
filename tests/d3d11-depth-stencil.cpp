#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {
template<class T> struct Com {
    T* ptr = nullptr;
    ~Com() { if (ptr) ptr->Release(); }
    T* operator->() const { return ptr; }
};

bool check(HRESULT status, const char* operation)
{
    if (SUCCEEDED(status)) return true;
    std::printf("D3D11_DEPTH_STENCIL_FAIL %s HRESULT=%08lx\n", operation, static_cast<unsigned long>(status));
    return false;
}

constexpr UINT width = 13, height = 11, mips = 2, layers = 2;
constexpr uint32_t max_d24 = 0xffffff;

D3D11_TEXTURE2D_DESC description(DXGI_FORMAT layout, bool staging)
{
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = mips;
    desc.ArraySize = layers;
    desc.Format = layout;
    desc.SampleDesc.Count = 1;
    desc.Usage = staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
    desc.BindFlags = staging ? 0 : D3D11_BIND_DEPTH_STENCIL;
    desc.CPUAccessFlags = staging ? D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE : 0;
    return desc;
}

uint32_t depth_bits(bool wide, bool pattern, UINT sub, UINT x, UINT y)
{
    if (pattern) {
        const uint32_t n = (sub * 1048291u + x * 22733u + y * 165871u + 7819u) & max_d24;
        return wide ? std::bit_cast<uint32_t>(static_cast<float>(n) / static_cast<float>(max_d24)) : n;
    }
    const float depth = (sub + 1) * 0.125f;
    return wide ? std::bit_cast<uint32_t>(depth) : static_cast<uint32_t>(std::lround(double(depth) * max_d24));
}

uint8_t stencil_value(bool pattern, UINT sub, UINT x, UINT y)
{
    return static_cast<uint8_t>(0xa5u + sub * 13u + (pattern ? x * 7u + y * 11u : 0u));
}

bool staging_data(ID3D11DeviceContext* context, ID3D11Texture2D* texture, bool wide, bool write, bool pattern)
{
    const auto* phase = write ? "staging write" : pattern ? "CPU upload" : "clear and chained copy";
    for (UINT sub = 0; sub < mips * layers; ++sub) {
        D3D11_MAPPED_SUBRESOURCE map{};
        if (!check(context->Map(texture, sub, write ? D3D11_MAP_WRITE : D3D11_MAP_READ, 0, &map), phase)) return false;
        const UINT mip = sub % mips, count = wide ? 8 : 4;
        for (UINT y = 0; y < (height >> mip); ++y) {
            auto* row = static_cast<uint8_t*>(map.pData) + y * map.RowPitch;
            for (UINT x = 0; x < (width >> mip); ++x) {
                auto* texel = row + x * count;
                const uint32_t expected_depth = depth_bits(wide, pattern, sub, x, y);
                const uint8_t expected_stencil = stencil_value(pattern, sub, x, y);
                if (write) {
                    const uint32_t packed = wide ? expected_depth : expected_depth | (uint32_t(expected_stencil) << 24);
                    std::memcpy(texel, &packed, sizeof(packed));
                    if (wide) {
                        std::memset(texel + 4, 0, 4);
                        texel[4] = expected_stencil;
                    }
                    continue;
                }
                uint32_t depth;
                std::memcpy(&depth, texel, sizeof(depth));
                const uint8_t stencil = wide ? texel[4] : uint8_t(depth >> 24);
                if (!wide) depth &= max_d24;
                const bool matches = wide || pattern ? depth == expected_depth :
                    std::abs(int(depth) - int(expected_depth)) <= 1;
                if (!matches || stencil != expected_stencil) {
                    std::printf("D3D11_DEPTH_STENCIL_FAIL %s %s sub=%u x=%u y=%u depth=%08x expected=%08x stencil=%02x expected=%02x\n",
                                wide ? "D32S8" : "D24S8", phase, sub, x, y, depth, expected_depth, stencil, expected_stencil);
                    context->Unmap(texture, sub);
                    return false;
                }
            }
        }
        context->Unmap(texture, sub);
    }
    return true;
}

// Exercise both directions in one submission. Using a second colour image
// and reversing the layers on return catches stale copies and aliasing.
bool copy_across_aspects(ID3D11Device* device, ID3D11DeviceContext* context, bool wide, bool typeless)
{
    const auto color_format = wide ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R16_UNORM;
    const auto depth_format = wide ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_D16_UNORM;
    const auto base_format = wide ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_R16_TYPELESS;
    const UINT bytes = wide ? 4 : 2;
    Com<ID3D11Texture2D> source, depth, target, readback;
    auto desc = description(typeless ? base_format : depth_format, false);
    if (!check(device->CreateTexture2D(&desc, nullptr, &depth.ptr), "create depth")) return false;
    desc.Format = typeless ? base_format : color_format;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (!check(device->CreateTexture2D(&desc, nullptr, &source.ptr), "create colour source") ||
        !check(device->CreateTexture2D(&desc, nullptr, &target.ptr), "create colour target")) return false;
    desc = description(desc.Format, true);
    if (!check(device->CreateTexture2D(&desc, nullptr, &readback.ptr), "create colour readback")) return false;
    constexpr UINT pitch = width * 4 + 8;
    uint8_t row_data[height * pitch]{};
    for (UINT sub = 0; sub < mips * layers; ++sub) {
        for (UINT y = 0; y < (height >> (sub % mips)); ++y)
            for (UINT x = 0; x < (width >> (sub % mips)); ++x) {
                const auto bits = depth_bits(wide, true, sub, x, y);
                std::memcpy(row_data + y * pitch + x * bytes, &bits, bytes);
            }
        context->UpdateSubresource(source.ptr, sub, nullptr, row_data, pitch, 0);
    }
    context->CopyResource(depth.ptr, source.ptr);
    auto opposite = [](UINT sub) { return (layers - 1 - sub / mips) * mips + sub % mips; };
    for (UINT sub = 0; sub < mips * layers; ++sub)
        context->CopySubresourceRegion(target.ptr, sub, 0, 0, 0, depth.ptr, opposite(sub), nullptr);
    context->CopyResource(readback.ptr, target.ptr);
    UINT errors = 0;
    for (UINT sub = 0; sub < mips * layers; ++sub) {
        D3D11_MAPPED_SUBRESOURCE map{};
        if (!check(context->Map(readback.ptr, sub, D3D11_MAP_READ, 0, &map), "map colour")) return false;
        for (UINT y = 0; y < (height >> (sub % mips)); ++y) {
            const auto* row = static_cast<const uint8_t*>(map.pData) + y * map.RowPitch;
            for (UINT x = 0; x < (width >> (sub % mips)); ++x) {
                const auto bits = depth_bits(wide, true, opposite(sub), x, y);
                if (std::memcmp(row + x * bytes, &bits, bytes)) ++errors;
            }
        }
        context->Unmap(readback.ptr, sub);
    }
    std::printf("D3D11 colour / D%u %s round trip: %u mismatches\n", bytes * 8,
                typeless ? "typeless" : "typed", errors);
    return !errors;
}

bool probe(ID3D11Device* device, ID3D11DeviceContext* context, bool wide)
{
    const auto layout = wide ? DXGI_FORMAT_R32G8X24_TYPELESS : DXGI_FORMAT_R24G8_TYPELESS;
    const auto format = wide ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : DXGI_FORMAT_D24_UNORM_S8_UINT;
    auto desc = description(layout, false);
    Com<ID3D11Texture2D> source, destination, bridge, readback;
    if (!check(device->CreateTexture2D(&desc, nullptr, &source.ptr), "create source") ||
        !check(device->CreateTexture2D(&desc, nullptr, &destination.ptr), "create destination")) return false;
    desc = description(layout, true);
    if (!check(device->CreateTexture2D(&desc, nullptr, &bridge.ptr), "create staging bridge") ||
        !check(device->CreateTexture2D(&desc, nullptr, &readback.ptr), "create staging readback")) return false;

    for (UINT sub = 0; sub < mips * layers; ++sub) {
        D3D11_DEPTH_STENCIL_VIEW_DESC dsv{};
        dsv.Format = format;
        dsv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        dsv.Texture2DArray.MipSlice = sub % mips;
        dsv.Texture2DArray.FirstArraySlice = sub / mips;
        dsv.Texture2DArray.ArraySize = 1;
        Com<ID3D11DepthStencilView> view;
        if (!check(device->CreateDepthStencilView(source.ptr, &dsv, &view.ptr), "create depth stencil view")) return false;
        context->ClearDepthStencilView(view.ptr, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL,
                                       (sub + 1) * 0.125f, stencil_value(false, sub, 0, 0));
    }
    // The staging bridge is consumed by a second GPU copy before the application maps it.
    context->CopyResource(destination.ptr, source.ptr);
    context->CopyResource(bridge.ptr, destination.ptr);
    context->CopyResource(destination.ptr, bridge.ptr);
    context->CopyResource(readback.ptr, destination.ptr);
    if (!staging_data(context, bridge.ptr, wide, false, false) ||
        !staging_data(context, readback.ptr, wide, false, false)) return false;
    if (!staging_data(context, bridge.ptr, wide, true, true)) return false;
    context->CopyResource(destination.ptr, bridge.ptr);
    context->CopyResource(readback.ptr, destination.ptr);
    if (!staging_data(context, readback.ptr, wide, false, true)) return false;
    std::printf("D3D11_DEPTH_STENCIL %s passed all mips and layers\n", wide ? "D32S8" : "D24S8");
    return true;
}
}

int main(int argc, char** argv)
{
    const bool warp = argc == 2 && std::strcmp(argv[1], "warp") == 0;
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL feature{};
    if (!check(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                 0, nullptr, 0, D3D11_SDK_VERSION, &device.ptr, &feature, &context.ptr),
               "create device")) return 1;
    std::printf("D3D11_DEPTH_STENCIL %s feature=%#x\n", warp ? "WARP" : "hardware", unsigned(feature));
    const bool d24 = probe(device.ptr, context.ptr, false);
    const bool d32 = probe(device.ptr, context.ptr, true);
    const bool d16_color = copy_across_aspects(device.ptr, context.ptr, false, false);
    const bool d16_base = copy_across_aspects(device.ptr, context.ptr, false, true);
    const bool d32_color = copy_across_aspects(device.ptr, context.ptr, true, false);
    const bool d32_base = copy_across_aspects(device.ptr, context.ptr, true, true);
    if (!d24 || !d32 || !d16_color || !d16_base || !d32_color || !d32_base) return 1;
    std::puts("D3D11_DEPTH_STENCIL_OK");
    return 0;
}
