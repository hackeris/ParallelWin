// C++20, link d3d11 and d3dcompiler_47. Pass "warp" to compare with the reference driver.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <array>
#include <cstdio>
#include <cstring>

namespace {
template <class T> struct Com {
    T* ptr = nullptr;
    ~Com() {
        if (ptr) ptr->Release();
    }
    T* operator->() const { return ptr; }
};

bool check(HRESULT hr, const char* step) {
    if (SUCCEEDED(hr)) return true;
    std::printf("%s HRESULT=%08lx\n", step, static_cast<unsigned long>(hr));
    return false;
}

constexpr char source[] = R"(
cbuffer Step : register(b0) { uint4 tag; }
SamplerState filterState : register(s0);
Texture2D<float> color : register(t0);
Buffer<uint> number : register(t1);
StructuredBuffer<uint> range : register(t2);
RWStructuredBuffer<uint4> target : register(u0);
Texture2D<float> a : register(t3);
Texture2D<float> b : register(t4);
Texture2D<float> c : register(t5);
Texture2D<float> d : register(t6);
Texture2D<float> e : register(t7);
Texture2D<float> f : register(t8);
Texture2D<float> g : register(t9);
uint4 read() {
    uint length, stride;
    range.GetDimensions(length,stride);
    float value = color.SampleLevel(filterState,float2(1.25,0.5),0);
    return uint4(tag.y, uint(value), number[0], range[0]*1024 + length);
}
[numthreads(1,1,1)] void small() { target[tag.x] = read(); }
[numthreads(1,1,1)] void large() {
    uint4 v = read();
    v.y += uint(a.Load(0) + b.Load(0) + c.Load(0) + d.Load(0) + e.Load(0) + f.Load(0) + g.Load(0));
    target[tag.x] = v;
}
)";

using Pixel = std::array<UINT, 4>;
constexpr UINT width = 64, slices = 4, count = width * slices;
struct Test {
    Com<ID3D11Device> d;
    Com<ID3D11DeviceContext> c;
    Com<ID3D11ComputeShader> shaders[2];
    Com<ID3D11SamplerState> sampler[2];
    Com<ID3D11ShaderResourceView> color[2], range[4], number;
    Com<ID3D11Buffer> cb, dynamic, output, staging;
    Com<ID3D11UnorderedAccessView> uav[slices];
    UINT tests = 0, misses = 0;

    bool init(D3D_DRIVER_TYPE driver) {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        if (!check(
                D3D11CreateDevice(nullptr, driver, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &d.ptr, nullptr, &c.ptr),
                "device"))
            return false;
        for (UINT i = 0; i < 2; ++i) {
            Com<ID3DBlob> code, log;
            HRESULT hr = D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, i ? "large" : "small",
                                    "cs_5_0", 0, 0, &code.ptr, &log.ptr);
            if (log.ptr) std::puts(static_cast<const char*>(log->GetBufferPointer()));
            if (!check(hr, "HLSL") || !check(d->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(),
                                                                    nullptr, &shaders[i].ptr),
                                             "CS"))
                return false;
            D3D11_SAMPLER_DESC s{};
            s.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
            s.AddressU = s.AddressV = s.AddressW = i ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;
            s.ComparisonFunc = D3D11_COMPARISON_NEVER;
            s.MaxLOD = D3D11_FLOAT32_MAX;
            s.MaxAnisotropy = 1;
            if (!check(d->CreateSamplerState(&s, &sampler[i].ptr), "sampler")) return false;

            const D3D11_TEXTURE2D_DESC t{
                2, 1, 1, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE};
            const float texels[]{float(10 + i), float(30 + i)};
            const D3D11_SUBRESOURCE_DATA data{texels, sizeof(texels)};
            Com<ID3D11Texture2D> tex;
            if (!check(d->CreateTexture2D(&t, &data, &tex.ptr), "texture") ||
                !check(d->CreateShaderResourceView(tex.ptr, nullptr, &color[i].ptr), "texture view"))
                return false;
        }
        D3D11_BUFFER_DESC b{16, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE};
        if (!check(d->CreateBuffer(&b, nullptr, &cb.ptr), "constants")) return false;
        b.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (!check(d->CreateBuffer(&b, nullptr, &dynamic.ptr), "dynamic")) return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        v.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        v.Format = DXGI_FORMAT_R32_UINT;
        v.Buffer.NumElements = 4;
        if (!check(d->CreateShaderResourceView(dynamic.ptr, &v, &number.ptr), "typed view")) return false;

        UINT words[128]{};
        words[0] = 101;
        words[64] = 307;
        const D3D11_SUBRESOURCE_DATA data{words};
        Com<ID3D11Buffer> raw;
        b = {sizeof(words),
             D3D11_USAGE_IMMUTABLE,
             D3D11_BIND_SHADER_RESOURCE,
             0,
             D3D11_RESOURCE_MISC_BUFFER_STRUCTURED,
             4};
        if (!check(d->CreateBuffer(&b, &data, &raw.ptr), "ranges")) return false;
        for (UINT i = 0; i < 4; ++i) {
            v.Format = DXGI_FORMAT_UNKNOWN;
            v.Buffer.FirstElement = (i & 1) * 64;
            v.Buffer.NumElements = (i & 2) ? 47 : 13;
            if (!check(d->CreateShaderResourceView(raw.ptr, &v, &range[i].ptr), "range view")) return false;
        }
        b = {sizeof(Pixel) * count,
             D3D11_USAGE_DEFAULT,
             D3D11_BIND_UNORDERED_ACCESS,
             0,
             D3D11_RESOURCE_MISC_BUFFER_STRUCTURED,
             sizeof(Pixel)};
        if (!check(d->CreateBuffer(&b, nullptr, &output.ptr), "output")) return false;
        for (UINT i = 0; i < slices; ++i) {
            D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
            u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            u.Buffer.FirstElement = i * width;
            u.Buffer.NumElements = width;
            if (!check(d->CreateUnorderedAccessView(output.ptr, &u, &uav[i].ptr), "slice")) return false;
        }
        b = {sizeof(Pixel) * count, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ};
        if (!check(d->CreateBuffer(&b, nullptr, &staging.ptr), "readback")) return false;
        c->CSSetConstantBuffers(0, 1, &cb.ptr);
        c->CSSetShaderResources(1, 1, &number.ptr);
        return true;
    }

    bool write(ID3D11Buffer* buffer, Pixel value) {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (!check(c->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &m), "discard")) return false;
        std::memcpy(m.pData, value.data(), sizeof(value));
        c->Unmap(buffer, 0);
        return true;
    }

    bool run(UINT batch) {
        std::array<Pixel, count> expected;
        UINT value = 0;
        for (UINT i = 0; i < count; ++i) {
            // All slices alias the same resource. Within a range pair only the descriptor length changes.
            const UINT slice = i % slices, x = i / slices, view = (x + batch) & 3, tex = (x >> 2) & 1;
            const UINT clamp = (x >> 3) & 1, big = batch == 1 ? 1 : batch == 2 ? ((x >> 4) & 1) : 0;
            const UINT tag = 1 + batch * 1000 + i;
            if (i == 0 || (batch == 2 && (i % 13) == 0)) {
                value = 0xc000u + tag;
                if (!write(dynamic.ptr, {value})) return false;
            }
            if (!write(cb.ptr, {x, tag})) return false;
            c->CSSetShader(shaders[big].ptr, nullptr, 0);
            c->CSSetSamplers(0, 1, &sampler[clamp].ptr);
            c->CSSetShaderResources(0, 1, &color[tex].ptr);
            c->CSSetShaderResources(2, 1, &range[view].ptr);
            for (UINT j = 0; j < 7; ++j)
                c->CSSetShaderResources(3 + j, 1, &color[tex].ptr);
            c->CSSetUnorderedAccessViews(0, 1, &uav[slice].ptr, nullptr);
            c->Dispatch(1, 1, 1);
            expected[slice * width + x] = {tag, 10 + tex + 20 * clamp + big * 7 * (10 + tex), value,
                                           ((view & 1) ? 307u : 101u) * 1024 + ((view & 2) ? 47u : 13u)};
        }
        c->CopyResource(staging.ptr, output.ptr);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (!check(c->Map(staging.ptr, 0, D3D11_MAP_READ, 0, &m), "readback")) return false;
        for (UINT i = 0; i < count; ++i) {
            const auto &got = static_cast<const Pixel*>(m.pData)[i], &e = expected[i];
            ++tests;
            if (got != e && ++misses <= 8)
                std::printf("batch=%u item=%u got=%u/%u/%u/%u expected=%u/%u/%u/%u\n", batch, i, got[0], got[1], got[2],
                            got[3], e[0], e[1], e[2], e[3]);
        }
        c->Unmap(staging.ptr, 0);
        return true;
    }
};
} // namespace

int main(int argc, char** argv) {
    Test t;
    const bool warp = argc == 2 && !std::strcmp(argv[1], "warp");
    bool ok = t.init(warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE);
    for (UINT i = 0; ok && i < 3; ++i)
        ok = t.run(i);
    std::printf("D3D11_DESCRIPTOR_%s tests=%u misses=%u\n", ok && !t.misses ? "OK" : "FAIL", t.tests, t.misses);
    return ok && !t.misses ? 0 : 1;
}
