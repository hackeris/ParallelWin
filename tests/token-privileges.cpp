// Test only copies of the calling program's token. Never assign one to a
// process or thread, and leave the original token and its rights untouched.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstddef>

#define CHECK(op) do { \
    if (!(op)) { \
        std::printf("FAILED line=%d error=%lu\n", __LINE__, GetLastError()); \
        return 1; \
    } \
} while (0)

static bool check_privileges(HANDLE token, LUID notify, bool present)
{
    alignas(TOKEN_PRIVILEGES) BYTE data[4096]{};
    DWORD used = 0;
    if (!GetTokenInformation(token, TokenPrivileges, data, sizeof(data), &used)) return false;
    const auto privileges = reinterpret_cast<const TOKEN_PRIVILEGES*>(data);
    const auto count = privileges->PrivilegeCount;
    if (used < offsetof(TOKEN_PRIVILEGES, Privileges) + count * sizeof(LUID_AND_ATTRIBUTES)) return false;
    bool found = false;
    for (DWORD i = 0; i < count; ++i) {
        const auto id = privileges->Privileges[i].Luid;
        if (notify.LowPart == id.LowPart && notify.HighPart == id.HighPart) found = true;
    }
    TOKEN_STATISTICS stats{};
    if (!GetTokenInformation(token, TokenStatistics, &stats, sizeof(stats), &used) ||
        count != stats.PrivilegeCount) return false;
    return found == present;
}

int main()
{
    HANDLE original{}, copy{}, duplicate{}, filtered{}, disabled{};
    LUID notify{};
    CHECK(LookupPrivilegeValueW(nullptr, L"SeChangeNotifyPrivilege", &notify));
    CHECK(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &original));
    CHECK(check_privileges(original, notify, true));
    const DWORD rights = TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ADJUST_PRIVILEGES;
    CHECK(DuplicateTokenEx(original, rights, nullptr, SecurityIdentification, TokenPrimary, &copy));
    TOKEN_PRIVILEGES change{}, previous{};
    change.PrivilegeCount = 1;
    change.Privileges[0] = {notify, SE_PRIVILEGE_REMOVED};
    DWORD used = 0;
    // A short PreviousState buffer must fail before the removal is applied.
    CHECK(!AdjustTokenPrivileges(copy, FALSE, &change, 0, &previous, &used));
    CHECK(GetLastError() == ERROR_INSUFFICIENT_BUFFER && used >= sizeof(DWORD));
    CHECK(check_privileges(copy, notify, true));
    CHECK(AdjustTokenPrivileges(copy, FALSE, &change, sizeof(previous), &previous, &used));
    CHECK(GetLastError() == ERROR_SUCCESS && previous.PrivilegeCount == 0);
    CHECK(check_privileges(copy, notify, false));
    CHECK(DuplicateTokenEx(copy, TOKEN_QUERY, nullptr, SecurityIdentification, TokenPrimary, &duplicate));
    CHECK(check_privileges(duplicate, notify, false));
    CHECK(AdjustTokenPrivileges(copy, FALSE, &change, 0, nullptr, nullptr));
    CHECK(GetLastError() == ERROR_NOT_ALL_ASSIGNED);
    change.Privileges[0].Attributes = 0;
    CHECK(CreateRestrictedToken(original, 0, 0, nullptr, 1, change.Privileges, 0, nullptr, &filtered));
    CHECK(check_privileges(filtered, notify, false));
    // DISABLE_MAX_PRIVILEGE ignores the explicit list and keeps SeChangeNotify.
    CHECK(CreateRestrictedToken(original, DISABLE_MAX_PRIVILEGE, 0, nullptr, 1, change.Privileges,
                                0, nullptr, &disabled));
    CHECK(check_privileges(disabled, notify, true));
    CHECK(check_privileges(original, notify, true));
    CloseHandle(disabled);
    CloseHandle(filtered);
    CloseHandle(duplicate);
    CloseHandle(copy);
    CloseHandle(original);
    std::puts("TOKEN_REMOVALS_OK");
    return 0;
}
