// Windows on ARM supplies the Direct3D 8 runtime in the x86 system directory.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d8.h>
#include <cstdio>

#define CHECK(call) do { HRESULT hr = (call); if (FAILED(hr)) { \
    std::printf("D3D8_FAIL %s %08lx\n", #call, hr); return 1; } } while (0)

int main()
{
    HMODULE library = LoadLibraryW(L"d3d8.dll");
    auto create = reinterpret_cast<decltype(&Direct3DCreate8)>(GetProcAddress(library, "Direct3DCreate8"));
    if (!create) return std::printf("D3D8_FAIL runtime error=%lu\n", GetLastError()), 1;
    IDirect3D8* api = create(D3D_SDK_VERSION);
    if (!api) return std::puts("D3D8_FAIL create"), 1;
    D3DADAPTER_IDENTIFIER8 adapter{};
    CHECK(api->GetAdapterIdentifier(0, D3DENUM_NO_WHQL_LEVEL, &adapter));
    std::printf("D3D8 %s, %s vendor=%04lx\n", adapter.Description, adapter.Driver, adapter.VendorId);
    HWND window = CreateWindowA("STATIC", "Direct3D 8", WS_POPUP | WS_VISIBLE, 80, 80, 320, 240,
                                nullptr, nullptr, nullptr, nullptr);
    if (!window) return 1;
    D3DPRESENT_PARAMETERS p{};
    p.Windowed = TRUE;
    p.hDeviceWindow = window;
    p.BackBufferWidth = 320;
    p.BackBufferHeight = 240;
    p.BackBufferCount = 1;
    p.BackBufferFormat = D3DFMT_X8R8G8B8;
    p.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
    p.SwapEffect = D3DSWAPEFFECT_DISCARD;
    IDirect3DDevice8* d = nullptr;
    CHECK(api->CreateDevice(0, D3DDEVTYPE_HAL, window, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &p, &d));
    CHECK(d->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE));
    CHECK(d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
    CHECK(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    CHECK(d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE));
    struct Vertex { float x, y, z, w; DWORD color; };
    for (int i = 0; i < 4; ++i) {
        DWORD color = i % 2 ? 0xff2060e0 : 0xffc04810;
        Vertex vertices[] = {{0,0,.5f,1,color},{160,0,.5f,1,color},{0,240,.5f,1,color},{160,240,.5f,1,color}};
        CHECK(d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff00ff00, 1, 0));
        CHECK(d->BeginScene());
        CHECK(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, vertices, sizeof(Vertex)));
        CHECK(d->EndScene());
        IDirect3DSurface8* target = nullptr;
        CHECK(d->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &target));
        D3DLOCKED_RECT bits{};
        CHECK(target->LockRect(&bits, nullptr, D3DLOCK_READONLY));
        auto row = reinterpret_cast<DWORD*>(static_cast<char*>(bits.pBits) + 88 * bits.Pitch);
        const DWORD left = row[66] & 0xffffff, right = row[240] & 0xffffff;
        CHECK(target->UnlockRect());
        target->Release();
        CHECK(d->Present(nullptr, nullptr, nullptr, nullptr));
        HDC dc = GetDC(window);
        COLORREF pixel = GetPixel(dc, 66, 88);
        ReleaseDC(window, dc);
        std::printf("D3D8 frame=%d pixels=%06lx,%06lx window=%06lx\n", i, left, right, pixel);
        if (left != (color & 0xffffff) || right != 0x00ff00 || pixel != RGB(color >> 16, color >> 8, color)) return 1;
    }
    d->Release();
    api->Release();
    DestroyWindow(window);
    std::puts("D3D8_OK");
    return 0;
}
