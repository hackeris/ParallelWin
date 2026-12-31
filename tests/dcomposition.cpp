// DirectComposition on WARP or D3D11 hardware. Expect four colored quadrants
// and a white rectangle across all four. A second visual is added and then
// removed to check that the old pixels and the rest of the tree survive.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>

#include <cstdio>
#include <cstring>
#include <vector>

namespace {
template<class T> struct Com {
    T* ptr = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() { if (ptr) ptr->Release(); }
    T* operator->() const { return ptr; }
    void** out() { return reinterpret_cast<void**>(&ptr); }
};

#define CHECK(expr) do { HRESULT hr = (expr); if (FAILED(hr)) { \
    std::printf("%s failed %08lx\n", #expr, hr); return hr; } } while (0)

HRESULT paint(IDCompositionSurface* surface, ID3D11DeviceContext* dc, RECT rect, DWORD color)
{
    Com<IDXGISurface> back;
    POINT origin{};
    CHECK(surface->BeginDraw(&rect, __uuidof(IDXGISurface), back.out(), &origin));
    Com<ID3D11Texture2D> texture;
    CHECK(back->QueryInterface(__uuidof(ID3D11Texture2D), texture.out()));
    UINT w = rect.right - rect.left, h = rect.bottom - rect.top;
    D3D11_BOX box{UINT(origin.x), UINT(origin.y), 0, UINT(origin.x) + w, UINT(origin.y) + h, 1};
    std::vector<DWORD> pixels(w * h, color);
    dc->UpdateSubresource(texture.ptr, 0, &box, pixels.data(), w * 4, 0);
    dc->Flush();
    CHECK(surface->EndDraw());
    return S_OK;
}

void pump(unsigned duration)
{
    const auto start = GetTickCount();
    while (GetTickCount() - start < duration) {
        MSG m{};
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        Sleep(20);
    }
}

HRESULT draw(HWND window, D3D_DRIVER_TYPE driver, bool large)
{
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> dc;
    CHECK(D3D11CreateDevice(nullptr, driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr,
                            0, D3D11_SDK_VERSION, &device.ptr, nullptr, &dc.ptr));
    Com<IDXGIDevice> dxgi;
    CHECK(device->QueryInterface(__uuidof(IDXGIDevice), dxgi.out()));
    Com<IDCompositionDevice> compositor;
    CHECK(DCompositionCreateDevice(dxgi.ptr, __uuidof(IDCompositionDevice), compositor.out()));
    Com<IDCompositionTarget> target;
    CHECK(compositor->CreateTargetForHwnd(window, TRUE, &target.ptr));
    Com<IDCompositionVisual> root, child, cover;
    CHECK(compositor->CreateVisual(&root.ptr));
    CHECK(compositor->CreateVisual(&child.ptr));
    CHECK(compositor->CreateVisual(&cover.ptr));
    CHECK(target->SetRoot(root.ptr));
    CHECK(root->AddVisual(child.ptr, TRUE, nullptr));
    Com<IDCompositionVirtualSurface> surface;
    CHECK(compositor->CreateVirtualSurface(8192, 8192, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_PREMULTIPLIED, &surface.ptr));
    CHECK(child->SetContent(surface.ptr));
    // The same view of a larger logical surface crosses texture boundaries.
    const LONG x = large ? 2048 : 320, y = large ? 1024 : 180;
    CHECK(child->SetOffsetX(float(320 - x)));
    CHECK(child->SetOffsetY(float(180 - y)));
    CHECK(paint(surface.ptr, dc.ptr, {0, 0, x, y}, 0xff24aeaa));
    CHECK(paint(surface.ptr, dc.ptr, {x, 0, x * 2, y}, 0xffef7826));
    CHECK(paint(surface.ptr, dc.ptr, {0, y, x, y * 2}, 0xff343e8d));
    CHECK(paint(surface.ptr, dc.ptr, {x, y, x * 2, y * 2}, 0xffc32856));
    CHECK(compositor->Commit());
    CHECK(compositor->WaitForCommitCompletion());
    CHECK(paint(surface.ptr, dc.ptr, {x - 40, y - 36, x + 40, y + 36}, 0xffffffff));
    Com<IDCompositionSurface> solid;
    CHECK(compositor->CreateSurface(640, 360, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_PREMULTIPLIED, &solid.ptr));
    CHECK(paint(solid.ptr, dc.ptr, {0, 0, 640, 360}, 0xff889900));
    CHECK(cover->SetContent(solid.ptr));
    CHECK(root->AddVisual(cover.ptr, TRUE, child.ptr));
    CHECK(compositor->Commit());
    CHECK(compositor->WaitForCommitCompletion());
    pump(200);
    CHECK(root->RemoveAllVisuals());
    CHECK(compositor->Commit());
    CHECK(compositor->WaitForCommitCompletion());
    CHECK(root->AddVisual(child.ptr, TRUE, nullptr));
    CHECK(compositor->Commit());
    CHECK(compositor->WaitForCommitCompletion());
    std::puts("DComp frame ready");
    pump(9000);
    CHECK(target->SetRoot(nullptr));
    CHECK(compositor->Commit());
    return S_OK;
}
} // namespace

int main(int argc, char** argv)
{
    bool hardware = false, large = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--hardware")) hardware = true;
        else if (!std::strcmp(argv[i], "--large")) large = true;
        else return 1;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 2;
    WNDCLASSW cls{};
    cls.lpfnWndProc = DefWindowProcW;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"DirectCompositionProbe";
    cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    if (!RegisterClassW(&cls)) return 3;
    HWND window = CreateWindowExW(WS_EX_TOPMOST, cls.lpszClassName, L"DirectComposition", WS_VISIBLE | WS_POPUP,
                                   144, 192, 640, 360, nullptr, nullptr, cls.hInstance, nullptr);
    if (!window) return 4;
    UpdateWindow(window);
    HRESULT status = draw(window, hardware ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP, large);
    DestroyWindow(window);
    CoUninitialize();
    return FAILED(status) ? 5 : 0;
}
