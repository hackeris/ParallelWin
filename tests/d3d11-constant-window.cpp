// C++20, link d3d11, d3dcompiler_47 and uuid. Pass "warp" for a reference run.
// D3D11.3 Functional Specification, section 5.3.4.3.2. First and Count are in 16-byte constants.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_1.h>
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
cbuffer Data : register(b3) { uint4 words[4096]; }
struct V { float4 position : SV_Position; nointerpolation uint2 high : TEXCOORD0; };
V vs(uint id : SV_VertexID) {
    V o;
    o.position = float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
    o.high = uint2(words[16].z, words[4095].w);
    return o;
}
uint4 ps(V i) : SV_Target { return uint4(words[uint(i.position.x)].x, words[15].y, i.high); }
)";

enum Kind { Default, Dynamic, Small, Missing };
enum Method { Window, Legacy, Refresh };
constexpr UINT width = 64, capacity = 4160, lengths[]{capacity, capacity, 23, 0};
struct Case {
    Kind buffer;
    UINT first, count;
    Method method = Window;
};
constexpr Case cases[]{
    {Default, 0, 4096, Legacy},
    {Default, 0, 16},
    {Default, 0, 32},
    {Default, 0, 16},
    {Default, 16, 16},
    {Dynamic, 16, 16},
    {Dynamic, 16, 16, Refresh},
    {Default, 16, 16},
    {Default, 16, 16, Refresh},
    {Default, 16, 4096},
    {Default, 64, 4096},
    {Default, 4080, 16},
    {Default, 4096, 32},
    {Default, 4144, 32},
    {Default, 4160, 16},
    {Default, 4176, 4096},
    {Default, 0, 0},
    {Default, 16, 0},
    {Default, 16, 16},
    {Default, 0, 4096, Legacy},
    {Small, 0, 4096, Legacy},
    {Small, 0, 16},
    {Small, 16, 16},
    {Small, 32, 16},
    {Missing, 0, 4096, Legacy},
    {Dynamic, 64, 4096},
    {Default, 64, 4096},
};
constexpr UINT height = sizeof(cases) / sizeof(*cases);
using Pixel = std::array<UINT, 4>;
constexpr UINT word(UINT tag, UINT index, UINT component) {
    return (tag << 20) + index * 4 + component + 1;
}

bool exercise(bool warp) {
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    Com<ID3D11Device> d;
    Com<ID3D11DeviceContext> c;
    Com<ID3D11DeviceContext1> c1;
    if (!check(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1,
                                 D3D11_SDK_VERSION, &d.ptr, nullptr, &c.ptr),
               "device") ||
        !check(c->QueryInterface(__uuidof(ID3D11DeviceContext1), reinterpret_cast<void**>(&c1.ptr)), "context1"))
        return false;
    auto compile = [&](const char* name, const char* target, Com<ID3DBlob>& code) {
        Com<ID3DBlob> log;
        HRESULT hr =
            D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, name, target, 0, 0, &code.ptr, &log.ptr);
        if (log.ptr) std::puts(static_cast<const char*>(log->GetBufferPointer()));
        return check(hr, name);
    };
    Com<ID3DBlob> vertex, pixel;
    Com<ID3D11VertexShader> vs;
    Com<ID3D11PixelShader> ps;
    if (!compile("vs", "vs_5_0", vertex) || !compile("ps", "ps_5_0", pixel) ||
        !check(d->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, &vs.ptr), "VS") ||
        !check(d->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, &ps.ptr), "PS"))
        return false;

    Com<ID3D11Texture2D> target, staging;
    Com<ID3D11RenderTargetView> rtv;
    D3D11_TEXTURE2D_DESC t{
        width, height, 1, 1, DXGI_FORMAT_R32G32B32A32_UINT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    if (!check(d->CreateTexture2D(&t, nullptr, &target.ptr), "target") ||
        !check(d->CreateRenderTargetView(target.ptr, nullptr, &rtv.ptr), "RTV"))
        return false;
    t.Usage = D3D11_USAGE_STAGING;
    t.BindFlags = 0;
    t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!check(d->CreateTexture2D(&t, nullptr, &staging.ptr), "staging")) return false;

    Com<ID3D11Buffer> buffers[4];
    Pixel data[capacity], expected[height][width];
    UINT tags[]{1, 2, 3, 4};
    auto fill = [&](UINT tag) {
        for (UINT j = 0; j < capacity; ++j)
            for (UINT k = 0; k < 4; ++k)
                data[j][k] = word(tag, j, k);
    };
    for (UINT i = 0; i < 3; ++i) {
        fill(tags[i]);
        const D3D11_SUBRESOURCE_DATA initial{data};
        const D3D11_BUFFER_DESC b{UINT(sizeof(Pixel)) * lengths[i],
                                  i == Dynamic ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER,
                                  i == Dynamic ? UINT(D3D11_CPU_ACCESS_WRITE) : 0u};
        if (!check(d->CreateBuffer(&b, &initial, &buffers[i].ptr), "constant buffer")) return false;
    }

    c->OMSetRenderTargets(1, &rtv.ptr, nullptr);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(vs.ptr, nullptr, 0);
    c->PSSetShader(ps.ptr, nullptr, 0);
    UINT stateErrors = 0;
    for (UINT y = 0; y < height; ++y) {
        const auto& r = cases[y];
        const auto k = r.buffer;
        auto* buf = buffers[k].ptr;
        if (r.method == Legacy) {
            c->VSSetConstantBuffers(3, 1, &buf);
            c->PSSetConstantBuffers(3, 1, &buf);
        } else if (r.method == Window) {
            c1->VSSetConstantBuffers1(3, 1, &buf, &r.first, &r.count);
            c1->PSSetConstantBuffers1(3, 1, &buf, &r.first, &r.count);
        } else {
            // Renaming the backing allocation must retain the current view.
            tags[k] += 4;
            fill(tags[k]);
            if (k == Dynamic) {
                D3D11_MAPPED_SUBRESOURCE m{};
                if (!check(c->Map(buf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m), "discard")) return false;
                std::memcpy(m.pData, data, sizeof(data));
                c->Unmap(buf, 0);
            } else
                c->UpdateSubresource(buf, 0, nullptr, data, 0, 0);
        }
        Com<ID3D11Buffer> observed;
        UINT start = 0, count = 0;
        c1->PSGetConstantBuffers1(3, 1, &observed.ptr, &start, &count);
        if (observed.ptr != buf || start != r.first || count != r.count) {
            ++stateErrors;
            std::printf("state row=%u window=%u/%u got=%u/%u\n", y, r.first, r.count, start, count);
        }
        const D3D11_VIEWPORT vp{0, float(y), float(width), 1, 0, 1};
        c->RSSetViewports(1, &vp);
        c->Draw(3, 0);
        auto value = [&](UINT i, UINT component) {
            return i < r.count && r.first + i < lengths[k] ? word(tags[k], r.first + i, component) : 0;
        };
        for (UINT x = 0; x < width; ++x)
            expected[y][x] = {value(x, 0), value(15, 1), value(16, 2), value(4095, 3)};
    }
    c->CopyResource(staging.ptr, target.ptr);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (!check(c->Map(staging.ptr, 0, D3D11_MAP_READ, 0, &m), "readback")) return false;
    UINT misses = 0;
    for (UINT y = 0; y < height; ++y) {
        const auto* row = reinterpret_cast<const Pixel*>(static_cast<const BYTE*>(m.pData) + y * m.RowPitch);
        UINT invalid[4]{}, unwanted[4]{};
        for (UINT x = 0; x < width; ++x)
            for (UINT k = 0; k < 4; ++k)
                if (row[x][k] != expected[y][x][k]) {
                    ++invalid[k];
                    if (!expected[y][x][k]) ++unwanted[k];
                }
        if (invalid[0] + invalid[1] + invalid[2] + invalid[3]) {
            ++misses;
            const auto& r = cases[y];
            std::printf("row=%u buffer=%u first=%u count=%u bad=%u/%u/%u/%u outside=%u/%u/%u/%u\n", y, UINT(r.buffer),
                        r.first, r.count, invalid[0], invalid[1], invalid[2], invalid[3], unwanted[0], unwanted[1],
                        unwanted[2], unwanted[3]);
        }
    }
    c->Unmap(staging.ptr, 0);
    std::printf("tests=%u components=%u misses=%u states=%u\n", height, height * width * 4, misses, stateErrors);
    return !misses && !stateErrors;
}
} // namespace
int main(int argc, char** argv) {
    bool ok = exercise(argc == 2 && !std::strcmp(argv[1], "warp"));
    std::puts(ok ? "D3D11_CB_WINDOW_OK" : "D3D11_CB_WINDOW_FAIL");
    return ok ? 0 : 1;
}
