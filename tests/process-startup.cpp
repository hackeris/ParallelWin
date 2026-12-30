// Cross-check the startup information supplied by the caller and the kernel.
// The only handles queried belong to this test and its child.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <vector>

namespace {
using Query = LONG (NTAPI*)(HANDLE, ULONG, void*, ULONG, ULONG*);
constexpr wchar_t title[] = L"ParallelWin 标题 \U0001f5d7";
constexpr ULONG titleBytes = sizeof(title) - sizeof(wchar_t);
constexpr ULONG mismatch = 0xc0000004;
constexpr ULONG uptimeClass = 88;
static_assert(ProcessWindowInformation == 50);

bool checkTitle(Query query, HANDLE process)
{
    ULONG length{};
    auto status = query(process, ProcessWindowInformation, nullptr, 0, &length);
    std::printf("window size status=%08lx bytes=%lu\n", status, length);
    if (static_cast<ULONG>(status) != mismatch || length < 6 + titleBytes || length > 8 + titleBytes) return false;
    std::vector<BYTE> buffer(length + 16, 0xac);
    ULONG returned{};
    status = query(process, ProcessWindowInformation, buffer.data(), length, &returned);
    DWORD flags{};
    USHORT bytes{};
    std::memcpy(&flags, buffer.data(), 4);
    std::memcpy(&bytes, buffer.data() + 4, 2);
    std::printf("title bytes=%hu flags=%lx returned=%lu status=%08lx\n", bytes, flags, returned, status);
    if (status || bytes != titleBytes || !(flags & STARTF_USESHOWWINDOW) || returned != length ||
        std::memcmp(buffer.data() + 6, title, bytes) || buffer[length] != 0xac) return false;
    std::memset(buffer.data(), 0xac, buffer.size());
    status = query(process, ProcessWindowInformation, buffer.data(), length - 1, &returned);
    return status < 0 && returned == length && buffer[length - 1] == 0xac;
}

struct Uptime {
    ULONGLONG query, unbiased, ended, elapsed, running, suspended;
    ULONG flags, padding;
};
static_assert(sizeof(Uptime) == 56);
bool sample(Query query, HANDLE process, Uptime& value)
{
    ULONG length{};
    ULONG sentinel = 0x11223344;
    auto shortResult = query(process, uptimeClass, &sentinel, sizeof(sentinel), &length);
    std::printf("uptime short=%08lx bytes=%lu intact=%d\n", shortResult, length, sentinel == 0x11223344);
    if (static_cast<ULONG>(shortResult) != mismatch || length != sizeof(value) || sentinel != 0x11223344) return false;
    if (query(process, uptimeClass, &value, sizeof(value), &length) || length != sizeof(value)) return false;
    std::printf("ended=%d elapsed=%llu running=%llu suspended=%llu\n",
                !!value.ended, value.elapsed, value.running, value.suspended);
    return value.query && value.unbiased <= value.query && value.ended <= value.query &&
           value.running <= value.elapsed && value.suspended <= value.elapsed;
}
}

int main(int argc, char**)
{
    const auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    if (!query) return 1;
    if (argc > 1) {
        STARTUPINFOW startup{};
        GetStartupInfoW(&startup);
        if (!startup.lpTitle || std::wcscmp(startup.lpTitle, title)) return 2;
        return checkTitle(query, GetCurrentProcess()) ? 0 : 3;
    }
    wchar_t image[MAX_PATH]{}, command[] = L"ProcessStartup.exe child", caption[64]{};
    std::wcscpy(caption, title);
    const DWORD n = GetModuleFileNameW(nullptr, image, MAX_PATH);
    if (!n || n >= MAX_PATH) return 4;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.lpTitle = caption;
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_SHOWNORMAL;
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(image, command, nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, nullptr, &startup, &child)) {
        std::printf("create=%lu\n", GetLastError());
        return 5;
    }
    bool ok = checkTitle(query, child.hProcess);
    Uptime before{}, waiting{}, ended{}, later{};
    ok &= sample(query, child.hProcess, before);
    Sleep(60);
    ok &= sample(query, child.hProcess, waiting);
    ok &= !before.ended && !waiting.ended && waiting.query > before.query && waiting.elapsed > before.elapsed;
    ok &= waiting.suspended > before.suspended && waiting.suspended - before.suspended >= 300000;
    DWORD exit = STILL_ACTIVE;
    if (ResumeThread(child.hThread) != DWORD(-1) && WaitForSingleObject(child.hProcess, 20000) == WAIT_OBJECT_0)
        GetExitCodeProcess(child.hProcess, &exit);
    ok &= exit == 0;
    if (exit != STILL_ACTIVE) {
        ok &= sample(query, child.hProcess, ended);
        Sleep(35);
        ok &= sample(query, child.hProcess, later);
        ok &= ended.ended && ended.ended == later.ended && ended.elapsed == later.elapsed && ended.running == later.running &&
              ended.suspended == later.suspended;
    }
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    std::printf("child exit=%lu\n", exit);
    if (ok) std::puts("PROCESS_STARTUP_OK");
    return ok ? 0 : 6;
}
