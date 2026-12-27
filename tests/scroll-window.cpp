// Checks overlapping window scroll copies in both axes and times a large scroll.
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
    DestroyWindow(window);
    std::puts("SCROLL_WINDOW_OK");
}
