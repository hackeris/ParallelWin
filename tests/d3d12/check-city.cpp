// Inspect the rendered city through the sample window, including camera
// rotation and reset. Each executable has its own expected materials.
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
    auto& sample = *reinterpret_cast<Window*>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    RECT rect{};
    if (pid != sample.pid || !IsWindowVisible(hwnd) || !GetClientRect(hwnd, &rect) ||
        rect.right < 640 || rect.bottom < 360) return TRUE;
    sample.hwnd = hwnd;
    return FALSE;
}
struct Point {
    int x, y, r, g, b;
};
// Flat regions on the 1280x720 BC1 textured city. The center of the
// screen and the top edge are background even when all draws succeed.
#ifdef DYNAMIC_MATERIALS
constexpr wchar_t program[] = L"D3D12DynamicIndexing.exe";
// Near red buildings through distant purples exercise different SRV
// indices. Uniform output from t0 alone cannot satisfy these samples.
constexpr Point buildings[] = {{466, 396, 149, 49, 129}, {754, 405, 81, 51, 160},
                               {832, 417, 45, 89, 145}, {361, 422, 49, 151, 144},
                               {503, 440, 49, 151, 67}, {853, 451, 61, 154, 53},
                               {494, 483, 133, 171, 59}, {261, 487, 183, 170, 63},
                               {718, 569, 184, 90, 63}, {347, 617, 162, 67, 57}};
#else
constexpr wchar_t program[] = L"D3D12Bundles.exe";
constexpr Point buildings[] = {{469, 450, 38, 154, 40}, {557, 462, 244, 244, 255},
                               {707, 462, 61, 244, 64}, {415, 503, 61, 243, 64},
                               {925, 483, 61, 244, 64}, {233, 572, 240, 240, 255},
                               {853, 568, 176, 175, 184}, {979, 542, 160, 160, 168},
                               {483, 637, 59, 235, 62}, {783, 639, 234, 232, 247}};
#endif
bool matches(COLORREF c, int r, int g, int b, int limit) {
    return c != CLR_INVALID && std::abs(GetRValue(c) - r) <= limit &&
           std::abs(GetGValue(c) - g) <= limit && std::abs(GetBValue(c) - b) <= limit;
}
struct Result {
    int matched = 0, drawn = 0;
    bool sky = false;
};
Result inspect(HWND hwnd, bool log) {
    RECT rect{};
    if (!GetClientRect(hwnd, &rect) || !rect.right || !rect.bottom) return {};
    HDC dc = GetDC(hwnd);
    if (!dc) return {};
    Result result{};
    result.sky = matches(GetPixel(dc, rect.right / 2, rect.bottom / 5), 0, 51, 102, 3);
    for (const auto& p : buildings) {
        int x = (p.x * rect.right + 640) / 1280, y = (p.y * rect.bottom + 360) / 720;
        COLORREF c = GetPixel(dc, x, y);
        if (log) std::printf("pixel (%d,%d) rgb=%d,%d,%d\n", x, y, GetRValue(c), GetGValue(c), GetBValue(c));
        if (matches(c, p.r, p.g, p.b, 15)) ++result.matched;
        if (c != CLR_INVALID && !matches(c, 0, 51, 102, 3)) ++result.drawn;
    }
    ReleaseDC(hwnd, dc);
    return result;
}
bool key(HWND hwnd, UINT code, bool down) {
    return PostMessageW(hwnd, down ? WM_KEYDOWN : WM_KEYUP, code, down ? 1 : 0xc0000001) != 0;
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
    unsigned phase = 0, stable = 0;
    int best = 0, moved = 10, restored = 0;
    while (GetTickCount64() - start < 30000 && WaitForSingleObject(process.hProcess, 32) == WAIT_TIMEOUT) {
        if (!sample.hwnd) EnumWindows(find_window, reinterpret_cast<LPARAM>(&sample));
        if (!sample.hwnd) continue;
        const auto result = inspect(sample.hwnd, false);
        if (phase == 0 && result.matched > best) best = result.matched;
        if (phase == 1 && result.drawn >= 2 && result.matched < moved) moved = result.matched;
        if (phase == 2 && result.matched > restored) restored = result.matched;
        bool valid = result.sky && (phase == 1 ? result.drawn >= 2 && result.matched <= 4
                                              : result.matched >= 9);
        stable = valid ? stable + 1 : 0;
        if (stable < 2) continue;
        if (phase == 0) {
            inspect(sample.hwnd, true);
            if (!key(sample.hwnd, VK_RIGHT, true)) break;
        } else if (phase == 1) {
            if (!key(sample.hwnd, VK_RIGHT, false) || !key(sample.hwnd, VK_ESCAPE, true) ||
                !key(sample.hwnd, VK_ESCAPE, false)) break;
        }
        stable = 0;
        if (++phase == 3) break;
    }
    if (sample.hwnd && IsWindow(sample.hwnd)) {
        if (phase < 3) inspect(sample.hwnd, true);
        PostMessageW(sample.hwnd, WM_CLOSE, 0, 0);
    }
    DWORD status = STILL_ACTIVE;
    bool exited = WaitForSingleObject(process.hProcess, 10000) == WAIT_OBJECT_0 &&
                  GetExitCodeProcess(process.hProcess, &status) && !status;
    CloseHandle(process.hProcess);
    bool ok = phase == 3 && exited;
    std::printf("city initial=%d/10 rotated=%d/10 restored=%d/10 phase=%u exit=%08lx elapsed_ms=%llu\n",
                best, moved, restored, phase, status, GetTickCount64() - start);
#ifdef DYNAMIC_MATERIALS
    std::puts(ok ? "D3D12_DYNAMIC_CITY_OK" : "D3D12_DYNAMIC_CITY_FAIL");
#else
    std::puts(ok ? "D3D12_CITY_OK" : "D3D12_CITY_FAIL");
#endif
    return ok ? 0 : 1;
}
