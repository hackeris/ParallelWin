#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>

// A read-only Edit gets its font when an installer shows the destination path.
// USER32 also makes this query from a 32-bit window procedure under WOW64.
int main()
{
    if (!std::freopen("C:\\EditFontProbe.txt", "w", stdout)) return 2;
    using GetCharWidthInfo = BOOL(WINAPI *)(HDC, LONG *);
    auto query = reinterpret_cast<GetCharWidthInfo>(
        GetProcAddress(LoadLibraryW(L"win32u.dll"), "NtGdiGetCharWidthInfo"));
    HDC dc = CreateCompatibleDC(nullptr);
    if (!query || !dc) return 3;

    // CHWIDTHINFO has three LONGs on all architectures.
    constexpr LONG marker = 0x12345678;
    LONG widths[] = {marker, marker, marker, marker, marker};
    const BOOL ok = query(dc, widths + 1);
    DeleteDC(dc);
    std::printf("widths=%ld,%ld,%ld markers=%lx,%lx\n",
                widths[1], widths[2], widths[3], widths[0], widths[4]);
    std::fflush(stdout);
    if (!ok || widths[0] != marker || widths[4] != marker ||
        widths[1] == marker || widths[2] == marker || widths[3] == marker) return 4;

    HWND edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"Edit", L"", WS_POPUP | ES_READONLY | ES_AUTOHSCROLL,
                                0, 0, 400, 40, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!edit) return 5;
    SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    constexpr wchar_t path[] = L"C:\\Program Files\\Example";
    wchar_t text[MAX_PATH]{};
    const bool matches = SetWindowTextW(edit, path) && GetWindowTextW(edit, text, MAX_PATH) &&
                         !lstrcmpW(text, path);
    DestroyWindow(edit);
    if (!matches) return 6;
    std::puts("EDIT_FONT_OK");
    return 0;
}
