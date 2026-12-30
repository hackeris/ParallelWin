// Exercise the Windows Direct3D 10 and 10.1 runtimes, including DXGI presentation.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d10_1.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstring>

namespace {
template<class T> struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
};

#define CHECK(call) do { HRESULT hr = (call); if (FAILED(hr)) { \
    std::printf("D3D10_FAIL %s %08lx\n", #call, hr); return false; } } while (0)

bool exercise(HWND window, bool extended, bool warp)
{
    DXGI_SWAP_CHAIN_DESC sc{};
    sc.OutputWindow = window;
    sc.Windowed = TRUE;
    sc.BufferCount = 1;
    sc.BufferDesc.Width = 256;
    sc.BufferDesc.Height = 192;
    sc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sc.SampleDesc.Count = 1;
    sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    const auto type = warp ? D3D10_DRIVER_TYPE_WARP : D3D10_DRIVER_TYPE_HARDWARE;
    Com<IDXGISwapChain> chain;
    Com<ID3D10Device> base;
    Com<ID3D10Device1> extra;
    if (extended) {
        HMODULE library = LoadLibraryW(L"d3d10_1.dll");
        auto create = reinterpret_cast<decltype(&D3D10CreateDeviceAndSwapChain1)>(
            GetProcAddress(library, "D3D10CreateDeviceAndSwapChain1"));
        if (!create) return std::puts("D3D10_FAIL 10.1 runtime"), false;
        CHECK(create(nullptr, type, nullptr, 0, D3D10_FEATURE_LEVEL_10_1, D3D10_1_SDK_VERSION, &sc, &chain.p, &extra.p));
    } else {
        CHECK(D3D10CreateDeviceAndSwapChain(nullptr, type, nullptr, 0, D3D10_SDK_VERSION, &sc, &chain.p, &base.p));
    }
    ID3D10Device* d = extended ? extra.p : base.p;
    Com<IDXGIDevice> dxgi;
    Com<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC info{};
    CHECK(d->QueryInterface(IID_PPV_ARGS(&dxgi.p)));
    CHECK(dxgi->GetAdapter(&adapter.p));
    CHECK(adapter->GetDesc(&info));
    std::printf("D3D10.%d vendor=%04x device=%08x pntd3d=%d\n", extended, info.VendorId, info.DeviceId,
                GetModuleHandleW(L"pntd3d.dll") != nullptr || GetModuleHandleW(L"pntd3d64.dll") != nullptr);
    Com<ID3D10Texture2D> back, stage;
    CHECK(chain->GetBuffer(0, IID_PPV_ARGS(&back.p)));
    D3D10_TEXTURE2D_DESC desc{};
    back->GetDesc(&desc);
    desc.Usage = D3D10_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    CHECK(d->CreateTexture2D(&desc, nullptr, &stage.p));
    Com<ID3D10RenderTargetView> target;
    CHECK(d->CreateRenderTargetView(back.p, nullptr, &target.p));
    constexpr char source[] =
        "float4 vs(uint id:SV_VertexID):SV_Position {"
        "  float2 p = id==0 ? float2(-1,-1) : id==1 ? float2(-1,1) : float2(1,1);"
        "  return float4(p,0.5,1); }"
        "float4 ps():SV_Target {return float4(1,0,0,1);}";
    Com<ID3DBlob> vs, ps;
    CHECK(D3DCompile(source, sizeof(source)-1, nullptr, nullptr, nullptr, "vs", extended ? "vs_4_1" : "vs_4_0",
                     0, 0, &vs.p, nullptr));
    CHECK(D3DCompile(source, sizeof(source)-1, nullptr, nullptr, nullptr, "ps", extended ? "ps_4_1" : "ps_4_0",
                     0, 0, &ps.p, nullptr));
    Com<ID3D10VertexShader> vertex;
    Com<ID3D10PixelShader> pixel;
    CHECK(d->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), &vertex.p));
    CHECK(d->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), &pixel.p));
    d->VSSetShader(vertex.p);
    d->PSSetShader(pixel.p);
    d->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D10_VIEWPORT view = {0, 0, 256, 192, 0, 1};
    d->RSSetViewports(1, &view);
    for (unsigned i = 0; i < 4; ++i) {
        float clear[] = {0, float(i % 2), float(1 - i % 2), 1};
        d->OMSetRenderTargets(1, &target.p, nullptr);
        d->ClearRenderTargetView(target.p, clear);
        d->Draw(3, 0);
        d->CopyResource(stage.p, back.p);
        D3D10_MAPPED_TEXTURE2D data{};
        CHECK(stage->Map(0, D3D10_MAP_READ, 0, &data));
        auto at = [&](unsigned x, unsigned y) {
            return reinterpret_cast<DWORD*>(static_cast<char*>(data.pData) + data.RowPitch * y)[x] & 0xffffff;
        };
        const DWORD red = at(40, 40), bg = at(210, 147);
        stage->Unmap(0);
        CHECK(chain->Present(0, 0));
        HDC dc = GetDC(window);
        const COLORREF shown = GetPixel(dc, 40, 40), backdrop = GetPixel(dc, 210, 147);
        ReleaseDC(window, dc);
        if (red != 0xff || bg != (i%2 ? 0xff00 : 0xff0000) || red != shown || bg != backdrop) {
            std::printf("D3D10_FAIL %u read=%08lx,%08lx window=%08lx,%08lx\n", i, red, bg, shown, backdrop);
            return false;
        }
    }
    d->ClearState();
    d->Flush();
    return true;
}
}

int main(int argc, char** argv)
{
    const bool warp = argc > 1 && !std::strcmp(argv[1], "warp");
    HWND window = CreateWindowA("STATIC", "Direct3D 10", WS_POPUP | WS_VISIBLE, 80, 80, 256, 192,
                                nullptr, nullptr, nullptr, nullptr);
    if (!window) return 1;
    bool standard = exercise(window, false, warp);
    bool extended = exercise(window, true, warp);
    DestroyWindow(window);
    if (!standard || !extended) return 1;
    std::puts("D3D10_OK");
    return 0;
}
