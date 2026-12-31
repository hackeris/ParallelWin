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

bool privilege(HANDLE token, const LUID& luid, bool& enabled)
{
    DWORD bytes = 0;
    GetTokenInformation(token, TokenPrivileges, nullptr, 0, &bytes);
    if (!bytes) return false;
    std::vector<BYTE> buffer(bytes);
    if (!GetTokenInformation(token, TokenPrivileges, buffer.data(), bytes, &bytes)) return false;
    const auto* list = reinterpret_cast<const TOKEN_PRIVILEGES*>(buffer.data());
    for (DWORD i = 0; i < list->PrivilegeCount; ++i) {
        const auto& entry = list->Privileges[i];
        if (entry.Luid.LowPart == luid.LowPart && entry.Luid.HighPart == luid.HighPart) {
            enabled = (entry.Attributes & SE_PRIVILEGE_ENABLED) != 0;
            return true;
        }
    }
    // Effective-only tokens omit privileges that are no longer enabled.
    enabled = false;
    return true;
}

bool adjust(HANDLE token, const LUID& luid, bool enabled)
{
    TOKEN_PRIVILEGES value{1, {{luid, enabled ? SE_PRIVILEGE_ENABLED : 0u}}};
    SetLastError(ERROR_SUCCESS);
    return AdjustTokenPrivileges(token, FALSE, &value, 0, nullptr, nullptr) && GetLastError() == ERROR_SUCCESS;
}

bool send_as(HANDLE client, HANDLE token, const char* data, DWORD size)
{
    if (!SetThreadToken(nullptr, token)) return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(client, data, size, &written, nullptr);
    return RevertToSelf() && ok && written == size;
}

bool read_as(HANDLE server, const LUID& luid, char expected_byte, bool more_data, bool expected_enabled,
             HANDLE change_while_impersonating = nullptr)
{
    char byte = 0;
    DWORD length = 0;
    const BOOL received = ReadFile(server, &byte, 1, &length, nullptr);
    if ((more_data ? received || GetLastError() != ERROR_MORE_DATA : !received) ||
        length != 1 || byte != expected_byte) return false;
    if (!ImpersonateNamedPipeClient(server)) {
        std::printf("message=%c impersonation_error=%lu\n", byte, GetLastError());
        return false;
    }

    Handle token;
    bool enabled = false;
    const bool queried = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token.value) &&
                         privilege(token.value, luid, enabled);
    bool live = true;
    if (change_while_impersonating) {
        bool observed = expected_enabled;
        live = adjust(change_while_impersonating, luid, !expected_enabled) &&
               privilege(token.value, luid, observed) && observed == !expected_enabled;
    }
    const bool reverted = RevertToSelf() != FALSE;
    std::printf("message=%c enabled=%d expected=%d queried=%d live_update=%d\n",
                byte, enabled, expected_enabled, queried, live);
    return queried && reverted && live && enabled == expected_enabled;
}

bool exercise(const wchar_t* label, DWORD mode, DWORD qos)
{
    std::printf("%ls\n", label);
    LUID luid{};
    Handle process, first, second;
    constexpr DWORD rights = TOKEN_QUERY | TOKEN_IMPERSONATE | TOKEN_ADJUST_PRIVILEGES;
    if (!LookupPrivilegeValueW(nullptr, L"SeChangeNotifyPrivilege", &luid) ||
        !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &process.value) ||
        !DuplicateTokenEx(process.value, rights, nullptr, SecurityImpersonation, TokenImpersonation, &first.value) ||
        !DuplicateTokenEx(process.value, rights, nullptr, SecurityImpersonation, TokenImpersonation, &second.value) ||
        !adjust(first.value, luid, false) || !adjust(second.value, luid, true)) return false;
    const auto pipe = L"\\\\.\\pipe\\PWDynContext-" + std::to_wstring(GetCurrentProcessId()) + L"-" + label;
    Handle server{CreateNamedPipeW(pipe.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                  mode | PIPE_WAIT, 1, 4096, 4096, 0, nullptr)};
    if (!server || !SetThreadToken(nullptr, first.value)) return false;
    Handle client{CreateFileW(pipe.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, qos, nullptr)};
    if (!RevertToSelf() || !client) return false;
    if (!ConnectNamedPipe(server.value, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) return false;

    // Both writes are queued before the first token changes. The short
    // reads must continue to use that token until the second write is read.
    if (!send_as(client.value, first.value, "AA", 2) || !send_as(client.value, second.value, "B", 1) ||
        !adjust(first.value, luid, true)) return false;
    const bool message_mode = (mode & PIPE_READMODE_MESSAGE) != 0;
    const bool first_byte = read_as(server.value, luid, 'A', message_mode, true, first.value);
    const bool second_byte = read_as(server.value, luid, 'A', false, false);
    const bool next_write = read_as(server.value, luid, 'B', false, true, second.value);
    return first_byte && second_byte && next_write;
}

}  // namespace

int main()
{
    constexpr DWORD dynamic = SECURITY_SQOS_PRESENT | SECURITY_IMPERSONATION | SECURITY_CONTEXT_TRACKING;
    const bool message = exercise(L"message-dynamic", PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE, dynamic);
    const bool bytes = exercise(L"byte-dynamic", PIPE_TYPE_BYTE | PIPE_READMODE_BYTE, dynamic);
    // This also covers the default CreateFile call of ordinary pipe clients.
    const bool defaults = exercise(L"default", PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE, 0);
    // Close each listener with a connection still waiting for acceptance.
    // Reusing the name must start with a fresh security context.
    const auto name = L"\\\\.\\pipe\\PWDynContext-" + std::to_wstring(GetCurrentProcessId()) + L"-abandoned";
    for (unsigned i = 0; i < 96; ++i) {
        Handle server{CreateNamedPipeW(name.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                      PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE, 1, 4096, 4096, 0, nullptr)};
        Handle client{CreateFileW(name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr)};
        if (!server || !client) return 2;
    }
    const bool reopened = exercise(L"abandoned", PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE, dynamic);
    return message && bytes && defaults && reopened ? 0 : 1;
}
