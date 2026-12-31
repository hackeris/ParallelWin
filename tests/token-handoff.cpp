#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

namespace {

struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    explicit operator bool() const { return value && value != INVALID_HANDLE_VALUE; }
};

bool query_privilege(HANDLE token, const LUID& luid, bool& enabled)
{
    DWORD bytes = 0;
    GetTokenInformation(token, TokenPrivileges, nullptr, 0, &bytes);
    if (!bytes) return false;
    std::vector<BYTE> buffer(bytes);
    if (!GetTokenInformation(token, TokenPrivileges, buffer.data(), bytes, &bytes)) return false;
    const auto* privileges = reinterpret_cast<const TOKEN_PRIVILEGES*>(buffer.data());
    for (DWORD i = 0; i < privileges->PrivilegeCount; ++i) {
        const auto& entry = privileges->Privileges[i];
        if (entry.Luid.LowPart == luid.LowPart && entry.Luid.HighPart == luid.HighPart) {
            enabled = (entry.Attributes & SE_PRIVILEGE_ENABLED) != 0;
            return true;
        }
    }
    return false;
}

bool set_privilege(HANDLE token, const LUID& luid, bool enabled)
{
    TOKEN_PRIVILEGES update{1, {{luid, enabled ? SE_PRIVILEGE_ENABLED : 0u}}};
    SetLastError(ERROR_SUCCESS);
    return AdjustTokenPrivileges(token, FALSE, &update, 0, nullptr, nullptr) && GetLastError() == ERROR_SUCCESS;
}

HANDLE argument(const wchar_t* number)
{
    return reinterpret_cast<HANDLE>(std::wcstoull(number, nullptr, 10));
}

int child(HANDLE read_only, HANDLE writable, HANDLE ready, HANDLE changed, const LUID& luid)
{
    bool disabled_before = true, enabled_after = false;
    const bool before = query_privilege(read_only, luid, disabled_before) && !disabled_before;
    SetEvent(ready);
    if (WaitForSingleObject(changed, 5000) != WAIT_OBJECT_0) return 2;
    const bool after = query_privilege(read_only, luid, enabled_after) && enabled_after;
    const bool read_only_wrote = set_privilege(read_only, luid, false);
    const DWORD denied = read_only_wrote ? 0 : GetLastError();
    const bool changed_in_child = set_privilege(writable, luid, false);
    std::printf("child_before=%d child_after=%d query_only_error=%lu child_write=%d\n",
                before, after, denied, changed_in_child);
    return before && after && denied == ERROR_ACCESS_DENIED && changed_in_child ? 0 : 3;
}

}  // namespace

int wmain(int argc, wchar_t** argv)
{
    LUID luid{};
    if (!LookupPrivilegeValueW(nullptr, L"SeChangeNotifyPrivilege", &luid)) return 1;
    if (argc == 5)
        return child(argument(argv[1]), argument(argv[2]), argument(argv[3]), argument(argv[4]), luid);

    Handle process, original, copy, read_only, writable;
    constexpr DWORD rights = TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ADJUST_PRIVILEGES;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &process.value) ||
        !DuplicateTokenEx(process.value, rights, nullptr, SecurityImpersonation, TokenImpersonation, &original.value) ||
        !set_privilege(original.value, luid, false) ||
        !DuplicateTokenEx(original.value, TOKEN_QUERY, nullptr, SecurityImpersonation, TokenImpersonation, &copy.value))
        return 4;

    const auto self = GetCurrentProcess();
    if (!DuplicateHandle(self, original.value, self, &read_only.value, TOKEN_QUERY, TRUE, 0) ||
        !DuplicateHandle(self, original.value, self, &writable.value, TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES, TRUE, 0))
        return 5;

    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    Handle ready{CreateEventW(&inherit, FALSE, FALSE, nullptr)}, changed{CreateEventW(&inherit, FALSE, FALSE, nullptr)};
    if (!ready || !changed) return 6;
    wchar_t exe[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return 7;
    auto command = L"\"" + std::wstring(exe) + L"\"";
    for (HANDLE handle : {read_only.value, writable.value, ready.value, changed.value})
        command += L" " + std::to_wstring(reinterpret_cast<std::uintptr_t>(handle));

    STARTUPINFOW startup{sizeof startup};
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(exe, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &info)) return 8;
    Handle child_process{info.hProcess}, child_thread{info.hThread};
    if (WaitForSingleObject(ready.value, 5000) != WAIT_OBJECT_0) return 9;
    if (!set_privilege(original.value, luid, true)) return 10;
    SetEvent(changed.value);
    DWORD result = 0;
    if (WaitForSingleObject(child_process.value, 7000) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(child_process.value, &result)) return 11;

    bool original_enabled = true, copy_enabled = true;
    const bool original_changed = query_privilege(original.value, luid, original_enabled) && !original_enabled;
    const bool copy_unchanged = query_privilege(copy.value, luid, copy_enabled) && !copy_enabled;
    std::printf("child_exit=%lu parent_observed_child_change=%d independent_copy=%d\n",
                result, original_changed, copy_unchanged);
    return result == 0 && original_changed && copy_unchanged ? 0 : 12;
}
