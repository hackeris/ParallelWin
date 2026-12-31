// Exercise the same font file through GDI and DirectWrite, including a
// non-first face in a TrueType collection. Link dwrite, gdi32 and uuid.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwrite.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
template<class T> struct Com {
    T* value = nullptr;
    ~Com() { if (value) value->Release(); }
    T* operator->() const { return value; }
};

struct Realization {
    DWORD size, flags, cache, instance, files;
    WORD index, simulations;
};

struct FileInfo {
    FILETIME written;
    UINT64 bytes;
    wchar_t path[1024];
};

bool check_file(HDC dc, IDWriteFontFace* face)
{
    using Realize = BOOL (WINAPI*)(HDC, Realization*);
    using Info = BOOL (WINAPI*)(DWORD, DWORD, FileInfo*, SIZE_T, SIZE_T*);
    using Data = BOOL (WINAPI*)(DWORD, DWORD, UINT64, void*, SIZE_T);
    const auto gdi = GetModuleHandleW(L"gdi32.dll");
    auto realize = reinterpret_cast<Realize>(GetProcAddress(gdi, "GetFontRealizationInfo"));
    auto info = reinterpret_cast<Info>(GetProcAddress(gdi, "GetFontFileInfo"));
    auto data = reinterpret_cast<Data>(GetProcAddress(gdi, "GetFontFileData"));
    Realization ri{sizeof(Realization)};
    if (!realize || !info || !data || !realize(dc, &ri) || ri.files != 1 || ri.index != face->GetIndex()) return false;
    FileInfo fi{};
    SIZE_T need = 0;
    if (info(ri.instance, 0, &fi, 16, &need) || GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
        need <= 16 || need > sizeof fi || !info(ri.instance, 0, &fi, sizeof fi, &need)) return false;
    WIN32_FILE_ATTRIBUTE_DATA attr{};
    if (!GetFileAttributesExW(fi.path, GetFileExInfoStandard, &attr) ||
        CompareFileTime(&fi.written, &attr.ftLastWriteTime) != 0 ||
        ((UINT64(attr.nFileSizeHigh) << 32) | attr.nFileSizeLow) != fi.bytes) return false;
    std::array<BYTE, 12> file{}, member{}, collection{};
    if (!data(ri.instance, 0, 0, file.data(), file.size()) ||
        GetFontData(dc, 0, 0, member.data(), member.size()) != member.size()) return false;
    const auto got = GetFontData(dc, 0x66637474, 0, collection.data(), collection.size()); // 'ttcf'
    if (std::memcmp(file.data(), "ttcf", 4) == 0) {
        if (got != collection.size() || file != collection || file == member) return false;
        std::array<BYTE, 4> offset{};
        if (GetFontData(dc, 0x66637474, 12 + ri.index * 4, offset.data(), offset.size()) != offset.size()) return false;
        DWORD position = 0;
        for (auto byte : offset) position = (position << 8) | byte;
        if (!data(ri.instance, 0, position, collection.data(), collection.size()) || member != collection) return false;
    } else if (got != GDI_ERROR || file != member) return false;
    return !data(ri.instance, 0, fi.bytes, file.data(), 1) && !info(ri.instance, 1, &fi, sizeof fi, &need);
}

bool check_font(IDWriteGdiInterop* interop, HDC dc, HGDIOBJ font)
{
    auto old = SelectObject(dc, font);
    if (!old || old == HGDI_ERROR) return false;
    Com<IDWriteFontFace> face;
    LOGFONTW logical{};
    const auto status = interop->CreateFontFaceFromHdc(dc, &face.value);
    const bool ok = SUCCEEDED(status) && face.value && face->GetGlyphCount() &&
                    SUCCEEDED(interop->ConvertFontFaceToLOGFONT(face.value, &logical)) &&
                    logical.lfFaceName[0] && check_file(dc, face.value);
    SelectObject(dc, old);
    std::printf("hr=%08lx index=%u glyphs=%u %s\n", status, face.value ? face->GetIndex() : 0,
                face.value ? unsigned(face->GetGlyphCount()) : 0, ok ? "OK" : "FAIL");
    return ok;
}

int CALLBACK count_family(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM count)
{
    ++*reinterpret_cast<int*>(count);
    return 1;
}

// Use the installed font to test a private copy without shipping a font.
// Give it a unique family so a fallback to the original is detectable.
bool check_memory(IDWriteGdiInterop* interop, HDC dc)
{
    LOGFONTW lf{};
    lf.lfHeight = -24;
    lf.lfCharSet = DEFAULT_CHARSET;
    lstrcpyW(lf.lfFaceName, L"Arial");
    auto font = CreateFontIndirectW(&lf);
    auto old = SelectObject(dc, font);
    DWORD size = GetFontData(dc, 0, 0, nullptr, 0);
    std::vector<BYTE> bytes(size != GDI_ERROR ? size : 0);
    bool ok = !bytes.empty() && GetFontData(dc, 0, 0, bytes.data(), size) == size;
    SelectObject(dc, old);
    DeleteObject(font);
    if (!ok) return false;
    const BYTE original[]{0, 'A', 0, 'r', 0, 'i', 0, 'a', 0, 'l'};
    const BYTE family[]{0, 'P', 0, 'w', 0, 'T', 0, 's', 0, 't'};
    for (size_t i = 0; i + sizeof family <= bytes.size(); ++i) {
        if (!std::memcmp(bytes.data() + i, original, sizeof original))
            std::memcpy(bytes.data() + i, family, sizeof family);
    }
    DWORD added = 0;
    HANDLE handle = AddFontMemResourceEx(bytes.data(), size, nullptr, &added);
    if (!handle) return false;
    std::memset(bytes.data(), 0, bytes.size());
    lstrcpyW(lf.lfFaceName, L"PwTst");
    int enumerated = 0;
    EnumFontFamiliesExW(dc, &lf, count_family, reinterpret_cast<LPARAM>(&enumerated), 0);
    font = CreateFontIndirectW(&lf);
    old = SelectObject(dc, font);
    Com<IDWriteFontFace> face;
    wchar_t name[LF_FACESIZE]{};
    ok = added == 1 && !enumerated && GetTextFaceW(dc, LF_FACESIZE, name) &&
         !lstrcmpiW(name, lf.lfFaceName) && SUCCEEDED(interop->CreateFontFaceFromHdc(dc, &face.value)) &&
         face.value && face->GetGlyphCount() && GetFontData(dc, 0, 0, nullptr, 0) == size;
    SelectObject(dc, old);
    DeleteObject(font);
    ok = RemoveFontMemResourceEx(handle) && !RemoveFontMemResourceEx(handle) && ok;
    std::printf("private font: added=%lu enumerated=%d name=%ls %s\n",
                added, enumerated, name, ok ? "OK" : "FAIL");
    return ok;
}
} // namespace

int main()
{
    Com<IDWriteFactory> factory;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(&factory.value)))) return 2;
    Com<IDWriteGdiInterop> interop;
    if (FAILED(factory->GetGdiInterop(&interop.value))) return 3;
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return 4;
    bool ok = true;
    for (int id : {OEM_FIXED_FONT, ANSI_FIXED_FONT, ANSI_VAR_FONT, SYSTEM_FONT, DEVICE_DEFAULT_FONT,
                   SYSTEM_FIXED_FONT, DEFAULT_GUI_FONT}) {
        std::printf("stock=%d ", id);
        ok &= check_font(interop.value, dc, GetStockObject(id));
    }
    for (const wchar_t* name : {L"Segoe UI", L"Courier New", L"Microsoft YaHei UI", L"SimSun", L"Cambria"}) {
        LOGFONTW lf{};
        lf.lfHeight = -20;
        lf.lfWeight = FW_NORMAL;
        lf.lfCharSet = DEFAULT_CHARSET;
        lstrcpynW(lf.lfFaceName, name, LF_FACESIZE);
        auto font = CreateFontIndirectW(&lf);
        std::printf("font=%ls ", name);
        ok &= check_font(interop.value, dc, font);
        DeleteObject(font);
    }
    ok &= check_memory(interop.value, dc);
    DeleteDC(dc);
    return ok ? 0 : 1;
}
