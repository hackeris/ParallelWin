// Verify the original Microsoft sample before and after both allocation
// mode switches. The texture generator is deterministic in each mode.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
    RECT r{};
    if (pid != sample.pid || !IsWindowVisible(hwnd) || !GetClientRect(hwnd, &r) ||
        r.right < 640 || r.bottom < 360) return TRUE;
    sample.hwnd = hwnd;
    return FALSE;
}

// Optional preflight from the same EXE folder. Do not add a search path
// or alter the sample's imports. A system fallback must not pass this run.
bool local_module(const wchar_t* folder, const wchar_t* name, const char* entry) {
    HMODULE lib = LoadLibraryW(name);
    if (!lib) return false;
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(lib, path, MAX_PATH);
    const auto length = std::wcslen(folder);
    bool match = n && n < MAX_PATH && !_wcsnicmp(path, folder, length) &&
                 !_wcsicmp(path + length, name) && GetProcAddress(lib, entry);
    FreeLibrary(lib);
    return match;
}

// Positions in the sample's 1280x720 viewport. Each quad spans 96 pixels
// and texture V increases upwards. The checker centers are 12 pixels apart.
unsigned mismatches(HWND hwnd) {
    RECT r{};
    HDC dc = GetDC(hwnd);
    if (!dc) return 309;
    if (!GetClientRect(hwnd, &r) || !r.right || !r.bottom) {
        ReleaseDC(hwnd, dc);
        return 309;
    }
    unsigned errors = 0;
    std::srand(100);
    for (unsigned row = 0; row < 7; ++row) {
        for (unsigned col = 0; col < 11; ++col) {
            const int red = std::rand() & 255;
            const int green = std::rand() & 255;
            const int blue = std::rand() & 255;
            for (unsigned point = 0; point < 4; ++point) {
                const int x = int((64.0 + col * 105.6 + 30 + (point % 2) * 12) * r.right / 1280);
                const int y = int((-4.8 + row * 105.6 + 30 + (point / 2) * 12) * r.bottom / 720);
                const COLORREF expected = point == 0 || point == 3 ? RGB(red, green, blue) : RGB(0, 0, 0);
                const COLORREF actual = GetPixel(dc, x, y);
                if (actual == CLR_INVALID || std::abs(GetRValue(expected) - GetRValue(actual)) > 2 ||
                    std::abs(GetGValue(expected) - GetGValue(actual)) > 2 ||
                    std::abs(GetBValue(expected) - GetBValue(actual)) > 2) ++errors;
            }
        }
    }
    ReleaseDC(hwnd, dc);
    return errors;
}
void key(HWND hwnd, WPARAM code, bool down) {
    PostMessageW(hwnd, down ? WM_KEYDOWN : WM_KEYUP, code, down ? 1 : 0xc0000001);
}
} // namespace

int main(int argc, char** argv) {
    constexpr wchar_t program[] = L"D3D12SmallResources.exe";
    SetProcessDPIAware();
    wchar_t path[MAX_PATH];
    const auto n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return 2;
    auto* leaf = std::wcsrchr(path, L'\\');
    if (!leaf || leaf - path + 1 + sizeof(program) / sizeof(wchar_t) > MAX_PATH) return 2;
    leaf[1] = 0;
    if (argc > 1 && !std::strcmp(argv[1], "--require-local")) {
        bool app = local_module(path, L"d3d12.dll", "ParallelWinD3D12ObjectV1");
        bool dxgi = local_module(path, L"dxgi.dll", "ParallelWinDXGIAdapterV1");
        std::printf("local d3d12=%d dxgi=%d\n", app, dxgi);
        if (!app || !dxgi) return 2;
    }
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
    unsigned phase = 0, errors = 309;
    ULONGLONG since = 0;
    while (GetTickCount64() - start < 60000 && WaitForSingleObject(process.hProcess, 40) == WAIT_TIMEOUT) {
        if (!sample.hwnd) EnumWindows(find_window, reinterpret_cast<LPARAM>(&sample));
        if (!sample.hwnd) continue;
        wchar_t title[256]{};
        GetWindowTextW(sample.hwnd, title, 256);
        const bool placed = phase != 1;
        if (!std::wcsstr(title, placed ? L"[ResourceType: Placed]" : L"[ResourceType: Committed]")) continue;
        if (!since) since = GetTickCount64();
        // The title is set just before Present. Let the new swap-chain
        // image arrive before testing the checkerboards.
        if (GetTickCount64() - since < 200) continue;
        errors = mismatches(sample.hwnd);
        if (errors) continue;
        std::printf("small phase=%u mode=%s boards=77 pixels=308 errors=0\n", phase,
                    placed ? "placed" : "committed");
        if (++phase == 3) break;
        since = 0;
        key(sample.hwnd, VK_SPACE, true);
        key(sample.hwnd, VK_SPACE, false);
    }
    if (sample.hwnd && IsWindow(sample.hwnd)) PostMessageW(sample.hwnd, WM_CLOSE, 0, 0);
    DWORD status = STILL_ACTIVE;
    bool exited = WaitForSingleObject(process.hProcess, 10000) == WAIT_OBJECT_0 &&
                  GetExitCodeProcess(process.hProcess, &status) && !status;
    CloseHandle(process.hProcess);
    std::printf("small phases=%u/3 errors=%u exit=%08lx elapsed_ms=%llu\n",
                phase, errors, status, (unsigned long long)(GetTickCount64() - start));
    bool pass = phase == 3 && exited;
    std::puts(pass ? "D3D12_SMALL_OK" : "D3D12_SMALL_FAILED");
    return pass ? 0 : 1;
}
