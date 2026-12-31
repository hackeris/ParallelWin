// Verify notification ownership on a private, volatile registry key. Each
// registration gets its own handle so the first request fixes its filter.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>

#include <cstdio>
#include <cwchar>

namespace {
struct Subscribe {
    HKEY key;
    HANDLE event;
    DWORD options;
};

DWORD WINAPI subscribe(void* param)
{
    auto& request = *static_cast<Subscribe*>(param);
    return RegNotifyChangeKeyValue(request.key, FALSE, request.options, request.event, TRUE);
}

bool set_value(HKEY key, DWORD value)
{
    return RegSetValueExW(key, L"Probe", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value)) == ERROR_SUCCESS;
}

bool lifetime(HKEY key, HANDLE event, bool independent)
{
    ResetEvent(event);
    Subscribe request{key, event, REG_NOTIFY_CHANGE_LAST_SET | (independent ? REG_NOTIFY_THREAD_AGNOSTIC : 0u)};
    const auto thread = CreateThread(nullptr, 0, subscribe, &request, 0, nullptr);
    if (!thread) return false;
    DWORD status{};
    const bool posted = WaitForSingleObject(thread, INFINITE) == WAIT_OBJECT_0 &&
        GetExitCodeThread(thread, &status) && status == ERROR_SUCCESS;
    CloseHandle(thread);
    if (!posted) return false;
    if (!independent) return WaitForSingleObject(event, 1500) == WAIT_OBJECT_0;
    return WaitForSingleObject(event, 150) == WAIT_TIMEOUT && set_value(key, 42) &&
        WaitForSingleObject(event, 1500) == WAIT_OBJECT_0;
}

bool aliases(const wchar_t* path, HANDLE event)
{
    HKEY key{};
    if (RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_NOTIFY, &key)) return false;
    HANDLE copy{};
    ResetEvent(event);
    const HANDLE process = GetCurrentProcess();
    const bool ready = DuplicateHandle(process, key, process, &copy, 0, FALSE, DUPLICATE_SAME_ACCESS) &&
        RegNotifyChangeKeyValue(key, FALSE, REG_NOTIFY_CHANGE_LAST_SET, event, TRUE) == ERROR_SUCCESS;
    RegCloseKey(key);
    const bool retained = ready && WaitForSingleObject(event, 120) == WAIT_TIMEOUT;
    if (copy) CloseHandle(copy);
    return retained && WaitForSingleObject(event, 1500) == WAIT_OBJECT_0;
}

bool wait_on_key(HKEY key, IO_STATUS_BLOCK& status)
{
    using Notify = NTSTATUS (NTAPI*)(HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID, PIO_STATUS_BLOCK, ULONG,
                                     BOOLEAN, PVOID, ULONG, BOOLEAN);
    const auto notify = reinterpret_cast<Notify>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtNotifyChangeKey"));
    if (!notify) return false;
    status.Status = 0x1234ABCD;
    status.Information = 1;
    const LONG initial = notify(key, nullptr, nullptr, nullptr, &status, REG_NOTIFY_CHANGE_LAST_SET,
                                FALSE, nullptr, 0, TRUE);
    if (initial != 0x103) {
        std::printf("key notify=%08lx\n", initial);
        return false;
    }
    const auto before = WaitForSingleObject(key, 0);
    const bool wrote = set_value(key, 43);
    const auto after = WaitForSingleObject(key, 1500);
    if (before != WAIT_TIMEOUT || !wrote || after != WAIT_OBJECT_0 || status.Status != 0x10c ||
        status.Information != 0) return false;

    // Re-arming must report a change in the gap, even with a large value.
    static const BYTE padding[65536]{};
    if (RegSetValueExW(key, L"Large", 0, REG_BINARY, padding, sizeof padding)) return false;
    status.Status = 0x1234ABCD;
    const LONG result = notify(key, nullptr, nullptr, nullptr, &status, REG_NOTIFY_CHANGE_LAST_SET,
                               FALSE, nullptr, 0, TRUE);
    return (result == 0x103 || result == 0x10c) && WaitForSingleObject(key, 1500) == WAIT_OBJECT_0 &&
        status.Status == 0x10c && status.Information == 0;
}
}

int main()
{
    wchar_t path[96]{};
    std::swprintf(path, 96, L"Software\\ParallelWinWatch-%lu-%llu", GetCurrentProcessId(), GetTickCount64());
    HKEY root{};
    DWORD disposition{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr,
                        &root, &disposition) || disposition != REG_CREATED_NEW_KEY) return 2;
    const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HKEY reader{}, bound{}, independent{};
    const bool opened = event &&
        !RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_QUERY_VALUE, &reader) &&
        !RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_NOTIFY, &bound) &&
        !RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_NOTIFY | KEY_SET_VALUE, &independent);
    const LONG readOnly = opened ?
        RegNotifyChangeKeyValue(reader, FALSE, REG_NOTIFY_CHANGE_LAST_SET, event, TRUE) : ERROR_INVALID_HANDLE;
    if (reader) RegCloseKey(reader);
    const bool threadExit = opened && lifetime(bound, event, false);
    if (bound) RegCloseKey(bound);
    const bool survives = opened && lifetime(independent, event, true);
    if (independent) RegCloseKey(independent);
    const bool duplicate = opened && aliases(path, event);
    // Remain alive through close on timeout. Check for native-width writes
    // beyond a direct WOW64 status block.
    struct {
        IO_STATUS_BLOCK status{};
        DWORD guard[2] = {0x12aa9876, 0x5601feed};
    } request;
    const bool keyWake = opened && wait_on_key(root, request.status);
    RegCloseKey(root);
    if (event) CloseHandle(event);
    const bool intact = request.guard[0] == 0x12aa9876 && request.guard[1] == 0x5601feed;
    const LONG cleanup = RegDeleteKeyW(HKEY_CURRENT_USER, path);
    std::printf("readOnly=%ld threadExit=%d independent=%d keyWake=%d duplicate=%d intact=%d cleanup=%ld\n",
                readOnly, threadExit, survives, keyWake, duplicate, intact, cleanup);
    if (readOnly != ERROR_ACCESS_DENIED || !threadExit || !survives || !keyWake || !duplicate || !intact || cleanup) return 1;
    std::puts("KEY_NOTIFICATION_OK");
    return 0;
}
