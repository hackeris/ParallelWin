// Inspect the Microsoft sample from a separate process. Pause the lights
// and rotate the scene to distinguish fresh geometry from a stale present.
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

struct Picture {
    COLORREF pixels[81]{};
    int dark = 0, lit = 0, varied = 0;
};
bool capture(HWND hwnd, Picture& result) {
    RECT r{};
    if (!GetClientRect(hwnd, &r) || !r.right || !r.bottom) return false;
    HDC dc = GetDC(hwnd);
    if (!dc) return false;
    result = {};
    int i = 0;
    for (int y = 1; y <= 9; ++y) {
        for (int x = 1; x <= 9; ++x) {
            COLORREF value = GetPixel(dc, x * r.right / 10, y * r.bottom / 10);
            if (value == CLR_INVALID) {
                ReleaseDC(hwnd, dc);
                return false;
            }
            result.pixels[i] = value;
            int luma = GetRValue(value) + GetGValue(value) + GetBValue(value);
            result.dark += luma < 150;
            result.lit += luma >= 200 && luma <= 700;
            bool distinct = true;
            for (int j = 0; j < i; ++j)
                if (result.pixels[j] == value) distinct = false;
            result.varied += distinct;
            ++i;
        }
    }
    ReleaseDC(hwnd, dc);
    return result.varied >= 32 && result.dark >= 3 && result.lit >= 18;
}
int changed(const Picture& left, const Picture& right, int threshold) {
    int count = 0;
    for (int i = 0; i < 81; ++i) {
        COLORREF a = left.pixels[i], b = right.pixels[i];
        int delta = std::abs(GetRValue(a) - GetRValue(b)) + std::abs(GetGValue(a) - GetGValue(b)) +
                    std::abs(GetBValue(a) - GetBValue(b));
        count += delta > threshold;
    }
    return count;
}
void key(HWND hwnd, WPARAM code, bool down) {
    PostMessageW(hwnd, down ? WM_KEYDOWN : WM_KEYUP, code, down ? 1 : 0xc0000001);
}
} // namespace

int main(int argc, char** argv) {
    constexpr wchar_t program[] = L"D3D12Multithreading.exe";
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
    ULONGLONG since = start;
    unsigned phase = 0;
    Picture baseline, last, frame;
    int moved = 0;
    while (GetTickCount64() - start < 60000 && WaitForSingleObject(process.hProcess, 40) == WAIT_TIMEOUT) {
        if (!sample.hwnd) EnumWindows(find_window, reinterpret_cast<LPARAM>(&sample));
        if (!sample.hwnd || !capture(sample.hwnd, frame)) continue;
        auto now = GetTickCount64();
        if (phase == 0) {
            key(sample.hwnd, VK_SPACE, true);
            key(sample.hwnd, VK_SPACE, false);
            since = now;
            phase = 1;
        } else if (phase == 1 && now - since >= 450) {
            COLORREF statue = frame.pixels[40];
            if (GetRValue(statue) < GetBValue(statue) + 12 || GetRValue(statue) < GetGValue(statue) + 8)
                continue;
            baseline = frame;
            std::printf("threads initial varied=%d lit=%d dark=%d center=%u,%u,%u\n", frame.varied,
                        frame.lit, frame.dark, GetRValue(statue), GetGValue(statue), GetBValue(statue));
            key(sample.hwnd, VK_RIGHT, true);
            phase = 2;
        } else if (phase == 2) {
            moved = changed(baseline, frame, 60);
            if (moved < 24) continue;
            key(sample.hwnd, VK_RIGHT, false);
            since = now;
            phase = 3;
        } else if (phase == 3) {
            if (changed(last, frame, 5) > 2) since = now;
            if (now - since >= 400 && changed(baseline, frame, 60) >= 16) {
                phase = 4;
                break;
            }
        }
        last = frame;
    }
    if (sample.hwnd && IsWindow(sample.hwnd)) {
        key(sample.hwnd, VK_RIGHT, false);
        PostMessageW(sample.hwnd, WM_CLOSE, 0, 0);
    }
    DWORD status = STILL_ACTIVE;
    bool exited = WaitForSingleObject(process.hProcess, 10000) == WAIT_OBJECT_0 &&
                  GetExitCodeProcess(process.hProcess, &status) && !status;
    CloseHandle(process.hProcess);
    std::printf("threads phases=%u/4 moved=%d/81 varied=%d center=%06lx exit=%08lx elapsed_ms=%llu\n",
                phase, moved, frame.varied, frame.pixels[40], status,
                (unsigned long long)(GetTickCount64() - start));
    bool pass = phase == 4 && exited;
    std::puts(pass ? "D3D12_THREADS_OK" : "D3D12_THREADS_FAIL");
    return pass ? 0 : 1;
}
