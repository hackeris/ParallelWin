// Validate the upstream sample through its window, independently of D3D12
// staging buffers. The sample presents 512 frames and exits on its own.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cwchar>

namespace {
struct Window {
    DWORD pid;
    HWND hwnd = nullptr;
};

BOOL CALLBACK find_window(HWND hwnd, LPARAM param) {
    auto& window = *reinterpret_cast<Window*>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    RECT rect{};
    if (pid != window.pid || !IsWindowVisible(hwnd) || !GetClientRect(hwnd, &rect) ||
        rect.right < 320 || rect.bottom < 180) return TRUE;
    window.hwnd = hwnd;
    return FALSE;
}

struct Point {
    int u, v, r, g, b;
};

#if defined(TEST_TEXTURE)
constexpr wchar_t program[] = L"amd-texture.exe";
constexpr bool moving = true;
// Stable areas in the upstream JPEG after the sRGB read/write round trip.
// Allow for JPEG decoder and subpixel interpolation differences.
constexpr Point points[] = {{24, 34, 53, 53, 61}, {65, 31, 110, 1, 2},
                            {52, 30, 200, 150, 139}, {40, 65, 0, 0, 0},
                            {51, 51, 212, 156, 145}};
constexpr int tolerance = 17;
#else
#if defined(TEST_ANIMATED)
constexpr wchar_t program[] = L"amd-animated.exe";
constexpr bool moving = true;
#elif defined(TEST_QUAD)
constexpr wchar_t program[] = L"amd-quad.exe";
constexpr bool moving = false;
#else
#error Select an AMD sample
#endif
// The pixel shader writes linear (u,v,0,1) into an sRGB view.
constexpr Point points[] = {{25, 25, 137, 137, 0}, {75, 25, 225, 137, 0},
                            {25, 75, 137, 225, 0}, {75, 75, 225, 225, 0},
                            {50, 50, 188, 188, 0}};
constexpr int tolerance = 5;
#endif

bool matches(COLORREF c, int r, int g, int b, int limit) {
    return c != CLR_INVALID && std::abs(GetRValue(c) - r) <= limit &&
           std::abs(GetGValue(c) - g) <= limit && std::abs(GetBValue(c) - b) <= limit;
}

int inspect(HWND hwnd, bool log) {
    RECT bounds{};
    if (!GetClientRect(hwnd, &bounds) || !bounds.right || !bounds.bottom) return 0;
    HDC dc = GetDC(hwnd);
    if (!dc) return 0;
    int w = bounds.right, h = bounds.bottom;
    int left = 0;
    bool ok = true;
    if (moving) {
        // The dark clear is linear 0.042, encoded as 58 by the RTV. Find
        // the scaled quad's edge to check the same points as it moves.
        int end = w / 2;
        while (left < end) {
            int x = (left + end) / 2;
            if (matches(GetPixel(dc, x, h / 2), 58, 58, 58, 2))
                left = x + 1;
            else
                end = x;
        }
        ok = matches(GetPixel(dc, 0, 0), 58, 58, 58, 2);
    }
    const int width = w - 2 * left;
    const int top = (left * h + w / 2) / w;
    const int height = h - 2 * top;
    // Skip the almost-collapsed part of the animation.
    if (width < w * 2 / 5 || !ok) {
        ReleaseDC(hwnd, dc);
        return 0;
    }
    for (const auto& p : points) {
        const int x = left + width * p.u / 100, y = top + height * p.v / 100;
        const COLORREF c = GetPixel(dc, x, y);
        if (log) std::printf("pixel (%d,%d) rgb=%d,%d,%d\n", x, y, GetRValue(c), GetGValue(c), GetBValue(c));
        ok &= matches(c, p.r, p.g, p.b, tolerance);
    }
    ReleaseDC(hwnd, dc);
    return ok ? width : 0;
}
} // namespace

int main() {
    SetProcessDPIAware();
    wchar_t path[MAX_PATH];
    const auto n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return 2;
    auto* leaf = std::wcsrchr(path, L'\\');
    if (!leaf || leaf - path + 1 + sizeof(program) / sizeof(wchar_t) > MAX_PATH) return 2;
    std::wcscpy(leaf + 1, program);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(path, nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
        std::printf("CreateProcess failed with %lu\n", GetLastError());
        return 2;
    }
    CloseHandle(process.hThread);
    Window sample{process.dwProcessId};
    const auto start = GetTickCount64();
    int min_width = 0, max_width = 0;
    unsigned count = 0;
    while (GetTickCount64() - start < 90000 && WaitForSingleObject(process.hProcess, 24) == WAIT_TIMEOUT) {
        if (!sample.hwnd) EnumWindows(find_window, reinterpret_cast<LPARAM>(&sample));
        if (!sample.hwnd) continue;
        const int width = inspect(sample.hwnd, false);
        if (!width) continue;
        if (!count) inspect(sample.hwnd, true);
        if (!count || width < min_width) min_width = width;
        if (width > max_width) max_width = width;
        ++count;
    }
    DWORD status = STILL_ACTIVE;
    const bool exited = GetExitCodeProcess(process.hProcess, &status) && status == 0;
    CloseHandle(process.hProcess);
    const bool ok = exited && count >= 6 && (!moving || max_width - min_width >= max_width / 6);
    std::printf("%ls matches=%u width=%d..%d exit=%08lx elapsed_ms=%llu\n",
                program, count, min_width, max_width, status, GetTickCount64() - start);
    std::puts(ok ? "D3D12_AMD_OK" : "D3D12_AMD_FAIL");
    return ok ? 0 : 1;
}
