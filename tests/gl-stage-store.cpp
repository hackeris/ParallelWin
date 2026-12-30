// Build with -Iout/pocketnt-source/driver/glicd -lbcrypt -ld3dcompiler_47.
// Run the executable twice, once without arguments and once with --shared.
// Both runs use fresh temporary folders and never access a live stage cache.
#include "gl.hpp"

#include <bcrypt.h>
#include <d3dcompiler.h>
#include <shlobj.h>
#include <cstdio>
#include <cstring>
#include <cwchar>

static std::wstring folder;
static bool shared;

// Substitute only the locations. Keep real hashing, file sharing and driver
// code. Model a different volume by changing the reported system drive, so a
// regression still cannot direct the test to a real shared folder.
static HRESULT WINAPI test_folder(HWND, int id, HANDLE, DWORD, WCHAR* out) {
    if ((id & 0xff) != CSIDL_LOCAL_APPDATA) return E_INVALIDARG;
    return wcscpy_s(out, MAX_PATH, folder.c_str()) ? E_FAIL : S_OK;
}
static UINT WINAPI test_windows(WCHAR* out, UINT size) {
    const UINT n = GetWindowsDirectoryW(out, size);
    if (shared && n >= 3 && n < size) out[0] = folder[0] == L'C' ? L'D' : L'C';
    return n;
}
#define SHGetFolderPathW test_folder
#define GetWindowsDirectoryW test_windows
#include "stage_store.hpp"
#undef GetWindowsDirectoryW
#undef SHGetFolderPathW

using gl::Com;
using gl::StageStore;

static unsigned checks;
#define CHECK(test) do { ++checks; if (!(test)) { \
    std::printf("failed line %d %s (last error %lu)\n", __LINE__, #test, GetLastError()); return false; \
} } while (0)

static DWORD length(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    return GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) ?
        info.nFileSizeLow : INVALID_FILE_SIZE;
}

static bool resize_file(const std::wstring& path, DWORD bytes) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const bool ok = SetFilePointer(h, bytes, nullptr, FILE_BEGIN) == bytes && SetEndOfFile(h);
    CloseHandle(h);
    return ok;
}

static bool damage_payload(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE | GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BYTE b{};
    DWORD n{};
    bool ok = SetFilePointer(h, -1, nullptr, FILE_END) != INVALID_SET_FILE_POINTER &&
              ReadFile(h, &b, 1, &n, nullptr) && n == 1;
    b ^= 1;
    ok = ok && SetFilePointer(h, -1, nullptr, FILE_END) != INVALID_SET_FILE_POINTER &&
         WriteFile(h, &b, 1, &n, nullptr) && n == 1;
    CloseHandle(h);
    return ok;
}

static bool exercise(const std::wstring& dir) {
    // LOCALAPPDATA is process-controlled. It must not select the cache folder.
    CHECK(SetEnvironmentVariableW(L"LOCALAPPDATA", (folder + L"\\redirected").c_str()));
    const std::string source = "float4 paint():SV_Target{return float4(0.2,0.6,0.8,1);}";
    Com<ID3DBlob> blob;
    CHECK(SUCCEEDED(D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr,
        "paint", "ps_5_0", 0, 0, blob.put(), nullptr)));
    const auto fresh = [&]() { return StageStore(source, "paint", "ps_5_0", 0, 0); };
    const auto hit = [&]() {
        auto found = fresh().load();
        return found && found->GetBufferSize() == blob->GetBufferSize() &&
            !std::memcmp(found->GetBufferPointer(), blob->GetBufferPointer(), blob->GetBufferSize());
    };

    CHECK(!fresh().load());
    fresh().save(blob.get());
    CHECK(GetFileAttributesW((folder + L"\\redirected\\PntGLCache").c_str()) == INVALID_FILE_ATTRIBUTES);
    if (shared) {
        CHECK(!fresh().load());
        CHECK(GetFileAttributesW(dir.c_str()) == INVALID_FILE_ATTRIBUTES);
        return true;
    }

    CHECK(hit());
    CHECK(!StageStore(source + " ", "paint", "ps_5_0", 0, 0).load());
    CHECK(!StageStore(source, "other", "ps_5_0", 0, 0).load());
    CHECK(!StageStore(source, "paint", "ps_4_0", 0, 0).load());
    CHECK(!StageStore(source, "paint", "ps_5_0", 1, 0).load());
    CHECK(!StageStore(source, "paint", "ps_5_0", 0, 1).load());

    WIN32_FIND_DATAW item{};
    HANDLE list = FindFirstFileW((dir + L"\\*.bin").c_str(), &item);
    CHECK(list != INVALID_HANDLE_VALUE);
    const auto file = dir + L"\\" + item.cFileName;
    FindClose(list);
    const DWORD size = length(file);
    CHECK(size > blob->GetBufferSize() && size < 65536);

    CHECK(resize_file(file, 10));
    auto truncated = fresh();
    CHECK(!truncated.load());
    truncated.save(blob.get());
    CHECK(length(file) == size && hit());
    CHECK(damage_payload(file));
    auto corrupt = fresh();
    CHECK(!corrupt.load());
    corrupt.save(blob.get());
    CHECK(length(file) == size && hit());

    HANDLE busy = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(busy != INVALID_HANDLE_VALUE);
    const bool miss = !fresh().load();
    fresh().save(blob.get());
    CloseHandle(busy);
    CHECK(miss && length(file) == size && hit());

    const auto alias = folder + L"\\alias.tmp";
    CHECK(CreateHardLinkW(alias.c_str(), file.c_str(), nullptr));
    CHECK(!fresh().load());
    fresh().save(blob.get());
    CHECK(length(alias) == size && length(file) == size);
    CHECK(DeleteFileW(alias.c_str()) && hit());

    Com<ID3DBlob> large;
    CHECK(SUCCEEDED(D3DCreateBlob(65536, large.put())));
    fresh().save(large.get());
    CHECK(length(file) == size && hit());
    CHECK(resize_file(file, 65536));
    fresh().save(blob.get());
    CHECK(length(file) == size && hit());
    CHECK(resize_file(file, 65537));
    CHECK(!fresh().load());
    fresh().save(blob.get());
    CHECK(length(file) == 65537);
    return true;
}

static void clean(const std::wstring& dir) {
    WIN32_FIND_DATAW item{};
    HANDLE files = FindFirstFileW((dir + L"\\*.bin").c_str(), &item);
    if (files != INVALID_HANDLE_VALUE) {
        do { DeleteFileW((dir + L"\\" + item.cFileName).c_str()); }
        while (FindNextFileW(files, &item));
        FindClose(files);
    }
    RemoveDirectoryW(dir.c_str());
}

int main(int argc, char** argv) {
    shared = argc == 2 && !std::strcmp(argv[1], "--shared");
    if (argc != 1 && !shared) return 2;
    WCHAR temp[MAX_PATH]{}, windows[MAX_PATH]{};
    const UINT n = GetTempPathW(MAX_PATH, temp), m = GetWindowsDirectoryW(windows, MAX_PATH);
    if (n < 3 || n >= MAX_PATH - 72 || m < 3 || m >= MAX_PATH ||
        std::wcsncmp(temp, windows, 3)) return 3;
    folder = std::wstring(temp) + L"GLStages-" + std::to_wstring(GetCurrentProcessId()) +
             L"-" + std::to_wstring(GetTickCount64());
    if (!CreateDirectoryW(folder.c_str(), nullptr)) return 4;
    const auto redirected = folder + L"\\redirected";
    const auto dir = folder + L"\\PntGLCache";
    bool ok = CreateDirectoryW(redirected.c_str(), nullptr) && exercise(dir);
    DeleteFileW((folder + L"\\alias.tmp").c_str());
    clean(dir);
    clean(redirected + L"\\PntGLCache");
    RemoveDirectoryW(redirected.c_str());
    if (!RemoveDirectoryW(folder.c_str())) ok = false;
    std::printf("shared=%d checks=%u\n", shared, checks);
    std::puts(ok ? "GL_STAGE_STORE_OK" : "GL_STAGE_STORE_FAIL");
    return ok ? 0 : 1;
}
