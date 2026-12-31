// Check file security across a rename with an independently opened handle.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <cstdio>
#include <memory>
#include <string>

namespace {
constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
constexpr DWORD access = READ_CONTROL | WRITE_DAC | FILE_READ_ATTRIBUTES;
struct Handle {
    HANDLE value;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    bool valid() const { return value && value != INVALID_HANDLE_VALUE; }
};

struct FileNames {
    std::wstring path, moved;
    bool ownsPath = true, ownsMoved = false;

    ~FileNames() {
        if (ownsPath) DeleteFileW(path.c_str());
        if (ownsMoved) DeleteFileW(moved.c_str());
    }
};

DWORD mark(HANDLE file, PSID owner, PSID marker, DWORD rights)
{
    BYTE storage[256]{};
    auto* acl = reinterpret_cast<PACL>(storage);
    if (!InitializeAcl(acl, sizeof storage, ACL_REVISION) ||
        !AddAccessAllowedAce(acl, ACL_REVISION, FILE_ALL_ACCESS, owner) ||
        !AddAccessAllowedAce(acl, ACL_REVISION, rights, marker)) return GetLastError();
    return SetSecurityInfo(file, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                           nullptr, nullptr, acl, nullptr);
}

DWORD getMark(HANDLE file, PSID marker)
{
    PSECURITY_DESCRIPTOR raw{};
    PACL acl{};
    const auto result = GetSecurityInfo(file, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                        nullptr, nullptr, &acl, nullptr, &raw);
    std::unique_ptr<void, decltype(&LocalFree)> descriptor(raw, LocalFree);
    if (result || !acl) {
        std::printf("Read descriptor error %lu\n", result);
        return 0;
    }
    for (DWORD i = 0; i < acl->AceCount; ++i) {
        void* entry{};
        if (!GetAce(acl, i, &entry)) break;
        const auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(entry);
        if (ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE &&
            EqualSid(const_cast<DWORD*>(&ace->SidStart), marker)) return ace->Mask;
    }
    return 0;
}

int error(const char* step, DWORD code = GetLastError())
{
    std::printf("%s error %lu\n", step, code);
    return 2;
}
}

int main()
{
    wchar_t temp[MAX_PATH]{}, name[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, temp) || !GetTempFileNameW(temp, L"PWA", 0, name)) return error("temp");
    FileNames files{name, std::wstring(name) + L".moved"};
    Handle original{CreateFileW(files.path.c_str(), access, share, nullptr, OPEN_EXISTING, 0, nullptr)};
    if (!original.valid()) return error("original");

    Handle token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value)) return error("process token");
    alignas(TOKEN_USER) BYTE tokenInfo[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    BYTE marker[SECURITY_MAX_SID_SIZE]{};
    DWORD length = sizeof tokenInfo, markerLen = sizeof marker;
    if (!GetTokenInformation(token.value, TokenUser, tokenInfo, sizeof tokenInfo, &length) ||
        !CreateWellKnownSid(WinNullSid, nullptr, marker, &markerLen)) return error("test SID");
    const PSID owner = reinterpret_cast<const TOKEN_USER*>(tokenInfo)->User.Sid;
    if (const auto result = mark(original.value, owner, marker, FILE_READ_ATTRIBUTES)) return error("mark original", result);
    if (getMark(original.value, marker) != FILE_READ_ATTRIBUTES) return error("initial original marker");

    if (!MoveFileExW(files.path.c_str(), files.moved.c_str(), 0)) return error("rename");
    files.ownsPath = false;
    files.ownsMoved = true;
    Handle moved{CreateFileW(files.moved.c_str(), access, share, nullptr, OPEN_EXISTING, 0, nullptr)};
    if (!moved.valid()) return error("open renamed file");
    Handle replacement{CreateFileW(files.path.c_str(), access, share, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr)};
    if (!replacement.valid()) return error("create replacement");
    files.ownsPath = true;
    if (const auto result = mark(replacement.value, owner, marker, FILE_READ_EA)) return error("mark replacement", result);

    const auto oldRead = getMark(original.value, marker);
    const auto movedRead = getMark(moved.value, marker);
    const auto replacementRead = getMark(replacement.value, marker);
    if (const auto result = mark(original.value, owner, marker, FILE_WRITE_ATTRIBUTES)) return error("mark through original handle", result);
    const auto updated = getMark(moved.value, marker);
    const auto unaffected = getMark(replacement.value, marker);
    std::printf("before update original=%lx renamed=%lx replacement=%lx\n", oldRead, movedRead, replacementRead);
    std::printf("after update renamed=%lx replacement=%lx\n", updated, unaffected);
    return oldRead == FILE_READ_ATTRIBUTES && movedRead == FILE_READ_ATTRIBUTES && replacementRead == FILE_READ_EA &&
           updated == FILE_WRITE_ATTRIBUTES && unaffected == FILE_READ_EA ? 0 : 1;
}
