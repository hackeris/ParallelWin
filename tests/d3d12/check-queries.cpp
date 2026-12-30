// Observe the real PredicationQueries window. When the foreground quad
// covers the white quad, the previous query skips the white draw. The
// foreground then blends against blue instead of white. A test checking
// position alone would also pass if the driver ignored the predicate.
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

bool matches(COLORREF c, int r, int b) {
    return c != CLR_INVALID && std::abs(GetRValue(c) - r) <= 4 && std::abs(GetBValue(c) - b) <= 4;
}
bool white(COLORREF c) {
    return matches(c, 255, 255) && GetGValue(c) >= 251;
}
bool inspect(HWND hwnd, unsigned phase) {
    RECT rect{};
    if (!GetClientRect(hwnd, &rect) || !rect.right || !rect.bottom) return false;
    HDC dc = GetDC(hwnd);
    if (!dc) return false;
    auto pixel = [dc, rect](int x, int y) {
        return GetPixel(dc, x * rect.right / 100, y * rect.bottom / 100);
    };
    COLORREF sky = pixel(10, 10);
    COLORREF left = pixel(40, 50), center = pixel(50, 50), right = pixel(60, 50), edge = pixel(87, 50);
    ReleaseDC(hwnd, dc);
    if (!matches(sky, 0, 102) || std::abs(GetGValue(sky)-51) > 4) return false;
    bool good;
    if (phase == 0) {
        // All three pixels show the foreground over the blue background.
        good = matches(left,166,36) && matches(center,166,36) && matches(right,166,36) &&
               GetGValue(right) > GetGValue(left) + 45;
    } else if (phase == 1) {
        // The white quad is partially visible behind the moving foreground.
        good = white(left) && matches(center,255,89) && matches(right,255,89) &&
               GetGValue(right) > GetGValue(center) + 20;
    } else {
        good = white(left) && white(center) && white(right) && matches(edge,166,36);
    }
    if (good)
        std::printf("phase=%u center=%u,%u,%u left=%06lx right=%06lx edge=%06lx\n", phase,
                    GetRValue(center), GetGValue(center), GetBValue(center), left, right, edge);
    return good;
}
} // namespace

int main() {
    constexpr wchar_t program[] = L"D3D12PredicationQueries.exe";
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
    while (GetTickCount64() - start < 45000 && WaitForSingleObject(process.hProcess, 16) == WAIT_TIMEOUT) {
        if (!sample.hwnd) EnumWindows(find_window, reinterpret_cast<LPARAM>(&sample));
        if (!sample.hwnd) continue;
        stable = inspect(sample.hwnd, phase) ? stable + 1 : 0;
        if (stable < 2) continue;
        stable = 0;
        if (++phase == 3) break;
    }
    if (sample.hwnd && IsWindow(sample.hwnd)) PostMessageW(sample.hwnd, WM_CLOSE, 0, 0);
    DWORD status = STILL_ACTIVE;
    bool exited = WaitForSingleObject(process.hProcess, 10000) == WAIT_OBJECT_0 &&
                  GetExitCodeProcess(process.hProcess, &status) && !status;
    CloseHandle(process.hProcess);
    bool ok = phase == 3 && exited;
    std::printf("predication phases=%u/3 exit=%08lx elapsed_ms=%llu\n", phase, status, GetTickCount64()-start);
    std::puts(ok ? "D3D12_QUERIES_OK" : "D3D12_QUERIES_FAIL");
    return ok ? 0 : 1;
}
