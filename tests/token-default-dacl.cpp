// Change the default DACL only on private token copies.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <vector>

namespace {
struct Handle {
    HANDLE value = nullptr;
    ~Handle() { if (value) CloseHandle(value); }
};

bool readAcl(HANDLE token, std::vector<BYTE>& acl)
{
    DWORD size = 0;
    if (GetTokenInformation(token, TokenDefaultDacl, nullptr, 0, &size) ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER || size < sizeof(TOKEN_DEFAULT_DACL)) return false;
    std::vector<BYTE> buffer(size);
    if (!GetTokenInformation(token, TokenDefaultDacl, buffer.data(), size, &size)) return false;
    const auto* list = reinterpret_cast<const TOKEN_DEFAULT_DACL*>(buffer.data())->DefaultDacl;
    acl.clear();
    if (list) {
        const auto* bytes = reinterpret_cast<const BYTE*>(list);
        acl.assign(bytes, bytes + list->AclSize);
    }
    return true;
}

bool hasAcl(HANDLE token, const std::vector<BYTE>& expected)
{
    std::vector<BYTE> current;
    return readAcl(token, current) && current == expected;
}

int failed(const char* step)
{
    std::printf("TOKEN_DEFAULT_DACL failed at %s, error=%lu\n", step, GetLastError());
    return 1;
}
}

int main()
{
    Handle process;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &process.value))
        return failed("open original token");

    std::vector<BYTE> original;
    if (!readAcl(process.value, original)) return failed("read original token");
    constexpr DWORD copyAccess = TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ADJUST_DEFAULT;
    Handle copy;
    if (!DuplicateTokenEx(process.value, copyAccess, nullptr, SecurityImpersonation, TokenPrimary, &copy.value))
        return failed("duplicate original token");

    alignas(SID) BYTE sid[SECURITY_MAX_SID_SIZE]{};
    DWORD sidSize = sizeof sid;
    if (!CreateWellKnownSid(WinNullSid, nullptr, sid, &sidSize)) return failed("make private marker SID");
    const DWORD aclSize = sizeof(ACL) + FIELD_OFFSET(ACCESS_ALLOWED_ACE, SidStart) + sidSize;
    std::vector<BYTE> expected(aclSize);
    auto* list = reinterpret_cast<PACL>(expected.data());
    if (!InitializeAcl(list, aclSize, ACL_REVISION) ||
        !AddAccessAllowedAce(list, ACL_REVISION, READ_CONTROL, sid)) return failed("make test ACL");
    TOKEN_DEFAULT_DACL request{list};

    Handle queryOnly;
    if (!DuplicateTokenEx(copy.value, TOKEN_QUERY, nullptr, SecurityImpersonation, TokenPrimary, &queryOnly.value) ||
        SetTokenInformation(queryOnly.value, TokenDefaultDacl, &request, sizeof request) ||
        GetLastError() != ERROR_ACCESS_DENIED) return failed("deny update through query-only handle");

    if (!SetTokenInformation(copy.value, TokenDefaultDacl, &request, sizeof request) ||
        !hasAcl(copy.value, expected) || !hasAcl(process.value, original))
        return failed("set private ACL");
    Handle duplicate;
    if (!DuplicateTokenEx(copy.value, TOKEN_QUERY, nullptr, SecurityImpersonation, TokenPrimary, &duplicate.value) ||
        !hasAcl(duplicate.value, expected)) return failed("read duplicated ACL");

    LUID_AND_ATTRIBUTES removed{};
    if (!LookupPrivilegeValueW(nullptr, L"SeChangeNotifyPrivilege", &removed.Luid)) return failed("find privilege");
    Handle restricted;
    if (!CreateRestrictedToken(copy.value, 0, 0, nullptr, 1, &removed, 0, nullptr, &restricted.value) ||
        !hasAcl(restricted.value, expected)) return failed("preserve ACL on restricted copy");

    request.DefaultDacl = nullptr;
    if (!SetTokenInformation(copy.value, TokenDefaultDacl, &request, sizeof request) ||
        !hasAcl(copy.value, {}) || !hasAcl(duplicate.value, expected) ||
        !hasAcl(restricted.value, expected) || !hasAcl(process.value, original))
        return failed("clear ACL only on the modified copy");
    std::puts("TOKEN_DEFAULT_DACL_OK");
    return 0;
}
