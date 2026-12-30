// Run the unmodified SDL2 game offline, drag the default DUST brush and
// verify that particles leave the stroke and fall under gravity.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <cstdio>
#include <cwchar>

namespace {
constexpr unsigned width = 629, height = 424;
struct Game {
    DWORD pid;
    HWND window = nullptr;
};
BOOL CALLBACK find_game(HWND window, LPARAM arg) {
    auto& game = *reinterpret_cast<Game*>(arg);
    DWORD pid = 0;
    wchar_t name[64]{};
    GetWindowThreadProcessId(window, &pid);
    if (pid != game.pid || !IsWindowVisible(window) || !GetClassNameW(window, name, 64) ||
        std::wcscmp(name, L"SDL_app"))
        return TRUE;
    game.window = window;
    return FALSE;
}
bool loaded(DWORD pid) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    if (snapshot == INVALID_HANDLE_VALUE) {
        std::printf("module snapshot failed %lu\n", GetLastError());
        return false;
    }
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool dxgi = false, d3d12 = false;
    for (BOOL more = Module32FirstW(snapshot, &entry); more; more = Module32NextW(snapshot, &entry)) {
        dxgi |= !_wcsicmp(entry.szModule, L"dxgi.dll");
        d3d12 |= !_wcsicmp(entry.szModule, L"d3d12.dll");
    }
    CloseHandle(snapshot);
    std::printf("modules d3d12=%d dxgi=%d\n", d3d12, dxgi);
    return dxgi && d3d12;
}
struct Image {
    HDC dc = CreateCompatibleDC(nullptr);
    DWORD* pixels = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    Image() {
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), (LONG)width, -(LONG)height, 1, 32, BI_RGB};
        if (dc)
            bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0);
        if (bitmap)
            previous = SelectObject(dc, bitmap);
    }
    ~Image() {
        if (previous)
            SelectObject(dc, previous);
        if (bitmap)
            DeleteObject(bitmap);
        if (dc)
            DeleteDC(dc);
    }
    bool capture(HWND window) {
        RECT client{};
        if (!previous || !pixels || !GetClientRect(window, &client) || client.right != width ||
            client.bottom != height)
            return false;
        HDC source = GetDC(window);
        if (!source)
            return false;
        BOOL ok = BitBlt(dc, 0, 0, width, height, source, 0, 0, SRCCOPY);
        ReleaseDC(window, source);
        GdiFlush();
        return ok;
    }
    DWORD rgb(unsigned x, unsigned y) const { return pixels[y * width + x] & 0xffffff; }
    unsigned palette() const {
        return (rgb(574, 385) == 0xff0000) + (rgb(580, 388) == 0xffe0a0) + (rgb(17, 392) == 0x88e788) +
               (rgb(393, 399) == 0xffd090) + (rgb(464, 400) == 0xffffff);
    }
    unsigned dust(unsigned first, unsigned last) const {
        unsigned n = 0;
        for (unsigned y = first; y <= last; ++y)
            for (unsigned x = 190; x < 410; ++x)
                n += rgb(x, y) == 0xffe0a0;
        return n;
    }
};

bool exercise(HANDLE process, Game& game) {
    Image image;
    ULONGLONG start = GetTickCount64();
    unsigned stable = 0;
    while (GetTickCount64() - start < 30000 && WaitForSingleObject(process, 60) == WAIT_TIMEOUT) {
        if (!game.window)
            EnumWindows(find_game, reinterpret_cast<LPARAM>(&game));
        if (!game.window)
            continue;
        stable = image.capture(game.window) && image.palette() == 5 ? stable + 1 : 0;
        if (stable >= 2)
            break;
    }
    std::printf("window=%d palette=%u/5 ready_ms=%llu\n", !!game.window, stable ? image.palette() : 0,
                GetTickCount64() - start);
    if (!stable || !loaded(game.pid))
        return false;
    HWND window = game.window;
    auto send = [window](UINT msg, WPARAM key, LPARAM data) {
        return PostMessageW(window, msg, key, data) != 0;
    };
    // Hide the initial help overlay. The game still processes all Win32
    // input through SDL; the test sends no events to the system cursor.
    if (!send(WM_KEYDOWN, VK_F1, 0x003b0001) || !send(WM_KEYUP, VK_F1, 0xc03b0001))
        return false;
    Sleep(120);
    if (!image.capture(window) || image.dust(50, 365) || !send(WM_MOUSEMOVE, 0, MAKELPARAM(287, 65)) ||
        !send(WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(287, 65)))
        return false;
    unsigned top = 0;
    for (unsigned i = 1; i <= 26; ++i) {
        Sleep(30);
        if (!send(WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(287 + i, 65)))
            return false;
        if (!(i % 4) && image.capture(window)) {
            unsigned current = image.dust(52, 85);
            if (current > top)
                top = current;
        }
    }
    if (!send(WM_LBUTTONUP, 0, MAKELPARAM(313, 65)) || !send(WM_MOUSEMOVE, 0, MAKELPARAM(60, 50)))
        return false;
    start = GetTickCount64();
    unsigned fallen = 0, remaining = 0;
    while (GetTickCount64() - start < 20000 && WaitForSingleObject(process, 80) == WAIT_TIMEOUT) {
        if (!image.capture(window) || image.palette() != 5)
            continue;
        fallen = image.dust(145, 375);
        remaining = image.dust(52, 85);
        if (fallen >= 32 && remaining <= top / 3)
            break;
    }
    std::printf("stroke=%u below=%u remaining=%u fall_ms=%llu\n", top, fallen, remaining,
                GetTickCount64() - start);
    return top >= 16 && fallen >= 32 && remaining <= top / 3;
}
} // namespace
int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    SetProcessDPIAware();
    constexpr wchar_t program[] = L"Powder.exe";
    wchar_t dir[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, dir, MAX_PATH);
    if (!n || n >= MAX_PATH)
        return 2;
    auto* leaf = std::wcsrchr(dir, L'\\');
    if (!leaf)
        return 2;
    *leaf = 0;
    if (!SetCurrentDirectoryW(dir) || !SetEnvironmentVariableW(L"SDL_RENDER_DRIVER", L"direct3d12"))
        return 2;
    wchar_t profile[64], command[256];
    std::swprintf(profile, 64, L"powder-test-%lu-%llu", GetCurrentProcessId(), GetTickCount64());
    if (!CreateDirectoryW(profile, nullptr))
        return 2;
    std::swprintf(command, 256, L"Powder.exe disable-network ddir %ls scale:1 disable-bluescreen", profile);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(program, command, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
        std::printf("CreateProcess failed %lu\n", GetLastError());
        RemoveDirectoryW(profile);
        return 2;
    }
    CloseHandle(process.hThread);
    Game game{process.dwProcessId};
    bool ok = exercise(process.hProcess, game);
    if (game.window && WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT)
        PostMessageW(game.window, WM_CLOSE, 0, 0);
    DWORD status = STILL_ACTIVE;
    bool ended = WaitForSingleObject(process.hProcess, 10000) == WAIT_OBJECT_0 &&
                 GetExitCodeProcess(process.hProcess, &status);
    CloseHandle(process.hProcess);
    if (ended) {
        wchar_t prefs[96];
        std::swprintf(prefs, 96, L"%ls\\powder.pref", profile);
        DeleteFileW(prefs);
        RemoveDirectoryW(profile);
    }
    std::printf("exit=%08lx\n", status);
    ok = ok && ended && !status;
    std::puts(ok ? "D3D12_POWDER_OK" : "D3D12_POWDER_FAIL");
    return ok ? 0 : 1;
}
