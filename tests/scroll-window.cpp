// Checks clipped scroll copies, standard scroll bars and the legacy Edit wheel.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>

namespace {
constexpr COLORREF colors[] = {RGB(19, 72, 150), RGB(212, 76, 56),
                               RGB(77, 147, 98), RGB(210, 174, 63)};
constexpr RECT clip{23, 29, 970, 594};
constexpr int split_x = 620, split_y = 350;

COLORREF color_at(int x, int y)
{
    return colors[(x >= split_x) + 2 * (y >= split_y)];
}

bool draw_pattern(HDC dc, const RECT& client)
{
    const RECT parts[] = {{0, 0, split_x, split_y}, {split_x, 0, client.right, split_y},
                          {0, split_y, split_x, client.bottom}, {split_x, split_y, client.right, client.bottom}};
    for (int i = 0; i < 4; ++i) {
        HBRUSH brush = CreateSolidBrush(colors[i]);
        if (!brush) return false;
        const bool filled = FillRect(dc, &parts[i], brush) != 0;
        DeleteObject(brush);
        if (!filled) return false;
    }
    return true;
}

bool check_scroll(HWND window, HDC dc, const RECT& client, int dx, int dy)
{
    if (!draw_pattern(dc, client) || !GdiFlush()) return false;
    if (ScrollWindowEx(window, dx, dy, nullptr, &clip, nullptr, nullptr, 0) == ERROR) return false;
    const int xs[] = {10, 23, 47, 601, 618, 620, 631, 642, 969, 970, 1090};
    const int ys[] = {10, 29, 44, 337, 348, 350, 357, 366, 593, 594, 650};
    for (int y : ys) {
        for (int x : xs) {
            const int sx = x - dx, sy = y - dy;
            const bool source_in_client = sx >= 0 && sy >= 0 && sx < client.right && sy < client.bottom;
            const bool inside_clip = PtInRect(&clip, POINT{x, y}) != 0;
            if (inside_clip && !source_in_client) continue;
            const auto expected = inside_clip ? color_at(sx, sy) : color_at(x, y);
            const auto actual = GetPixel(dc, x, y);
            if (actual != expected) {
                std::printf("SCROLL_WINDOW dx=%d dy=%d at %d,%d actual=%lx expected=%lx\n",
                            dx, dy, x, y, actual, expected);
                return false;
            }
        }
    }
    return true;
}

bool check_scroll_bars(HWND window)
{
    SCROLLINFO horizontal{sizeof(horizontal), SIF_RANGE | SIF_PAGE | SIF_POS, 2, 110, 15, 9};
    SCROLLINFO vertical{sizeof(vertical), SIF_RANGE | SIF_PAGE | SIF_POS, 0, 250, 20, 32};
    SetScrollInfo(window, SB_HORZ, &horizontal, FALSE);
    SetScrollInfo(window, SB_VERT, &vertical, FALSE);

    SCROLLINFO result{sizeof(result), SIF_ALL};
    if (!GetScrollInfo(window, SB_HORZ, &result) || result.nMin != horizontal.nMin ||
        result.nMax != horizontal.nMax || result.nPage != horizontal.nPage || result.nPos != horizontal.nPos)
        return false;

    vertical.fMask = SIF_POS;
    vertical.nPos = 999;
    SetScrollInfo(window, SB_VERT, &vertical, FALSE);
    return GetScrollInfo(window, SB_VERT, &result) && result.nMin == vertical.nMin &&
           result.nMax == vertical.nMax && result.nPage == vertical.nPage && result.nPos == 231;
}

bool check_edit_wheel(HWND parent)
{
    HWND edit = CreateWindowExW(0, L"EDIT", nullptr,
                                WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL |
                                    ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL,
                                0, 0, 320, 200, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!edit) return false;
    wchar_t document[685]{};
    for (int offset = 0; offset < 384; ++offset) document[offset] = L'x';
    for (int offset = 384; offset < 684; offset += 3) {
        document[offset] = L'\r';
        document[offset + 1] = L'\n';
        document[offset + 2] = L'x';
    }
    SetWindowTextW(edit, document);
    SetFocus(edit);
    RECT rect{};
    GetWindowRect(edit, &rect);
    const LPARAM point = MAKELPARAM(rect.left + 8, rect.top + 8);
    const auto first = SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
    SendMessageW(edit, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), point);
    const auto down = SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
    SendMessageW(edit, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), point);
    const auto back = SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
    std::printf("SCROLL_WINDOW Edit first visible line %lld -> %lld -> %lld\n",
                static_cast<long long>(first), static_cast<long long>(down), static_cast<long long>(back));
    SCROLLINFO horizontal{sizeof(horizontal), SIF_POS};
    const BOOL initial_ok = GetScrollInfo(edit, SB_HORZ, &horizontal);
    const int left = horizontal.nPos;
    SendMessageW(edit, WM_MOUSEHWHEEL, MAKEWPARAM(0, WHEEL_DELTA), point);
    const BOOL right_ok = GetScrollInfo(edit, SB_HORZ, &horizontal);
    const int right = horizontal.nPos;
    SendMessageW(edit, WM_MOUSEHWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), point);
    const BOOL back_ok = GetScrollInfo(edit, SB_HORZ, &horizontal);
    std::printf("SCROLL_WINDOW Edit horizontal position %d -> %d -> %d\n", left, right, horizontal.nPos);
    DestroyWindow(edit);
    return down > first && back < down && initial_ok && right_ok && back_ok &&
           right > left && horizontal.nPos == left;
}
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SetProcessDPIAware();
    HWND window = CreateWindowExW(0, L"STATIC", L"ParallelWin window scroll", WS_POPUP | WS_VISIBLE,
                                  310, 310, 1280, 720, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) return 1;
    UpdateWindow(window);
    RECT client{};
    HDC dc = GetDC(window);
    if (!dc || !GetClientRect(window, &client)) return 2;
    if (!check_scroll(window, dc, client, 13, 0) || !check_scroll(window, dc, client, -13, 0) ||
        !check_scroll(window, dc, client, 0, 11) || !check_scroll(window, dc, client, 0, -11) ||
        !check_scroll(window, dc, client, 13, -11) || !check_scroll(window, dc, client, -13, 11)) return 3;
    ReleaseDC(window, dc);
    std::puts("SCROLL_WINDOW clipped pixels passed");

    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency)) return 4;
    constexpr int iterations = 96;
    for (int pass = 0; pass < 7; ++pass) {
        LARGE_INTEGER start{}, finish{};
        QueryPerformanceCounter(&start);
        for (int i = 0; i < iterations; ++i) {
            const int dx = i % 2 ? -9 : 9;
            if (ScrollWindowEx(window, dx, -dx, nullptr, nullptr, nullptr, nullptr, 0) == ERROR) return 5;
        }
        QueryPerformanceCounter(&finish);
        std::printf("SCROLL_WINDOW %d scrolls in %.3f ms\n", iterations,
                    1000.0 * (finish.QuadPart - start.QuadPart) / frequency.QuadPart);
    }
    if (!check_scroll_bars(window)) {
        std::puts("SCROLL_WINDOW standard scroll bar round trip failed");
        return 6;
    }
    if (!check_edit_wheel(window)) return 7;
    DestroyWindow(window);
    std::puts("SCROLL_WINDOW_OK");
}
