// A staging copy of a BC texture must return the original bytes, including
// unused bits. Compare complete blocks, including the 2x1 and 1x1 mip tails.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
template<class T> struct Object {
    T* p = nullptr;
    ~Object() { if (p) p->Release(); }
    T* operator->() const { return p; }
};

bool check(HRESULT hr, const char* name) {
    if (SUCCEEDED(hr)) return true;
    std::printf("%s failed hr=%08lx\n", name, static_cast<unsigned long>(hr));
    return false;
}

using Bytes = std::vector<uint8_t>;
struct Level {
    UINT pitch, bytes, rows;
    Bytes data;
};

bool exercise(ID3D11Device* device, ID3D11DeviceContext* ctx, DXGI_FORMAT format, UINT block) {
    constexpr UINT width = 32, height = 16, mips = 6, layers = 2;
    std::array<Level, mips * layers> levels{};
    std::array<D3D11_SUBRESOURCE_DATA, mips * layers> init{};
    for (UINT i = 0; i < levels.size(); ++i) {
        auto& s = levels[i];
        s.bytes = std::max(1u, (width / 4) >> (i % mips)) * block;
        s.rows = std::max(1u, (height / 4) >> (i % mips));
        s.pitch = s.bytes + block * 2;
        s.data.resize(s.pitch * s.rows);
        for (UINT j = 0; j < s.data.size(); ++j)
            s.data[j] = uint8_t(17 * i + 13 * j + (j >> 3) + 71);
        init[i] = {s.data.data(), s.pitch, s.pitch * s.rows};
    }
    D3D11_TEXTURE2D_DESC desc{width, height, mips, layers, format, {1, 0}, D3D11_USAGE_DEFAULT,
                              D3D11_BIND_SHADER_RESOURCE, 0, 0};
    Object<ID3D11Texture2D> src, dst, stage;
    if (!check(device->CreateTexture2D(&desc, init.data(), &src.p), "Create source") ||
        !check(device->CreateTexture2D(&desc, nullptr, &dst.p), "Create destination")) return false;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
    if (!check(device->CreateTexture2D(&desc, nullptr, &stage.p), "Create staging")) return false;

    auto compare = [&](UINT round) {
        for (UINT i = 0; i < levels.size(); ++i) {
            D3D11_MAPPED_SUBRESOURCE read{};
            if (!check(ctx->Map(stage.p, i, D3D11_MAP_READ, 0, &read), "Map")) return false;
            auto& s = levels[i];
            const auto* p = static_cast<const uint8_t*>(read.pData);
            bool match = read.RowPitch >= s.bytes;
            for (UINT y = 0; match && y < s.rows; ++y) {
                for (UINT x = 0; x < s.bytes; ++x) {
                    if (p[y * read.RowPitch + x] == s.data[y * s.pitch + x]) continue;
                    std::printf("round=%u sub=%u row=%u byte=%u got=%02x expected=%02x\n",
                                round, i, y, x, p[y * read.RowPitch + x], s.data[y * s.pitch + x]);
                    match = false;
                    break;
                }
            }
            ctx->Unmap(stage.p, i);
            if (!match) return false;
        }
        return true;
    };
    ctx->CopyResource(dst.p, src.p);
    ctx->CopyResource(stage.p, dst.p);
    if (!compare(0)) return false;

    // Overwrite two rows of blocks, then copy part of an array layer with
    // different source and destination offsets. Preserve the surrounding bytes.
    const D3D11_BOX updated{4, 4, 0, 20, 12, 1};
    Bytes patch(block * 12, 0x93);
    ctx->UpdateSubresource(dst.p, 0, &updated, patch.data(), block * 6, 0);
    const D3D11_BOX from{16, 8, 0, 28, 16, 1};
    ctx->CopySubresourceRegion(dst.p, 0, 12, 0, 0, src.p, mips, &from);
    for (UINT y = 0; y < 2; ++y) {
        auto& d = levels[0];
        auto& s = levels[mips];
        std::memset(d.data.data() + (y + 1) * d.pitch + block, 0x93, 4 * block);
        std::memcpy(d.data.data() + y * d.pitch + 3 * block,
                    s.data.data() + (y + 2) * s.pitch + 4 * block, 3 * block);
    }
    const D3D11_BOX readback{4, 0, 0, 24, 12, 1};
    ctx->CopySubresourceRegion(stage.p, 0, 4, 0, 0, dst.p, 0, &readback);
    if (!compare(1)) return false;

    // The copy back to DEFAULT consumes a preceding readback without a Map.
    ctx->CopyResource(stage.p, dst.p);
    ctx->CopyResource(src.p, stage.p);
    ctx->CopyResource(stage.p, src.p);
    return compare(2);
}

// D3D10.1 and above can reinterpret one integer texel as one BC block.
// This is a bit copy even when the physical image stores decoded texels.
bool reinterpret_copy(ID3D11Device* dev, ID3D11DeviceContext* ctx, DXGI_FORMAT format, UINT block) {
    constexpr UINT width = 8, height = 4;
    const UINT pitch = width * block;
    Bytes bytes(height * pitch);
    for (UINT i = 0; i < bytes.size(); ++i) bytes[i] = uint8_t((i * 19 + i / 8) ^ 0x39);
    D3D11_SUBRESOURCE_DATA init{bytes.data(), pitch, UINT(bytes.size())};
    D3D11_TEXTURE2D_DESC raw{width, height, 1, 1, block == 8 ? DXGI_FORMAT_R32G32_UINT : DXGI_FORMAT_R32G32B32A32_UINT,
                            {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_TEXTURE2D_DESC bc = raw;
    bc.Format = format;
    bc.Width *= 4;
    bc.Height *= 4;
    Object<ID3D11Texture2D> integer, compressed, result, staging, packed;
    if (!check(dev->CreateTexture2D(&raw, &init, &integer.p), "Create integer") ||
        !check(dev->CreateTexture2D(&bc, nullptr, &compressed.p), "Create compressed") ||
        !check(dev->CreateTexture2D(&raw, nullptr, &result.p), "Create result")) return false;
    raw.Usage = bc.Usage = D3D11_USAGE_STAGING;
    raw.BindFlags = bc.BindFlags = 0;
    raw.CPUAccessFlags = bc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
    if (!check(dev->CreateTexture2D(&raw, nullptr, &staging.p), "Create staging integer") ||
        !check(dev->CreateTexture2D(&bc, nullptr, &packed.p), "Create staging compressed")) return false;

    auto verify = [&](UINT phase, ID3D11Texture2D* texture) {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (!check(ctx->Map(texture, 0, D3D11_MAP_READ, 0, &m), "Map integer copy")) return false;
        bool matches = m.RowPitch >= pitch;
        for (UINT y = 0; matches && y < height; ++y)
            matches = !std::memcmp(static_cast<const uint8_t*>(m.pData) + y * m.RowPitch, bytes.data() + y * pitch, pitch);
        ctx->Unmap(texture, 0);
        if (!matches) std::printf("reinterpret format=%u phase=%u mismatch\n", UINT(format), phase);
        return matches;
    };
    ctx->CopyResource(compressed.p, integer.p);
    ctx->CopyResource(staging.p, compressed.p);
    if (!verify(0, staging.p)) return false;
    ctx->CopyResource(result.p, compressed.p);
    ctx->CopyResource(packed.p, result.p);
    if (!verify(1, packed.p)) return false;
    ctx->CopyResource(compressed.p, staging.p);
    ctx->CopyResource(result.p, packed.p);
    const D3D11_BOX pixels{3, 2, 0, 6, 4, 1};
    ctx->CopySubresourceRegion(compressed.p, 0, 4, 4, 0, integer.p, 0, &pixels);
    const D3D11_BOX blocks{4, 4, 0, 16, 12, 1};
    ctx->CopySubresourceRegion(result.p, 0, 0, 0, 0, compressed.p, 0, &blocks);
    ctx->CopyResource(staging.p, result.p);
    for (UINT i = 0; i < 2; ++i)
        std::memcpy(bytes.data() + i * pitch, bytes.data() + (i + 2) * pitch + 3 * block, 3 * block);
    return verify(2, staging.p);
}
} // namespace

int main(int argc, char** argv) {
    const bool warp = argc == 2 && !std::strcmp(argv[1], "warp");
    Object<ID3D11Device> dev;
    Object<ID3D11DeviceContext> ctx;
    constexpr auto level = D3D_FEATURE_LEVEL_11_0;
    if (!check(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE,
                                 nullptr, 0, &level, 1, D3D11_SDK_VERSION, &dev.p, nullptr, &ctx.p),
               "D3D11CreateDevice")) return 1;
    UINT failures = 0;
    for (UINT base : {70u, 73u, 76u, 79u, 82u, 94u, 97u}) {
        for (UINT type = base; type < base + 3; ++type) {
            bool ok = exercise(dev.p, ctx.p, DXGI_FORMAT(type), base == 70 || base == 79 ? 8 : 16);
            if (!ok) ++failures;
            std::printf("BC format=%u %s\n", type, ok ? "OK" : "FAIL");
        }
    }
    std::printf("D3D11 BC formats=21 failures=%u\n", failures);
    for (UINT type : {71u, 74u, 77u, 80u, 81u, 83u, 84u}) {
        bool ok = reinterpret_copy(dev.p, ctx.p, DXGI_FORMAT(type), type == 71 || type == 80 || type == 81 ? 8 : 16);
        std::printf("BC reinterpret=%u %s\n", type, ok ? "OK" : "FAIL");
        if (!ok) ++failures;
    }
    std::puts(failures ? "D3D11_BC_FAIL" : "D3D11_BC_OK");
    return failures ? 1 : 0;
}
