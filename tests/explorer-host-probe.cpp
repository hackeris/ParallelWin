#define WIN32_LEAN_AND_MEAN
#define UNICODE
#include <windows.h>
#include <winternl.h>
#include <cstdint>
#include <cstdio>
#include <cwchar>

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

void CALLBACK mark_apc(ULONG_PTR address)
{
    *reinterpret_cast<bool*>(address) = true;
}

DWORD WINAPI signal_event(void* event)
{
    Sleep(20);
    return SetEvent(event) ? 0 : 1;
}

bool verify_event_waits(HANDLE event)
{
    if (WaitForSingleObject(event, 0) != WAIT_TIMEOUT ||
        !SetEvent(event) ||
        WaitForSingleObject(event, 0) != WAIT_OBJECT_0 ||
        WaitForSingleObject(event, 0) != WAIT_OBJECT_0 ||
        !ResetEvent(event) ||
        WaitForSingleObject(event, 0) != WAIT_TIMEOUT) return false;

    const auto named_event = CreateEventW(nullptr, FALSE, TRUE, L"Local\\ParallelWinExplorerPollTest");
    if (!named_event) return false;
    const auto other_handle = OpenEventW(SYNCHRONIZE, FALSE, L"Local\\ParallelWinExplorerPollTest");
    const bool auto_reset = other_handle &&
        WaitForSingleObject(other_handle, 0) == WAIT_OBJECT_0 &&
        WaitForSingleObject(named_event, 0) == WAIT_TIMEOUT;
    if (other_handle) CloseHandle(other_handle);
    CloseHandle(named_event);
    if (!auto_reset) return false;

    bool called = false;
    if (!QueueUserAPC(mark_apc, GetCurrentThread(), reinterpret_cast<ULONG_PTR>(&called)) ||
        WaitForSingleObject(event, 0) != WAIT_TIMEOUT || called ||
        WaitForSingleObjectEx(event, 0, TRUE) != WAIT_IO_COMPLETION || !called) return false;

    const auto worker = CreateThread(nullptr, 0, signal_event, event, 0, nullptr);
    if (!worker) return false;
    const bool woke = WaitForSingleObject(event, 2000) == WAIT_OBJECT_0;
    const bool joined = WaitForSingleObject(worker, 2000) == WAIT_OBJECT_0;
    CloseHandle(worker);
    return woke && joined && ResetEvent(event);
}

template <typename Function>
bool measure(FILE* log, const char* label, int count, Function function);

bool verify_registry_queries(FILE* log)
{
    using Query = LONG (NTAPI*)(HANDLE, UNICODE_STRING*, ULONG, void*, ULONG, ULONG*);
    const auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryValueKey"));
    if (!query) return false;
    wchar_t path[80];
    std::swprintf(path, sizeof(path) / sizeof(path[0]), L"Software\\ParallelWinProbe-%lu", GetCurrentProcessId());
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, nullptr, REG_OPTION_VOLATILE,
                        KEY_READ | KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
    wchar_t label[] = L"Marker";
    static constexpr wchar_t image_label[] = L"Marker";
    UNICODE_STRING name{sizeof(label) - sizeof(wchar_t), sizeof(label), label};
    UNICODE_STRING image_name{sizeof(image_label) - sizeof(wchar_t), sizeof(image_label),
                              const_cast<wchar_t*>(image_label)};
    MEMORY_BASIC_INFORMATION image_info{};
    const bool name_is_in_image = VirtualQuery(image_label, &image_info, sizeof image_info) == sizeof image_info &&
                                  image_info.Type == MEM_IMAGE;
    const DWORD initial = 23, updated = 41;
    ULONG reply[4]{}, required = 0;
    const auto write = [&](const DWORD& value) {
        return RegSetValueExW(key, label, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value),
                              sizeof(value)) == ERROR_SUCCESS;
    };
    const auto read_full = [&](UNICODE_STRING& query_name, DWORD expected) {
        return query(key, &query_name, 2, reply, sizeof(reply), &required) == 0 &&
               required == sizeof(reply) && reply[1] == REG_DWORD && reply[2] == 4 && reply[3] == expected;
    };
    bool ok = name_is_in_image && write(initial) && read_full(name, initial) && read_full(image_name, initial) &&
        static_cast<ULONG>(query(key, &name, 2, reply, 0, &required)) == 0xc0000023 &&
        required == sizeof(reply) &&
        static_cast<ULONG>(query(key, &name, 2, reply, 3 * sizeof(ULONG), &required)) == 0x80000005 &&
        required == sizeof(reply) && write(updated) && read_full(name, updated) && read_full(image_name, updated);
    for (int pass = 0; ok && pass < 3; ++pass) {
        ok = measure(log, "NT registry query", 30000, [&] { return read_full(name, updated); }) &&
             measure(log, "NT registry image name", 30000, [&] { return read_full(image_name, updated); });
    }
    ok = ok && RegDeleteValueW(key, label) == ERROR_SUCCESS &&
        static_cast<ULONG>(query(key, &name, 2, reply, sizeof(reply), &required)) == 0xc0000034;
    RegCloseKey(key);
    return RegDeleteKeyW(HKEY_CURRENT_USER, path) == ERROR_SUCCESS && ok;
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
    if (!verify_event_waits(event)) {
        std::fputs("event wait semantics failed\n", log);
        return 5;
    }
    std::fputs("event wait semantics passed\n", log);
    if (!verify_registry_queries(log)) {
        std::fputs("registry query semantics failed\n", log);
        return 6;
    }
    std::fputs("registry query semantics passed\n", log);

    BITMAPINFO bitmap_info{};
    bitmap_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap_info.bmiHeader.biWidth = 1024;
    bitmap_info.bmiHeader.biHeight = -768;
    bitmap_info.bmiHeader.biPlanes = 1;
    bitmap_info.bmiHeader.biBitCount = 32;
    void* pixels = nullptr;
    const auto bitmap = CreateDIBSection(nullptr, &bitmap_info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    const auto dc = CreateCompatibleDC(nullptr);
    if (!dc || !bitmap || !pixels) return 7;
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
    return passed ? 0 : 8;
}
