#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <vector>

static std::uint32_t pixels(const std::vector<BYTE>& bytes)
{
    std::uint32_t hash = 2166136261u;
    for (const auto byte : bytes) hash = (hash ^ byte) * 16777619;
    return hash;
}

int main()
{
    if (!std::freopen("C:\\FontMetricsProbe.txt", "w", stdout)) return 2;
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return 3;
    MAT2 identity{};
    identity.eM11.value = identity.eM22.value = 1;
    bool good = true;
    for (const wchar_t* face : {L"Segoe UI", L"Microsoft YaHei UI", L"System"}) {
        LOGFONTW options{};
        options.lfHeight = -28;
        options.lfWeight = FW_BOLD;
        options.lfItalic = TRUE;
        options.lfCharSet = DEFAULT_CHARSET;
        lstrcpynW(options.lfFaceName, face, LF_FACESIZE);
        HFONT font = CreateFontIndirectW(&options);
        if (!font) return 4;
        auto previous = SelectObject(dc, font);
        for (const float scale : {1.0f, 1.25f}) {
            SetGraphicsMode(dc, GM_ADVANCED);
            const XFORM transform{scale, 0, 0, scale, 0, 0};
            SetWorldTransform(dc, &transform);
            const wchar_t text[] = L"Windows \u6d4b\u8bd5 Office";
            SIZE extent{};
            good &= !!GetTextExtentPoint32W(dc, text, lstrlenW(text), &extent);
            std::printf("face=%ls scale=%.2f extent=%ld,%ld\n", face, scale, extent.cx, extent.cy);
            for (const unsigned ch : {0x21u, 0x41u, 0x6d4bu, 0x8bd5u}) {
                ABC abc{};
                GLYPHMETRICS metrics{}, drawn{};
                good &= !!GetCharABCWidthsW(dc, ch, ch, &abc);
                auto status = GetGlyphOutlineW(dc, ch, GGO_METRICS, &metrics, 0, nullptr, &identity);
                auto size = GetGlyphOutlineW(dc, ch, GGO_GRAY8_BITMAP, &drawn, 0, nullptr, &identity);
                if (status == GDI_ERROR || size == GDI_ERROR || size > 1024 * 1024) return 5;
                std::vector<BYTE> bitmap(size);
                if (size) good &= GetGlyphOutlineW(dc, ch, GGO_GRAY8_BITMAP, &drawn, size, bitmap.data(), &identity) == size;
                good &= metrics.gmCellIncX == drawn.gmCellIncX && metrics.gmBlackBoxX == drawn.gmBlackBoxX;
                std::printf("%04x abc=%d,%u,%d bounds=%u,%u adv=%d bytes=%lu pixels=%08x\n",
                            ch, abc.abcA, abc.abcB, abc.abcC, metrics.gmBlackBoxX, metrics.gmBlackBoxY,
                            metrics.gmCellIncX, static_cast<unsigned long>(size), pixels(bitmap));
            }
        }
        SelectObject(dc, previous);
        DeleteObject(font);
    }
    DeleteDC(dc);
    std::printf("FONT_METRICS %s\n", good ? "PASS" : "FAIL");
    return good ? 0 : 1;
}
