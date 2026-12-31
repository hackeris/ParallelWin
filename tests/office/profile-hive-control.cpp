// Isolated Office startup comparison on the Windows test PC.
// Requires the diagnostic profile hive patch and a local administrator.
// The probe creates and removes a uniquely named local account and its own profile.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <lm.h>
#include <objbase.h>
#include <sddl.h>
#include <userenv.h>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>
#include <memory>

namespace {
struct Handle {
    HANDLE fd{};
    ~Handle() { if (fd) CloseHandle(fd); }
};

struct ProfilePrivileges {
    struct State {
        DWORD count{};
        LUID_AND_ATTRIBUTES privileges[2]{};
    };

    HANDLE token;
    State previous;
    bool changed{};

    bool enable() {
        State requested{2};
        if (!LookupPrivilegeValueW(nullptr, L"SeBackupPrivilege", &requested.privileges[0].Luid) ||
            !LookupPrivilegeValueW(nullptr, L"SeRestorePrivilege", &requested.privileges[1].Luid)) return false;
        for (auto& privilege : requested.privileges) privilege.Attributes = SE_PRIVILEGE_ENABLED;
        DWORD bytes{};
        const BOOL adjusted = AdjustTokenPrivileges(token, FALSE, reinterpret_cast<TOKEN_PRIVILEGES*>(&requested),
                                                    sizeof previous, reinterpret_cast<TOKEN_PRIVILEGES*>(&previous), &bytes);
        const DWORD error = GetLastError();
        changed = adjusted && previous.count != 0;
        std::printf("Profile privileges enabled=%d error=%lu\n", adjusted && error == ERROR_SUCCESS, error);
        return adjusted && error == ERROR_SUCCESS;
    }

    ~ProfilePrivileges() {
        if (changed) AdjustTokenPrivileges(token, FALSE, reinterpret_cast<TOKEN_PRIVILEGES*>(&previous), 0, nullptr, nullptr);
    }
};

struct Account {
    wchar_t name[24]{};
    wchar_t password[48]{};
    bool created{};
    ~Account() {
        SecureZeroMemory(password, sizeof password);
        if (!created) return;
        const auto removed = NetUserDel(nullptr, name);
        LPBYTE found{};
        const auto status = NetUserGetInfo(nullptr, name, 0, &found);
        if (found) NetApiBufferFree(found);
        std::printf("account cleanup deletion=%lu lookup=%lu\n", removed, status);
    }
};

std::vector<BYTE> identity(HANDLE token) {
    DWORD length{};
    GetTokenInformation(token, TokenUser, nullptr, 0, &length);
    if (!length || GetLastError() != ERROR_INSUFFICIENT_BUFFER) return {};
    std::vector<BYTE> data(length);
    if (!GetTokenInformation(token, TokenUser, data.data(), length, &length)) return {};
    return data;
}

PSID sid(const std::vector<BYTE>& user) {
    return reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid;
}

bool access_to_user(HANDLE user, PSID owner, PSID allowed) {
    Handle impersonation;
    if (!DuplicateTokenEx(user, TOKEN_QUERY | TOKEN_IMPERSONATE, nullptr, SecurityIdentification,
                          TokenImpersonation, &impersonation.fd)) return false;
    alignas(DWORD) BYTE aclStorage[256]{};
    auto* acl = reinterpret_cast<PACL>(aclStorage);
    SECURITY_DESCRIPTOR sd{};
    if (!InitializeAcl(acl, sizeof aclStorage, ACL_REVISION) ||
        !AddAccessAllowedAce(acl, ACL_REVISION, FILE_READ_DATA, allowed) ||
        !InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorOwner(&sd, owner, FALSE) ||
        !SetSecurityDescriptorGroup(&sd, owner, FALSE) ||
        !SetSecurityDescriptorDacl(&sd, TRUE, acl, FALSE)) return false;
    GENERIC_MAPPING map{FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
    alignas(DWORD) BYTE privilegeStorage[128]{};
    DWORD size = sizeof privilegeStorage, granted{};
    BOOL access{};
    return AccessCheck(&sd, impersonation.fd, FILE_READ_DATA, &map,
                       reinterpret_cast<PPRIVILEGE_SET>(privilegeStorage), &size, &granted, &access) && access;
}

bool start(Account& account) {
    GUID user{}, secret{};
    if (FAILED(CoCreateGuid(&user)) || FAILED(CoCreateGuid(&secret))) return false;
    swprintf(account.name, 24, L"PWTest-%08lx", user.Data1);
    account.password[0] = L'A';
    if (!StringFromGUID2(secret, account.password + 1, 47)) return false;
    SecureZeroMemory(&secret, sizeof secret);

    USER_INFO_1 userInfo{};
    userInfo.usri1_name = account.name;
    userInfo.usri1_password = account.password;
    userInfo.usri1_priv = USER_PRIV_USER;
    userInfo.usri1_flags = UF_SCRIPT;
    DWORD field{};
    const auto status = NetUserAdd(nullptr, 1, reinterpret_cast<LPBYTE>(&userInfo), &field);
    std::printf("NetUserAdd status=%lu field=%lu\n", status, field);
    if (status == NERR_Success) std::printf("test account=%ls\n", account.name);
    return account.created = status == NERR_Success;
}

bool make_marker(HKEY profile, const wchar_t* name) {
    HKEY key{};
    if (RegCreateKeyExW(profile, L"Software\\ParallelWinOfficeControl", 0, nullptr, 0, KEY_SET_VALUE,
                        nullptr, &key, nullptr)) return false;
    const DWORD bytes = static_cast<DWORD>((std::wcslen(name) + 1) * sizeof *name);
    const auto status = RegSetValueExW(key, L"User", 0, REG_SZ, reinterpret_cast<const BYTE*>(name), bytes);
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

bool read_marker(const wchar_t* name) {
    wchar_t stored[64]{};
    DWORD bytes = sizeof stored;
    const auto status = RegGetValueW(HKEY_CURRENT_USER, L"Software\\ParallelWinOfficeControl", L"User",
                                     RRF_RT_REG_SZ, nullptr, stored, &bytes);
    return !status && !_wcsicmp(stored, name);
}

bool launch(HANDLE user, const wchar_t* image, std::wstring args, DWORD& exitCode) {
    LPVOID environment{};
    if (!CreateEnvironmentBlock(&environment, user, FALSE)) {
        std::printf("CreateEnvironmentBlock error=%lu\n", GetLastError());
        return false;
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION child{};
    const BOOL started = CreateProcessAsUserW(user, image, args.data(), nullptr, nullptr, FALSE,
                                               CREATE_UNICODE_ENVIRONMENT, environment, nullptr, &startup, &child);
    const DWORD error = started ? 0 : GetLastError();
    DestroyEnvironmentBlock(environment);
    std::printf("CreateProcessAsUserW status=%lu\n", error);
    if (!started) return false;
    Handle process{child.hProcess}, thread{child.hThread};
    Handle token;
    const auto expected = identity(user);
    if (!OpenProcessToken(process.fd, TOKEN_QUERY, &token.fd)) {
        std::printf("Open child token error=%lu\n", GetLastError());
        return false;
    }
    const auto actual = identity(token.fd);
    const bool matches = !expected.empty() && !actual.empty() && EqualSid(sid(expected), sid(actual));
    std::printf("Launched process pid=%lu matching_user=%d\n", child.dwProcessId, matches);
    if (WaitForSingleObject(process.fd, 150000) != WAIT_OBJECT_0) {
        std::puts("Test application still running at timeout");
        return false;
    }
    return matches && GetExitCodeProcess(process.fd, &exitCode);
}

bool verify_child(HANDLE user, HKEY profile, const wchar_t* name) {
    wchar_t self[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, self, MAX_PATH) || !make_marker(profile, name)) return false;
    DWORD code{};
    const bool launched = launch(user, self, std::wstring(L"\"") + self + L"\" --verify " + name, code);
    std::printf("Child new HKCU status=%lu\n", code);
    if (!launched || code) return false;
    return true;
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 3 && !wcscmp(argv[1], L"--verify")) return read_marker(argv[2]) ? 0 : 11;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Account account;
    if (!start(account)) return 1;

    Handle user;
    if (!LogonUserW(account.name, L".", account.password, LOGON32_LOGON_INTERACTIVE,
                    LOGON32_PROVIDER_DEFAULT, &user.fd)) {
        std::printf("LogonUserW error=%lu\n", GetLastError());
        return 2;
    }
    Handle primary;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES, &primary.fd)) return 3;
    const auto current = identity(primary.fd);
    const auto alternate = identity(user.fd);
    LPBYTE raw{};
    const DWORD infoStatus = NetUserGetInfo(nullptr, account.name, 4, &raw);
    const auto* info = reinterpret_cast<USER_INFO_4*>(raw);
    const bool different = !current.empty() && !alternate.empty() && !EqualSid(sid(current), sid(alternate));
    const bool matches = !infoStatus && info && info->usri4_user_sid && !alternate.empty() &&
                                                   EqualSid(info->usri4_user_sid, sid(alternate));
    std::printf("TokenUser current=%d new=%d lookup=%lu distinct=%d matches_account=%d\n",
                !current.empty(), !alternate.empty(), infoStatus, different, matches);
    if (raw) NetApiBufferFree(raw);
    if (!different || !matches) return 3;
    const bool self = access_to_user(user.fd, sid(current), sid(alternate));
    const bool unrelated = access_to_user(primary.fd, sid(current), sid(alternate));
    std::printf("AccessCheck new=%d current=%d\n", self, unrelated);
    if (!self || unrelated) return 9;

    ProfilePrivileges privileges{primary.fd};
    if (!privileges.enable()) return 10;

    PROFILEINFOW profile{};
    profile.dwSize = sizeof profile;
    profile.dwFlags = PI_NOUI;
    profile.lpUserName = account.name;
    wchar_t* rawSid{};
    if (!ConvertSidToStringSidW(sid(alternate), &rawSid)) return 7;
    std::unique_ptr<wchar_t, decltype(&LocalFree)> stringSid(rawSid, LocalFree);

    wchar_t folder[MAX_PATH]{};
    DWORD length = MAX_PATH;
    const BOOL loadedByService = LoadUserProfileW(user.fd, &profile);
    HKEY registry{};
    bool hasFolder = false;
    if (loadedByService) {
        registry = static_cast<HKEY>(profile.hProfile);
        hasFolder = GetUserProfileDirectoryW(user.fd, folder, &length);
    } else {
        std::printf("LoadUserProfileW error=%lu\n", GetLastError());
        const HRESULT created = CreateProfile(stringSid.get(), account.name, folder, MAX_PATH);
        std::printf("CreateProfile status=%08lx\n", static_cast<unsigned long>(created));
        hasFolder = SUCCEEDED(created) || GetUserProfileDirectoryW(user.fd, folder, &length);
        const auto leaf = hasFolder ? wcsrchr(folder, L'\\') : nullptr;
        if (!leaf || _wcsicmp(account.name, leaf + 1)) return 4;
        std::wstring hive(folder);
        hive += L"\\NTUSER.DAT";
        const LONG mounted = RegLoadKeyW(HKEY_USERS, stringSid.get(), hive.c_str());
        std::printf("RegLoadKeyW status=%ld\n", mounted);
        if (mounted) {
            DeleteProfileW(stringSid.get(), folder, nullptr);
            return 4;
        }
        const LONG opened = RegOpenKeyExW(HKEY_USERS, stringSid.get(), 0, KEY_ALL_ACCESS, &registry);
        if (opened) {
            std::printf("RegOpenKeyExW status=%ld\n", opened);
            RegUnLoadKeyW(HKEY_USERS, stringSid.get());
            DeleteProfileW(stringSid.get(), folder, nullptr);
            return 4;
        }
    }
    const auto basename = wcsrchr(folder, L'\\');
    const bool separate = hasFolder && basename && !_wcsicmp(account.name, basename + 1);
    std::printf("Profile hive loaded by_service=%d separate_directory=%d\n", loadedByService, separate);

    HKEY classes{};
    const std::wstring classesPath = std::wstring(stringSid.get()) + L"_Classes";
    const LONG classStatus = RegOpenKeyExW(HKEY_USERS, classesPath.c_str(), 0, KEY_READ, &classes);
    std::printf("Independent classes hive status=%ld\n", classStatus);
    if (classes) RegCloseKey(classes);

    bool usable = false;
    if (separate && !classStatus) usable = verify_child(user.fd, registry, account.name);
    const wchar_t* executable = nullptr;
    if (argc == 2) {
        if (!wcscmp(argv[1], L"--powerpoint")) executable = L"POWERPNT.EXE";
        if (!wcscmp(argv[1], L"--word")) executable = L"WINWORD.EXE";
        if (!wcscmp(argv[1], L"--excel")) executable = L"EXCEL.EXE";
    }
    if (usable && executable) {
        wchar_t image[MAX_PATH]{};
        std::wstring path = L"%ProgramFiles%\\Microsoft Office\\root\\Office16\\";
        path += executable;
        const DWORD expanded = ExpandEnvironmentStringsW(path.c_str(), image, MAX_PATH);
        DWORD code{};
        usable = expanded && expanded <= MAX_PATH && launch(user.fd, image, std::wstring(L"\"") + image + L"\"", code);
        std::printf("%ls exit status=%lu observed=%d\n", executable, code, usable);
    }

    if (loadedByService) {
        if (!UnloadUserProfile(user.fd, profile.hProfile)) {
            std::printf("UnloadUserProfile error=%lu\n", GetLastError());
            return 5;
        }
    } else {
        RegCloseKey(registry);
        const auto code = RegUnLoadKeyW(HKEY_USERS, stringSid.get());
        std::printf("RegUnLoadKeyW status=%ld\n", code);
        if (code) return 5;
    }
    if (!separate) return 6;
    const BOOL removed = DeleteProfileW(stringSid.get(), folder, nullptr);
    const auto error = removed ? 0 : GetLastError();
    std::printf("DeleteProfileW status=%lu\n", error);
    if (!removed) return 8;
    return usable ? 0 : 12;
}
