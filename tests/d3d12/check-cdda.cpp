// Exercise the official Windows x64 binary without touching its assets,
// existing settings or save games. SDL's renderer and the loaded DLLs
// are checked independently of the observed tutorial movement.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
namespace {
constexpr int width = 1024, height = 640;
struct Game {
    DWORD pid;
    HWND window = nullptr;
};
BOOL CALLBACK find_game(HWND window, LPARAM ctx) {
    auto& game = *reinterpret_cast<Game*>(ctx);
    DWORD pid = 0;
    RECT r{};
    GetWindowThreadProcessId(window, &pid);
    if (game.pid != pid || !IsWindowVisible(window) || !GetClientRect(window, &r) || r.right != width ||
        r.bottom != height)
        return TRUE;
    game.window = window;
    return FALSE;
}
bool local_dll(const MODULEENTRY32W& module, const wchar_t* folder, const wchar_t* name) {
    const wchar_t* p = module.szExePath;
    if (!std::wcsncmp(p, L"\\??\\", 4) || !std::wcsncmp(p, L"\\\\?\\", 4))
        p += 4;
    const size_t n = std::wcslen(folder);
    return !_wcsicmp(module.szModule, name) && !_wcsnicmp(p, folder, n) && p[n] == L'\\' &&
           !_wcsicmp(p + n + 1, name);
}
bool local_driver(DWORD pid, const wchar_t* folder) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    if (snapshot == INVALID_HANDLE_VALUE)
        return false;
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool dxgi = false, d3d12 = false;
    for (BOOL ok = Module32FirstW(snapshot, &entry); ok; ok = Module32NextW(snapshot, &entry)) {
        dxgi |= local_dll(entry, folder, L"dxgi.dll");
        d3d12 |= local_dll(entry, folder, L"d3d12.dll");
    }
    CloseHandle(snapshot);
    std::printf("local d3d12=%d dxgi=%d\n", d3d12, dxgi);
    return d3d12 && dxgi;
}
struct Image {
    HDC dc = CreateCompatibleDC(nullptr);
    DWORD* pixels = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    Image() {
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB};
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
        if (!previous || !pixels)
            return false;
        HDC src = GetDC(window);
        if (!src)
            return false;
        BOOL copied = BitBlt(dc, 0, 0, width, height, src, 0, 0, SRCCOPY);
        ReleaseDC(window, src);
        GdiFlush();
        return copied;
    }
    int count(int x0, int y0, int x1, int y1, DWORD rgb) const {
        int n = 0;
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
                n += (pixels[y * width + x] & 0xffffff) == rgb;
        return n;
    }
    // Locate a vertical gray wall to the left of the player. Moving
    // one tile east must translate the wall by exactly one tile.
    int wall() const {
        for (int x = 145; x < 334; ++x) {
            int n = 0;
            for (int y = 248; y < 428; ++y) {
                DWORD c = pixels[y * width + x];
                int g = GetGValue(c);
                n += g > 72 && std::abs(GetRValue(c) - g) < 6 && std::abs(GetBValue(c) - g) < 6;
            }
            if (n > 50)
                return x;
        }
        return 0;
    }
};
bool key(HWND window, UINT vk) {
    LPARAM flags = 1 | (MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) << 16);
    if (vk == VK_RIGHT)
        flags |= 1 << 24;
    if (!PostMessageW(window, WM_KEYDOWN, vk, flags))
        return false;
    Sleep(45);
    return PostMessageW(window, WM_KEYUP, vk, flags | 0xc0000000);
}
bool play(Game& game, HANDLE process, const wchar_t* folder, bool full) {
    const ULONGLONG start = GetTickCount64();
    ULONGLONG stable = 0;
    int left = 0;
    bool tutorial = false;
    Image frame;
    while (GetTickCount64() - start < 300000 && WaitForSingleObject(process, 200) == WAIT_TIMEOUT) {
        if (!game.window)
            EnumWindows(find_game, reinterpret_cast<LPARAM>(&game));
        if (!game.window || !frame.capture(game.window))
            continue;
        ULONGLONG t = GetTickCount64();
        if (!tutorial) {
            // The blue-and-cyan title identifies the fully drawn menu.
            int title = frame.count(128, 8, 896, 283, 0x6464ff) + frame.count(128, 8, 896, 283, 0x00f0ff);
            if (title < 1000)
                continue;
            std::printf("main menu pixels=%d ready_ms=%llu\n", title, t - start);
            if (!local_driver(game.pid, folder))
                return false;
            for (int i = 0; i < 3; ++i) {
                if (!key(game.window, VK_RIGHT))
                    return false;
                Sleep(320);
            }
            if (!key(game.window, VK_RETURN))
                return false;
            tutorial = true;
            continue;
        }
        if (frame.count(834, 0, width, 176, 0x006e00) < 100)
            continue;
        int edge = frame.wall();
        int dialog = frame.count(190, 0, 655, 166, 0xffffff);
        if (!left) {
            if (!edge || dialog > 100)
                continue;
            if (!stable)
                stable = t;
            if (t - stable < 1300)
                continue;
            left = edge;
            std::printf("tutorial wall=%d ready_ms=%llu\n", left, t - start);
            if (!key(game.window, VK_RIGHT))
                return false;
        } else if (left - edge == (full ? 32 : 20) && dialog >= 1000) {
            std::printf("move wall=%d delta=%d tutorial_text_pixels=%d elapsed_ms=%llu\n", edge, left - edge,
                        dialog, t - start);
            return true;
        }
    }
    std::printf("timed out or game exited window=%d tutorial=%d wall=%d\n", !!game.window, tutorial, left);
    return false;
}
bool atlases(const wchar_t* profile, bool full) {
    wchar_t file[128];
    std::swprintf(file, 128, L"%ls\\config\\debug.log", profile);
    FILE* log = _wfopen(file, L"rb");
    if (!log)
        return false;
    char line[2048];
    unsigned seen = 0;
    while (std::fgets(line, sizeof(line), log)) {
        const char* text = std::strstr(line, "atlas upload:");
        if (!text)
            continue;
        std::printf("%s", text);
        if (!std::strstr(text, "renderer=direct3d12 ") || !std::strstr(text, "sdl=3.4.10 ")) {
            seen = 0;
            break;
        }
        if (std::strstr(text, full ? "tileset=UltimateCataclysm " : "tileset=retrodays "))
            seen |= 1;
        if (std::strstr(text, "tileset=MshockXottoplus_Portraits "))
            seen |= 2;
        if (std::strstr(text, "tileset=Larwick Overmap "))
            seen |= 4;
    }
    std::fclose(log);
    return seen == 7;
}
} // namespace
int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    const bool full = argc == 2 && !std::strcmp(argv[1], "--ultimate");
    if (argc != 1 && !full)
        return 2;
    SetProcessDPIAware();
    wchar_t folder[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, folder, MAX_PATH);
    if (!n || n >= MAX_PATH)
        return 2;
    wchar_t* leaf = std::wcsrchr(folder, L'\\');
    if (!leaf)
        return 2;
    *leaf = 0;
    if (!SetCurrentDirectoryW(folder) || !SetEnvironmentVariableW(L"SDL_RENDER_DRIVER", L"direct3d12") ||
        !SetEnvironmentVariableW(L"SDL_AUDIODRIVER", L"dummy"))
        return 2;
    wchar_t profile[64], path[128], cmd[256];
    std::swprintf(profile, 64, L"cdda-test-%lu-%llu", GetCurrentProcessId(), GetTickCount64());
    std::swprintf(path, 128, L"%ls\\config", profile);
    if (!CreateDirectoryW(profile, nullptr) || !CreateDirectoryW(path, nullptr))
        return 2;
    std::swprintf(path, 128, L"%ls\\config\\options.json", profile);
    FILE* f = _wfopen(path, L"wb");
    if (!f)
        return 2;
    std::fprintf(f, R"json([
        {"name":"USE_LANG","value":"en"},
        {"name":"SOUND_ENABLED","value":"false"},
        {"name":"FULLSCREEN","value":"no"},
        {"name":"TERMINAL_X","value":"128"},
        {"name":"TERMINAL_Y","value":"40"},
        {"name":"TILES","value":"%s"}
    ])json",
                 full ? "UltimateCataclysm" : "retrodays");
    if (std::fclose(f))
        return 2;
    std::swprintf(cmd, 256, L"cataclysm-tiles.exe --userdir %ls/", profile);
    std::printf("profile=%ls\n", profile);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(L"cataclysm-tiles.exe", cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup,
                        &process)) {
        std::printf("CreateProcess failed %lu\n", GetLastError());
        return 2;
    }
    CloseHandle(process.hThread);
    Game game{process.dwProcessId};
    bool ok = play(game, process.hProcess, folder, full);
    if (game.window && WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT)
        PostMessageW(game.window, WM_CLOSE, 0, 0);
    DWORD status = STILL_ACTIVE;
    bool exited = WaitForSingleObject(process.hProcess, 20000) == WAIT_OBJECT_0 &&
                  GetExitCodeProcess(process.hProcess, &status);
    CloseHandle(process.hProcess);
    ok = atlases(profile, full) && ok && exited && !status;
    std::printf("exit=%08lx\n", status);
    std::puts(ok ? "D3D12_CDDA_OK" : "D3D12_CDDA_FAIL");
    return ok ? 0 : 1;
}
