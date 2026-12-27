// Measure when Explorer's two drive capacity bars appear in the composed Windows desktop.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cwchar>

namespace {
bool capacity_blue(uint32_t pixel)
{
    const int red = (pixel >> 16) & 255, green = (pixel >> 8) & 255, blue = pixel & 255;
    return green - red >= 30 && blue - red >= 50 && blue - green >= 20;
}

struct ScreenRow {
    HDC screen = GetDC(nullptr);
    HDC copy = screen ? CreateCompatibleDC(screen) : nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ old = nullptr;
    void* pixels = nullptr;
    int width, x, y;

    ScreenRow(int left, int right, int row) : width(right - left + 1), x(left), y(row)
    {
        if (!copy) return;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -1;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        bitmap = CreateDIBSection(copy, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (bitmap) old = SelectObject(copy, bitmap);
    }

    ~ScreenRow()
    {
        if (old) SelectObject(copy, old);
        if (bitmap) DeleteObject(bitmap);
        if (copy) DeleteDC(copy);
        if (screen) ReleaseDC(nullptr, screen);
    }

    int blue_points() const
    {
        if (!old || !pixels || !BitBlt(copy, 0, 0, width, 1, screen, x, y, SRCCOPY) || !GdiFlush()) return -1;
        const auto* row = static_cast<const uint32_t*>(pixels);
        return capacity_blue(row[0]) + capacity_blue(row[width - 1]);
    }
};

LONGLONG counter()
{
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}

bool click(POINT point)
{
    if (!SetCursorPos(point.x, point.y)) return false;
    INPUT input[2]{};
    input[0].type = input[1].type = INPUT_MOUSE;
    input[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    input[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    return SendInput(2, input, sizeof(INPUT)) == 2;
}

bool wait_for(const ScreenRow& row, int points, LONGLONG start, LONGLONG frequency,
              double& earliest_ms, double& latest_ms)
{
    LONGLONG previous = start;
    while (true) {
        const auto before = counter();
        if (before - start >= frequency * 8) return false;
        const int blue = row.blue_points();
        if (blue < 0) return false;
        if (blue == points) {
            earliest_ms = 1000.0 * (previous - start) / frequency;
            latest_ms = 1000.0 * (counter() - start) / frequency;
            return true;
        }
        previous = before;
        Sleep(8);
    }
}
}

int main(int argc, char* argv[])
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    int nav_x, nav_y, back_x, back_y, left, right, row, samples;
    char trailing;
    if (argc != 2 || std::sscanf(argv[1], "%d,%d,%d,%d,%d,%d,%d,%d%c",
        &nav_x, &nav_y, &back_x, &back_y, &left, &right, &row, &samples, &trailing) != 8) {
        std::puts("EXPLORER_NAV usage: nav_x,nav_y,back_x,back_y,bar1_x,bar2_x,bar_y,samples");
        return 2;
    }

    const int width = GetSystemMetrics(SM_CXSCREEN), height = GetSystemMetrics(SM_CYSCREEN);
    const auto on_screen = [width, height](int x, int y) {
        return x >= 0 && x < width && y >= 0 && y < height;
    };
    if (!on_screen(nav_x, nav_y) || !on_screen(back_x, back_y) || !on_screen(left, row) ||
        !on_screen(right, row) || left >= right || samples < 1 || samples > 20) return 2;

    const HWND explorer = GetForegroundWindow();
    wchar_t class_name[32]{};
    if (!GetClassNameW(explorer, class_name, 32) || std::wcscmp(class_name, L"CabinetWClass") != 0) {
        std::puts("EXPLORER_NAV FAIL put the Explorer window in the foreground");
        return 1;
    }
    if (!IsZoomed(explorer)) {
        std::puts("EXPLORER_NAV FAIL maximize the Explorer window");
        return 1;
    }
    const ScreenRow screen(left, right, row);
    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0 || screen.blue_points() != 0) {
        std::puts("EXPLORER_NAV FAIL start on the page without the drive bars");
        return 1;
    }

    for (int sample = 1; sample <= samples; ++sample) {
        double earliest = 0, latest = 0;
        const auto start = counter();
        if (GetForegroundWindow() != explorer || !click({nav_x, nav_y}) ||
            !wait_for(screen, 2, start, frequency.QuadPart, earliest, latest)) {
            std::printf("EXPLORER_NAV FAIL sample=%d drive bars did not appear\n", sample);
            return 1;
        }
        std::printf("EXPLORER_NAV sample=%d earliest_ms=%.1f latest_ms=%.1f\n", sample, earliest, latest);
        Sleep(750);
        if (!click({back_x, back_y}) || !wait_for(screen, 0, counter(), frequency.QuadPart, earliest, latest)) {
            std::printf("EXPLORER_NAV FAIL sample=%d could not return to the initial page\n", sample);
            return 1;
        }
        Sleep(1200);
    }
    std::puts("EXPLORER_NAV PASS");
}
