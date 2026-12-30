// Exercise logical/device mapping via the public GDI entry points.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>

namespace {
bool within_one(LONG a, LONG b) { return std::abs(a - b) <= 1; }

bool fixed(HDC dc, int mode, int units, int mm)
{
    const int saved = SaveDC(dc);
    if (!saved) return false;
    const int old = SetMapMode(dc, mode);
    const int vx = GetDeviceCaps(dc, HORZRES), vy = GetDeviceCaps(dc, VERTRES);
    const int wx = MulDiv(GetDeviceCaps(dc, HORZSIZE), units, mm);
    const int wy = MulDiv(GetDeviceCaps(dc, VERTSIZE), units, mm);
    SIZE window{}, view{};
    const bool extents = GetWindowExtEx(dc, &window) && GetViewportExtEx(dc, &view) &&
        window.cx == wx && window.cy == wy && view.cx == vx && view.cy == -vy;
    POINT p[2]{{wx, wy}, {-wx, -wy}};
    const bool forward = LPtoDP(dc, p, 2) && within_one(p[0].x, vx) && within_one(p[0].y, -vy) &&
        within_one(p[1].x, -vx) && within_one(p[1].y, vy);
    const bool back = DPtoLP(dc, p, 2) && within_one(p[0].x, wx) && within_one(p[0].y, wy) &&
        within_one(p[1].x, -wx) && within_one(p[1].y, -wy);
    const bool ok = old == MM_TEXT && GetMapMode(dc) == mode && extents && forward && back;
    std::printf("mode=%d old=%d ext=%ld,%ld/%ld,%ld forward=%d inverse=%d ok=%d\n", mode, old,
                window.cx, window.cy, view.cx, view.cy, forward, back, ok);
    return RestoreDC(dc, saved) && GetMapMode(dc) == MM_TEXT && ok;
}

bool isotropic(HDC dc)
{
    const int saved = SaveDC(dc);
    SIZE v{}, w{}, actual{};
    const bool ok = saved && SetMapMode(dc, MM_ISOTROPIC) == MM_TEXT &&
        GetWindowExtEx(dc, &w) && GetViewportExtEx(dc, &v) &&
        SetWindowExtEx(dc, w.cx * 2, w.cy, nullptr) &&
        SetViewportExtEx(dc, v.cx, v.cy, nullptr) && GetViewportExtEx(dc, &actual) &&
        actual.cx == v.cx && within_one(actual.cy, v.cy / 2);
    std::printf("isotropic=%d original=%ld,%ld result=%ld,%ld\n", ok, v.cx, v.cy, actual.cx, actual.cy);
    return RestoreDC(dc, saved) && ok;
}

bool raster(HDC dc)
{
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = 96;
    info.bmiHeader.biHeight = -96;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* pixels{};
    const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!bitmap || !pixels) return false;
    HGDIOBJ old = SelectObject(dc, bitmap);
    PatBlt(dc, 0, 0, 96, 96, BLACKNESS);
    const int saved = SaveDC(dc);
    const bool mode = saved && SetMapMode(dc, MM_ANISOTROPIC) == MM_TEXT &&
        SetWindowExtEx(dc, 4, 4, nullptr) && SetViewportExtEx(dc, 8, -12, nullptr) &&
        SetWindowOrgEx(dc, 3, -4, nullptr) && SetViewportOrgEx(dc, 11, 59, nullptr);
    POINT points[2]{{3,-4}, {6,1}};
    const bool forward = LPtoDP(dc, points, 2) && points[0].x == 11 && points[0].y == 59 &&
        points[1].x == 17 && points[1].y == 44;
    const LONG x = points[1].x, y = points[1].y;
    const bool back = DPtoLP(dc, points, 2) && points[0].x == 3 && points[0].y == -4 &&
        points[1].x == 6 && points[1].y == 1;
    constexpr COLORREF color = RGB(62, 140, 245);
    const bool put = SetPixel(dc, 6, 1, color) == color;
    const bool fill = PatBlt(dc, 10, 2, 4, 3, WHITENESS);
    const bool restore = RestoreDC(dc, saved) && GetMapMode(dc) == MM_TEXT;
    const bool pixel = GetPixel(dc, 17, 44) == color;
    constexpr COLORREF white = RGB(255, 255, 255);
    const bool rect = GetPixel(dc, 25, 32) == white && GetPixel(dc, 32, 40) == white &&
        GetPixel(dc, 33, 40) == 0 && GetPixel(dc, 25, 41) == 0;
    std::printf("variable=%d forward=%d (%ld,%ld) inverse=%d draw=%d/%d restore=%d pixel=%d rect=%d\n",
                mode, forward, x, y, back, put, fill, restore, pixel, rect);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    return mode && forward && back && put && fill && restore && pixel && rect;
}
bool transfers(HDC dc)
{
    // Copy between DCs with independent axes. Verify the scaled *pixels*
    // on the DIB, plus both sides of the clipping boundary.
    HDC src = CreateCompatibleDC(dc);
    if (!src) return false;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = 64;
    bi.bmiHeader.biHeight = -64;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* from{};
    void* to{};
    const HBITMAP a = CreateDIBSection(src, &bi, DIB_RGB_COLORS, &from, nullptr, 0);
    const HBITMAP b = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &to, nullptr, 0);
    if (!a || !b || !from || !to) return false;
    const auto oldSrc = SelectObject(src, a), oldDst = SelectObject(dc, b);
    PatBlt(src, 0, 0, 64, 64, BLACKNESS);
    PatBlt(src, 0, 0, 4, 2, WHITENESS);
    PatBlt(dc, 0, 0, 64, 64, BLACKNESS);
    const int saved = SaveDC(dc);
    const bool mapping = SetMapMode(dc, MM_ANISOTROPIC) && SetWindowExtEx(dc, 1, 1, nullptr) &&
        SetViewportExtEx(dc, 3, -2, nullptr) && SetViewportOrgEx(dc, 4, 40, nullptr);
    const bool clipping = IntersectClipRect(dc, 2, 2, 9, 7) == SIMPLEREGION;
    RECT clip{};
    const bool clipped = GetClipBox(dc, &clip) == SIMPLEREGION && clip.left == 2 &&
        clip.top == 2 && clip.right == 9 && clip.bottom == 7;
    const bool copied = BitBlt(dc, 1, 1, 8, 6, src, 0, 0, SRCCOPY);
    const bool restored = RestoreDC(dc, saved);
    GdiFlush();
    int misses = 0;
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            const DWORD expected = x >= 10 && x < 19 && y >= 34 && y < 36 ? 0xffffff : 0;
            if ((static_cast<const DWORD*>(to)[y * 64 + x] & 0xffffff) != expected) ++misses;
        }
    std::printf("transfer=%d clip=%d/%d (%ld,%ld,%ld,%ld) copy=%d restore=%d missed=%d\n",
                mapping, clipping, clipped, clip.left, clip.top, clip.right, clip.bottom, copied, restored, misses);
    auto* pattern = static_cast<DWORD*>(to);
    for (DWORD i = 0; i < 64 * 64; ++i) pattern[i] = i + 1;
    const int checkpoint = SaveDC(dc);
    const bool overlap = checkpoint && SetMapMode(dc, MM_ANISOTROPIC) &&
        SetWindowExtEx(dc, 1, 1, nullptr) && SetViewportExtEx(dc, 2, 2, nullptr) &&
        BitBlt(dc, 2, 1, 32, 32, dc, -1, 0, SRCCOPY);
    if (checkpoint) RestoreDC(dc, checkpoint);
    GdiFlush();
    int errors = 0;
    for (DWORD y = 0; y < 64; ++y)
        for (DWORD x = 0; x < 64; ++x) {
            const DWORD expected = x >= 6 && y >= 2 ? (y - 2) * 64 + x - 6 : y * 64 + x;
            if ((pattern[y * 64 + x] & 0xffffff) != expected + 1) ++errors;
        }
    std::printf("overlap=%d missed=%d\n", overlap, errors);
    SelectObject(src, oldSrc);
    SelectObject(dc, oldDst);
    DeleteObject(a);
    DeleteObject(b);
    DeleteDC(src);
    return mapping && clipping && clipped && copied && restored && !misses && overlap && !errors;
}

bool page_world(HDC dc)
{
    const int saved = SaveDC(dc);
    XFORM m{2, 0, 0, 3, 3, -4};
    const bool mode = SetGraphicsMode(dc, GM_ADVANCED) && SetWorldTransform(dc, &m) &&
        SetMapMode(dc, MM_ANISOTROPIC) && SetWindowExtEx(dc, 1, 1, nullptr) &&
        SetViewportExtEx(dc, 4, -5, nullptr) && SetWindowOrgEx(dc, 3, -4, nullptr) &&
        SetViewportOrgEx(dc, 11, 59, nullptr);
    POINT p{2, 3};
    const bool forward = LPtoDP(dc, &p, 1) && p.x == 27 && p.y == 14;
    const LONG x = p.x, y = p.y;
    const bool inverse = DPtoLP(dc, &p, 1) && p.x == 2 && p.y == 3;
    std::printf("world=%d forward=%d (%ld,%ld) inverse=%d (%ld,%ld)\n",
                mode, forward, x, y, inverse, p.x, p.y);
    XFORM quarter{0, -1, 1, 0, 3, -4};
    POINT turn{2, 3};
    const bool rotate = SetWorldTransform(dc, &quarter) && LPtoDP(dc, &turn, 1) &&
        turn.x == 23 && turn.y == 69;
    const bool undo = DPtoLP(dc, &turn, 1) && turn.x == 2 && turn.y == 3;
    std::printf("quarter=%d undo=%d\n", rotate, undo);
    return RestoreDC(dc, saved) && mode && forward && inverse && rotate && undo;
}

}

int main()
{
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return 2;
    bool ok = fixed(dc, MM_LOMETRIC, 10, 1);
    ok &= fixed(dc, MM_HIMETRIC, 100, 1);
    ok &= fixed(dc, MM_LOENGLISH, 1000, 254);
    ok &= fixed(dc, MM_HIENGLISH, 10000, 254);
    ok &= fixed(dc, MM_TWIPS, 14400, 254);
    ok &= isotropic(dc);
    ok &= raster(dc);
    ok &= transfers(dc);
    ok &= page_world(dc);
    ok &= !SetMapMode(dc, 0) && GetMapMode(dc) == MM_TEXT;
    DeleteDC(dc);
    if (!ok) return 1;
    std::puts("GDI_MAPPING_OK");
    return 0;
}
