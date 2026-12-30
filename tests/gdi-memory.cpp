// Exercise the same GDI contract as IDXGISurface1::GetDC, including padded
// rows that do not match the bitmap's nominal width.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <initializer_list>

namespace {
// Public D3DKMT_CREATEDCFROMMEMORY / D3DKMT_DESTROYDCFROMMEMORY layouts.
// The Windows GNU toolchain does not ship the WDK headers.
struct CreateArgs {
    void* data;
    UINT format;
    UINT width, height, pitch;
    HDC device;
    PALETTEENTRY* colors;
    HDC dc;
    HBITMAP bitmap;
};
struct DestroyArgs { HDC dc; HBITMAP bitmap; };

bool test() {
    HDC screen = GetDC(nullptr);
    HDC compatible = CreateCompatibleDC(screen);
    if (!screen || !compatible || GetObjectType(screen) != OBJ_DC ||
        GetObjectType(compatible) != OBJ_MEMDC || GetLayout(compatible) != 0 ||
        SetLayout(compatible, LAYOUT_RTL) == GDI_ERROR || GetLayout(compatible) != LAYOUT_RTL ||
        GetObjectType(compatible) != OBJ_MEMDC || !DeleteDC(compatible)) return false;

    HMODULE mod = GetModuleHandleW(L"gdi32.dll");
    auto create = reinterpret_cast<LONG (WINAPI*)(CreateArgs*)>(GetProcAddress(mod, "D3DKMTCreateDCFromMemory"));
    auto destroy = reinterpret_cast<LONG (WINAPI*)(DestroyArgs*)>(GetProcAddress(mod, "D3DKMTDestroyDCFromMemory"));
    if (!create || !destroy) return false;
    constexpr unsigned w = 67, h = 43, stride = 80;
    std::uint32_t pixels[stride * h];
    for (unsigned format : {21u, 22u}) {  // A8R8G8B8, X8R8G8B8
        for (auto& p : pixels) p = 0x123456;
        CreateArgs args{pixels, format, w, h, stride * 4, screen, nullptr, nullptr, nullptr};
        if (create(&args) < 0) return false;
        HGDIOBJ current = GetCurrentObject(args.dc, OBJ_BITMAP);
        DIBSECTION info{};
        int n = GetObjectW(current, sizeof(info), &info);
        printf("format %u type=%lu size=%d bitmap=%ldx%ld pitch=%ld\n", format, GetObjectType(args.dc),
               n, info.dsBm.bmWidth, info.dsBm.bmHeight, info.dsBm.bmWidthBytes);
        if (GetObjectType(args.dc) != OBJ_MEMDC || current != args.bitmap || n != sizeof(info) ||
            info.dsBm.bmWidth != w || info.dsBm.bmHeight != h || info.dsBm.bmWidthBytes != stride * 4 ||
            info.dsBm.bmBitsPixel != 32 || info.dsBm.bmBits != pixels || info.dsBmih.biHeight != h ||
            info.dsBmih.biCompression != BI_RGB || info.dsBmih.biSizeImage) return false;
        const COLORREF color = RGB(8, 30, 215);
        if (GetPixel(args.dc, 0, 0) != RGB(0x12, 0x34, 0x56) ||
            SetPixel(args.dc, w - 1, 0, color) != color || !GdiFlush()) return false;
        for (unsigned i = 0; i < stride * h; ++i) {
            const unsigned expected = i == w - 1 ? 0x081ed7 : 0x123456;
            if ((pixels[i] & 0xffffff) != expected) return false;
        }
        DestroyArgs close{args.dc, args.bitmap};
        if (destroy(&close) < 0) return false;
    }
    ReleaseDC(nullptr, screen);
    return true;
}
}  // namespace

int main() {
    const bool ok = test();
    puts(ok ? "GDI_MEMORY_OK" : "GDI_MEMORY_FAIL");
    return ok ? 0 : 1;
}
