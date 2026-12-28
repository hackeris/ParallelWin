#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>

int main()
{
    if (!std::freopen("C:\\HiddenWindowDcProbe.txt", "w", stdout)) return 2;
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = L"ParallelWinHiddenDcProbe";
    wc.hInstance = GetModuleHandleW(nullptr);
    if (!RegisterClassW(&wc)) return 3;
    HWND window = CreateWindowExW(0, wc.lpszClassName, L"Hidden DC probe", WS_POPUP,
                                  50, 50, 140, 120, nullptr, nullptr, wc.hInstance, nullptr);
    if (!window) return 4;
    HDC source = GetDC(window);
    HDC memory = CreateCompatibleDC(source);
    HBITMAP bitmap = CreateCompatibleBitmap(source, 4, 4);
    if (!source || !memory || !bitmap) return 5;
    const auto previous = SelectObject(memory, bitmap);
    RECT clip{};
    const int hidden_clip = GetClipBox(source, &clip);
    SetPixel(memory, 0, 0, RGB(1, 2, 3));
    const BOOL copied = BitBlt(memory, 0, 0, 1, 1, source, 0, 0, SRCCOPY);
    const COLORREF hidden = GetPixel(memory, 0, 0);
    ReleaseDC(window, source);

    ShowWindow(window, SW_SHOWNOACTIVATE);
    source = GetDC(window);
    const int visible_clip = GetClipBox(source, &clip);
    const COLORREF wanted = RGB(31, 130, 221);
    SetPixel(source, 2, 2, wanted);
    const COLORREF first = GetPixel(source, 2, 2);
    ReleaseDC(window, source);
    const BOOL sized = SetWindowPos(window, nullptr, 0, 0, 200, 160, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER);
    source = GetDC(window);
    const COLORREF resized = GetPixel(source, 2, 2);
    ReleaseDC(window, source);

    DestroyWindow(window);
    SelectObject(memory, previous);
    DeleteObject(bitmap);
    DeleteDC(memory);
    const bool ok = copied && sized && hidden_clip == NULLREGION && visible_clip != ERROR &&
                    visible_clip != NULLREGION && hidden == RGB(255, 255, 255) && first == wanted && resized == wanted;
    std::printf("HIDDEN_DC clip=%d visible_clip=%d copied=%d hidden=%06lx drawn=%06lx resized=%06lx %s\n",
                hidden_clip, visible_clip, copied, static_cast<unsigned long>(hidden),
                static_cast<unsigned long>(first), static_cast<unsigned long>(resized), ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
