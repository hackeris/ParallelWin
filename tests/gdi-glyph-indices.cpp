// Run with Simplified Chinese fonts installed. Link gdi32 and usp10.
// Check the face before asking Uniscribe to lay out text in it, as OpenTTD does.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <usp10.h>

#include <cstdio>
#include <vector>

namespace {
bool contains(const GLYPHSET& ranges, WCHAR ch)
{
    for (DWORD i = 0; i < ranges.cRanges; ++i) {
        const auto& r = ranges.ranges[i];
        if (ch >= r.wcLow && ch < r.wcLow + r.cGlyphs) return true;
    }
    return false;
}

bool check(HDC dc, const wchar_t* name, bool chinese)
{
    auto font = CreateFontW(-17, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS, 0,
                            ANTIALIASED_QUALITY, 0, name);
    if (!font) return false;
    auto old = SelectObject(dc, font);
    if (!old || old == HGDI_ERROR) {
        DeleteObject(font);
        return false;
    }
    constexpr wchar_t text[] = L"A\u4e2d\u6587";
    const DWORD size = GetFontUnicodeRanges(dc, nullptr);
    std::vector<BYTE> data(size);
    auto* ranges = reinterpret_cast<GLYPHSET*>(data.data());
    BYTE maxp[2] = {};
    WORD indices[3] = {};
    bool ok = size >= sizeof(GLYPHSET) && GetFontUnicodeRanges(dc, ranges) == size &&
              GetFontData(dc, 0x7078616d, 4, maxp, sizeof(maxp)) == sizeof(maxp) &&
              GetGlyphIndicesW(dc, text, 3, indices, GGI_MARK_NONEXISTING_GLYPHS) == 3;
    const unsigned count = (maxp[0] << 8) | maxp[1];
    for (int i = 0; ok && i < 3; ++i) {
        const bool exists = i == 0 || chinese;
        ok = contains(*ranges, text[i]) == exists &&
             (exists ? indices[i] > 0 && indices[i] < count : indices[i] == 0xffff);
    }

    if (chinese) {
        SCRIPT_ITEM items[3] = {};
        SCRIPT_CACHE cache = nullptr;
        SCRIPT_VISATTR attributes[16] = {};
        WORD glyphs[16] = {}, clusters[2] = {};
        int runs = 0, length = 0;
        ok = ok && SUCCEEDED(ScriptItemize(text + 1, 2, 3, nullptr, nullptr, items, &runs)) && runs == 1 &&
             SUCCEEDED(ScriptShape(dc, &cache, text + 1, 2, 16, &items[0].a, glyphs, clusters, attributes, &length)) &&
             length == 2 && glyphs[0] == indices[1] && glyphs[1] == indices[2];
        ScriptFreeCache(&cache);
    }
    std::printf("face=%ls count=%u indices=%04x,%04x,%04x %s\n", name, count, indices[0], indices[1], indices[2],
                ok ? "OK" : "FAIL");
    SelectObject(dc, old);
    DeleteObject(font);
    return ok;
}
} // namespace

int main()
{
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return 2;
    bool ok = check(dc, L"Arial", false);
    ok &= check(dc, L"Segoe UI", false);
    ok &= check(dc, L"Microsoft YaHei UI", true);
    ok &= check(dc, L"SimSun", true);
    DeleteDC(dc);
    return ok ? 0 : 1;
}
