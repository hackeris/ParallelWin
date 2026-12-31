// An installer can name the Windows directory in its manifest, including
// before the 32-bit loader redirects the request to SysWOW64.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cwchar>
#include <string_view>

// Inspect the effective activation context as well as the loaded file. The
// default DLL search alone can find a system library without a manifest.
static bool redirected(const wchar_t* name, std::wstring_view expected, bool expand)
{
    ACTCTX_SECTION_KEYED_DATA data{};
    data.cbSize = sizeof data;
    if (!FindActCtxSectionStringW(0, nullptr, ACTIVATION_CONTEXT_SECTION_DLL_REDIRECTION, name, &data)) return false;
    struct Redirection {
        ULONG size, flags, bytes, count, offset;
    };
    struct Segment {
        ULONG bytes, offset;
    };
    const auto* redirection = static_cast<const Redirection*>(data.lpData);
    const auto* base = static_cast<const BYTE*>(data.lpSectionBase);
    const auto length = data.ulSectionTotalLength;
    constexpr ULONG pathExpand = 4;
    if (data.ulLength < sizeof(Redirection) || redirection->count != 1 ||
        bool(redirection->flags & pathExpand) != expand || redirection->offset > length ||
        length - redirection->offset < sizeof(Segment)) return false;
    const auto* path = reinterpret_cast<const Segment*>(base + redirection->offset);
    return path->offset <= length && path->bytes <= length - path->offset &&
        path->bytes == expected.size() * sizeof(wchar_t) &&
        !std::wmemcmp(reinterpret_cast<const wchar_t*>(base + path->offset), expected.data(), expected.size());
}

static bool check(const wchar_t* name, const char* entry)
{
    // The redirected module still needs normal search for its dependencies.
    const HMODULE dll = LoadLibraryW(name);
    if (!dll) {
        std::printf("Failed to resolve %ls, error %lu\n", name, GetLastError());
        return false;
    }
    wchar_t path[MAX_PATH]{};
    const auto size = GetModuleFileNameW(dll, path, MAX_PATH);
    constexpr std::wstring_view system = L"C:\\Windows\\System32\\", wow = L"C:\\Windows\\SysWOW64\\";
    const bool ok = size && size < MAX_PATH && GetProcAddress(dll, entry) &&
        (!_wcsnicmp(path, system.data(), system.size()) || !_wcsnicmp(path, wow.data(), wow.size()));
    if (size && size < MAX_PATH) std::printf("%ls\n", path);
    FreeLibrary(dll);
    return ok;
}

int main()
{
    if (!redirected(L"comctl32.dll", L"%SystemRoot%\\system32\\", true)) return 3;
    if (!redirected(L"version.dll", L"C:\\Windows\\System32\\", false)) return 4;
    if (!check(L"comctl32.dll", "InitCommonControlsEx")) return 1;
    if (!check(L"version.dll", "GetFileVersionInfoW")) return 2;
    std::puts("MANIFEST_LOAD_FROM_OK");
}
