// Exercise the original Win32 input loop, then sample the rendered window.
// A clear color or a solid panel cannot satisfy the triangle and glyph checks.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cwchar>

namespace {
struct Demo {
    DWORD pid;
    HWND hwnd = nullptr;
};
BOOL CALLBACK find_demo(HWND hwnd, LPARAM param) {
    auto& demo = *reinterpret_cast<Demo*>(param);
    DWORD pid = 0;
    wchar_t name[64]{};
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != demo.pid || !IsWindowVisible(hwnd) || !GetClassNameW(hwnd, name, 64) ||
        std::wcscmp(name, L"NuklearWindowClass"))
        return TRUE;
    demo.hwnd = hwnd;
    return FALSE;
}
bool matches(COLORREF color, int r, int g, int b) {
    return color != CLR_INVALID && std::abs(GetRValue(color) - r) <= 4 &&
           std::abs(GetGValue(color) - g) <= 4 && std::abs(GetBValue(color) - b) <= 4;
}
unsigned inspect(HWND window, bool expanded, bool log) {
    RECT rect{};
    if (!GetClientRect(window, &rect) || rect.right <= 500 || rect.bottom <= 359)
        return 0;
    HDC dc = GetDC(window);
    if (!dc) return 0;
    unsigned hits = matches(GetPixel(dc, 500, 24), 26, 46, 61);
    // The Overview title, slider, triangle and Widgets label are stable.
    // Expanding Widgets inserts rows at x=34 and moves Chart down 225 pixels.
    struct Point { int x, y, gray; };
    const Point samples[] = {{21, 20, 175}, {165, 56, 100}, {25, 83, 175}, {56, 107, 175},
                             {24, 134, expanded ? 45 : 175}, {34, 134, expanded ? 175 : 40},
                             {34, 159, expanded ? 175 : 40}, {34, 309, expanded ? 175 : 45},
                             {25, 359, expanded ? 175 : 45}};
    for (auto p : samples) {
        COLORREF rgb = GetPixel(dc, p.x, p.y);
        if (log)
            std::printf("pixel (%d,%d) rgb=%d,%d,%d\n", p.x, p.y,
                        GetRValue(rgb), GetGValue(rgb), GetBValue(rgb));
        hits += matches(rgb, p.gray, p.gray, p.gray);
    }
    ReleaseDC(window, dc);
    return hits;
}
bool wait_for(HANDLE process, Demo& demo, bool expanded) {
    const ULONGLONG begin = GetTickCount64();
    unsigned best = 0, stable = 0;
    while (GetTickCount64() - begin < 20000 && WaitForSingleObject(process, 60) == WAIT_TIMEOUT) {
        if (!demo.hwnd)
            EnumWindows(find_demo, reinterpret_cast<LPARAM>(&demo));
        if (!demo.hwnd) continue;
        unsigned hits = inspect(demo.hwnd, expanded, false);
        if (hits > best) best = hits;
        stable = hits == 10 ? stable + 1 : 0;
        if (stable == 3) break;
    }
    std::printf("expanded=%d hits=%u/10 stable=%u elapsed_ms=%llu\n",
                expanded, best, stable, GetTickCount64() - begin);
    if (stable != 3 && demo.hwnd) inspect(demo.hwnd, expanded, true);
    return stable == 3;
}
bool click(HWND hwnd) {
    const LPARAM pos = MAKELPARAM(42, 108);
    if (!PostMessageW(hwnd, WM_MOUSEMOVE, 0, pos) || !PostMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, pos))
        return false;
    Sleep(120);
    return PostMessageW(hwnd, WM_LBUTTONUP, 0, pos) && PostMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(500, 240));
}
} // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    SetProcessDPIAware();
    constexpr wchar_t program[] = L"Nuklear.exe";
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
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
    Demo demo{process.dwProcessId};
    bool ok = wait_for(process.hProcess, demo, false) && click(demo.hwnd) &&
              wait_for(process.hProcess, demo, true) && click(demo.hwnd) && wait_for(process.hProcess, demo, false);
    if (WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT)
        PostThreadMessageW(process.dwThreadId, WM_QUIT, 0, 0);
    DWORD status = STILL_ACTIVE;
    bool exited = WaitForSingleObject(process.hProcess, 10000) == WAIT_OBJECT_0 &&
                  GetExitCodeProcess(process.hProcess, &status) && status == 0;
    CloseHandle(process.hProcess);
    std::printf("exit=%08lx\n", status);
    std::puts(ok && exited ? "D3D12_NUKLEAR_OK" : "D3D12_NUKLEAR_FAIL");
    return ok && exited ? 0 : 1;
}
