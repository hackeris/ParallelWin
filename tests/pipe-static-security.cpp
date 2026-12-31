#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <string>
#include <vector>

namespace {

struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    explicit operator bool() const { return value && value != INVALID_HANDLE_VALUE; }
};

enum class Privilege { Missing, Disabled, Enabled };

bool get_privilege(HANDLE token, const LUID& luid, Privilege& result)
{
    DWORD bytes = 0;
    GetTokenInformation(token, TokenPrivileges, nullptr, 0, &bytes);
    if (!bytes) return false;
    std::vector<BYTE> buffer(bytes);
    if (!GetTokenInformation(token, TokenPrivileges, buffer.data(), bytes, &bytes)) return false;
    const auto* privileges = reinterpret_cast<const TOKEN_PRIVILEGES*>(buffer.data());
    result = Privilege::Missing;
    for (DWORD i = 0; i < privileges->PrivilegeCount; ++i) {
        const auto& entry = privileges->Privileges[i];
        if (entry.Luid.LowPart == luid.LowPart && entry.Luid.HighPart == luid.HighPart) {
            result = entry.Attributes & SE_PRIVILEGE_ENABLED ? Privilege::Enabled : Privilege::Disabled;
            break;
        }
    }
    return true;
}

bool check(const wchar_t* label, DWORD qos, SECURITY_IMPERSONATION_LEVEL expected_level,
           bool disable, Privilege expected_privilege)
{
    LUID luid{};
    Handle process, opening_token;
    if (!LookupPrivilegeValueW(nullptr, L"SeChangeNotifyPrivilege", &luid) ||
        !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &process.value) ||
        !DuplicateTokenEx(process.value, TOKEN_QUERY | TOKEN_IMPERSONATE | TOKEN_ADJUST_PRIVILEGES,
                          nullptr, SecurityImpersonation, TokenImpersonation, &opening_token.value)) return false;
    TOKEN_PRIVILEGES privilege{1, {{luid, disable ? 0u : SE_PRIVILEGE_ENABLED}}};
    SetLastError(ERROR_SUCCESS);
    if (!AdjustTokenPrivileges(opening_token.value, FALSE, &privilege, 0, nullptr, nullptr) ||
        GetLastError() != ERROR_SUCCESS) return false;

    const auto pipe = L"\\\\.\\pipe\\PWStaticSecurity-" + std::to_wstring(GetCurrentProcessId()) + L"-" + label;
    Handle server{CreateNamedPipeW(pipe.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                  PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 1, 4096, 4096, 0, nullptr)};
    if (!server || !SetThreadToken(nullptr, opening_token.value)) return false;
    Handle client{CreateFileW(pipe.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                              SECURITY_SQOS_PRESENT | qos, nullptr)};
    const DWORD open_error = client ? 0 : GetLastError();
    if (!RevertToSelf() || !client) {
        std::printf("%ls client_open_error=%lu\n", label, open_error);
        return false;
    }
    if (!ConnectNamedPipe(server.value, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) return false;
    char received = 0;
    DWORD count = 0;
    if (!WriteFile(client.value, "A", 1, &count, nullptr) || count != 1 ||
        !ReadFile(server.value, &received, 1, &count, nullptr) || count != 1 || received != 'A') return false;
    if (!ImpersonateNamedPipeClient(server.value)) {
        std::printf("%ls impersonation_error=%lu\n", label, GetLastError());
        return false;
    }

    Handle actual_token;
    SECURITY_IMPERSONATION_LEVEL actual_level{};
    Privilege actual_privilege{};
    const bool queried = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &actual_token.value) &&
        GetTokenInformation(actual_token.value, TokenImpersonationLevel, &actual_level, sizeof(actual_level), &count) &&
        get_privilege(actual_token.value, luid, actual_privilege);
    bool allowed_only_as_requested = true;
    if (expected_level == SecurityIdentification) {
        wchar_t self[MAX_PATH];
        if (!GetModuleFileNameW(nullptr, self, MAX_PATH)) {
            allowed_only_as_requested = false;
        } else {
            Handle opened{CreateFileW(self, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr)};
            const DWORD error = opened ? 0 : GetLastError();
            allowed_only_as_requested = !opened && (error == ERROR_BAD_IMPERSONATION_LEVEL || error == ERROR_ACCESS_DENIED);
            std::printf("%ls implicit_file_open_error=%lu\n", label, error);
        }
    }
    const bool reverted = RevertToSelf() != FALSE;
    std::printf("%ls queried=%d level=%d expected_level=%d privilege=%d expected_privilege=%d\n",
                label, queried, actual_level, expected_level,
                static_cast<int>(actual_privilege), static_cast<int>(expected_privilege));
    return queried && reverted && allowed_only_as_requested &&
           actual_level == expected_level && actual_privilege == expected_privilege;
}

}  // namespace

int main()
{
    const bool enabled = check(L"enabled-at-open", SECURITY_IMPERSONATION,
                               SecurityImpersonation, false, Privilege::Enabled);
    const bool disabled = check(L"disabled-at-open", SECURITY_IMPERSONATION,
                                SecurityImpersonation, true, Privilege::Disabled);
    const bool effective = check(L"effective-only", SECURITY_IMPERSONATION | SECURITY_EFFECTIVE_ONLY,
                                 SecurityImpersonation, true, Privilege::Missing);
    const bool identify = check(L"identify", SECURITY_IDENTIFICATION,
                                SecurityIdentification, false, Privilege::Enabled);
    return enabled && disabled && effective && identify ? 0 : 1;
}
