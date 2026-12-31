// C++20 -ld3d11 -luuid. Run with 'warp' for the software reference.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <cstdio>
#include <cstring>
namespace {
template <class T> struct Com {
    T *p = nullptr;
    ~Com() {
        if (p) p->Release();
    }
    T *operator->() const { return p; }
};
#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        const auto hr_ = (expr);                                                                                       \
        if (hr_ != S_OK) {                                                                                             \
            std::printf("HRESULT %08lx line %u\n", (unsigned long)hr_, __LINE__);                                      \
            return false;                                                                                              \
        }                                                                                                              \
    } while (0)

constexpr unsigned width = 257, height = 133, loops = 64, count = 20;
bool test(bool warp) {
    Com<ID3D11Device> dev;
    Com<ID3D11DeviceContext> dc;
    CHECK(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                            D3D11_SDK_VERSION, &dev.p, nullptr, &dc.p));
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    Com<ID3D11Texture2D> target, staging[2];
    CHECK(dev->CreateTexture2D(&desc, nullptr, &target.p));
    Com<ID3D11RenderTargetView> view;
    CHECK(dev->CreateRenderTargetView(target.p, nullptr, &view.p));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.BindFlags = 0;
    for (auto &s : staging) CHECK(dev->CreateTexture2D(&desc, nullptr, &s.p));

    Com<ID3D11Query> event[count], visibility;
    D3D11_QUERY_DESC query{D3D11_QUERY_EVENT, 0};
    for (auto &e : event) CHECK(dev->CreateQuery(&query, &e.p));
    query.Query = D3D11_QUERY_OCCLUSION;
    CHECK(dev->CreateQuery(&query, &visibility.p));
    unsigned signals = 0, checked = 0;
    for (unsigned frame = 0; frame < loops; ++frame) {
        unsigned color[2]{};
        for (unsigned phase = 0; phase < 2; ++phase) {
            const unsigned r = (frame + 1) * 3, g = phase ? 239 : 10, b = 255 - r;
            const float value[4]{r / 255.f, g / 255.f, b / 255.f, 1.f};
            color[phase] = r | g << 8 | b << 16 | 0xFF000000u;
            dc->ClearRenderTargetView(view.p, value);
            dc->CopyResource(staging[phase].p, target.p);
            if (!phase)
                dc->Begin(visibility.p);
            else
                dc->End(visibility.p);
            for (unsigned i = phase * count / 2; i < (phase + 1) * count / 2; ++i) {
                dc->End(event[i].p);
                dc->Flush();
            }
        }
        // Only the last marker is polled. All earlier markers and both
        // readbacks must already be complete, without an implicit flush.
        const auto until = GetTickCount64() + 5000;
        for (unsigned i = count; i--;) {
            BOOL done = FALSE;
            HRESULT hr;
            for (;;) {
                hr = dc->GetData(event[i].p, &done, sizeof done, D3D11_ASYNC_GETDATA_DONOTFLUSH);
                if (hr != S_FALSE || i != count - 1 || GetTickCount64() >= until) break;
                Sleep(1);
            }
            if (hr != S_OK || !done) {
                std::printf("event frame=%u id=%u done=%d result=%08lx\n", frame, i, done, (unsigned long)hr);
                return false;
            }
            ++signals;
        }
        UINT64 visible = ~UINT64(0);
        CHECK(dc->GetData(visibility.p, &visible, sizeof visible, D3D11_ASYNC_GETDATA_DONOTFLUSH));
        if (visible) return false;
        for (unsigned i = 0; i < 2; ++i) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            CHECK(dc->Map(staging[i].p, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped));
            for (unsigned y = 0; y < height; ++y) {
                const auto *row =
                    reinterpret_cast<const unsigned *>(static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch);
                for (unsigned x = 0; x < width; ++x) {
                    if (row[x] != color[i]) {
                        std::printf("readback frame=%u phase=%u pixel=%u,%u got=%08x expected=%08x\n", frame, i, x, y,
                                    row[x], color[i]);
                        return false;
                    }
                    ++checked;
                }
            }
            dc->Unmap(staging[i].p, 0);
        }
    }
    CHECK(dev->GetDeviceRemovedReason());
    std::printf("markers=%u queries=%u pixels=%u\n", signals, loops, checked);
    return true;
}
} // namespace
int main(int n, char **args) {
    const bool ok = test(n > 1 && !std::strcmp(args[1], "warp"));
    std::puts(ok ? "D3D11_FLUSH_ORDER_OK" : "D3D11_FLUSH_ORDER_FAIL");
    return ok ? 0 : 1;
}
