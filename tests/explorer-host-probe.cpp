#define WIN32_LEAN_AND_MEAN
#define UNICODE
#include <windows.h>
#include <winternl.h>
#include <cstdint>
#include <cstdio>

namespace {
constexpr UINT probe_message = WM_APP + 7;
constexpr LRESULT probe_result = 0x173;
constexpr UINT send_message_operation = 0x2b1;
using NtQueryProcess = LONG (WINAPI*)(HANDLE, ULONG, void*, ULONG, ULONG*);
using NtGetProp = HANDLE (WINAPI*)(HWND, ATOM);
using NtMessageCall = LRESULT (WINAPI*)(HWND, UINT, WPARAM, LPARAM, void*, UINT, BOOL);

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == probe_message) return probe_result;
    return DefWindowProcW(window, message, wp, lp);
}

template <typename Function>
bool measure(FILE* log, const char* label, int count, Function function)
{
    LARGE_INTEGER frequency{}, before{}, after{};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&before);
    for (int i = 0; i < count; ++i) {
        if (!function()) {
            std::fprintf(log, "%s failed (%lu)\n", label, GetLastError());
            return false;
        }
    }
    QueryPerformanceCounter(&after);
    auto us = (after.QuadPart - before.QuadPart) * 1000000.0 / frequency.QuadPart;
    std::fprintf(log, "%-24s %10.3f us/op over %d operations\n", label, us / count, count);
    return true;
}
}

int main()
{
    FILE* log = std::fopen("C:\\ExplorerHostProbe.txt", "w");
    if (!log) return 1;
    const auto instance = GetModuleHandleW(nullptr);
    const auto win32u = GetModuleHandleW(L"win32u.dll");
    const auto nt = GetModuleHandleW(L"ntdll.dll");
    const auto query = reinterpret_cast<NtQueryProcess>(GetProcAddress(nt, "NtQueryInformationProcess"));
    const auto get_prop = reinterpret_cast<NtGetProp>(GetProcAddress(win32u, "NtUserGetProp"));
    const auto message_call = reinterpret_cast<NtMessageCall>(GetProcAddress(win32u, "NtUserMessageCall"));

    WNDCLASSW wc{};
    wc.lpfnWndProc = window_proc;
    wc.hInstance = instance;
    wc.lpszClassName = L"ExplorerHostProbe";
    if (!query || !get_prop || !message_call || !RegisterClassW(&wc)) return 2;
    const auto window = CreateWindowW(wc.lpszClassName, L"Explorer host probe", WS_OVERLAPPEDWINDOW,
                                      10, 10, 300, 200, nullptr, nullptr, instance, nullptr);
    if (!window) return 3;
    const ATOM atom = GlobalAddAtomW(L"ExplorerHostProbe");
    const auto token = reinterpret_cast<HANDLE>(17);
    if (!atom || !SetPropW(window, MAKEINTATOM(atom), token)) return 4;
    const auto event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!event) return 5;

    BITMAPINFO bitmap_info{};
    bitmap_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap_info.bmiHeader.biWidth = 1024;
    bitmap_info.bmiHeader.biHeight = -768;
    bitmap_info.bmiHeader.biPlanes = 1;
    bitmap_info.bmiHeader.biBitCount = 32;
    void* pixels = nullptr;
    const auto bitmap = CreateDIBSection(nullptr, &bitmap_info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    const auto dc = CreateCompatibleDC(nullptr);
    if (!dc || !bitmap || !pixels) return 6;
    const auto old = SelectObject(dc, bitmap);

    std::fprintf(log, "dpi=%u desktop=%dx%d\n", GetDpiForWindow(window),
                 GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    const auto proc = GetCurrentProcess();
    PROCESS_BASIC_INFORMATION info{};
    std::uint64_t value = 1;
    bool passed = true;
    for (int pass = 0; pass < 3; ++pass) {
        passed &= measure(log, "guest arithmetic (1000)", 20000, [&] {
            for (int i = 0; i < 1000; ++i) {
                value = value * 1664525u + 1013904223u;
                asm volatile("" : "+r"(value));
            }
            return true;
        });
        passed &= measure(log, "NT process query", 40000, [&] {
            return query(proc, 0, &info, sizeof(info), nullptr) == 0;
        });
        passed &= measure(log, "NT event poll", 40000, [&] {
            return WaitForSingleObject(event, 0) == WAIT_TIMEOUT;
        });
        passed &= measure(log, "Win32k property query", 40000, [&] {
            return get_prop(window, atom) == token;
        });
        passed &= measure(log, "Win32k window callback", 10000, [&] {
            return message_call(window, probe_message, 0, 0, nullptr, send_message_operation, FALSE) == probe_result;
        });
        passed &= measure(log, "GDI 1024x768 fill", 200, [&] {
            return PatBlt(dc, 0, 0, 1024, 768, PATINVERT) != 0;
        });
    }
    std::fputs(passed ? "done\n" : "failed\n", log);
    std::fclose(log);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    CloseHandle(event);
    DestroyWindow(window);
    return passed ? 0 : 7;
}
