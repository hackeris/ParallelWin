#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cwctype>

namespace {

struct KeySample {
    const wchar_t* path;
    const char* name;
};

bool test_children(FILE* report, const KeySample& sample, LARGE_INTEGER frequency)
{
    LARGE_INTEGER begin, end;
    HKEY key = nullptr;
    QueryPerformanceCounter(&begin);
    const LONG opened = RegOpenKeyExW(HKEY_LOCAL_MACHINE, sample.path, 0, KEY_READ, &key);
    QueryPerformanceCounter(&end);
    if (opened != ERROR_SUCCESS) return false;

    DWORD count = 0, max_name = 0;
    bool ok = RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &count, &max_name, nullptr, nullptr, nullptr,
                              nullptr, nullptr, nullptr) == ERROR_SUCCESS && count >= 3 && max_name < 256;
    wchar_t names[3][256]{};
    for (unsigned i = 0; ok && i < 3; ++i) {
        DWORD index = i == 0 ? 0 : i == 1 ? count / 2 : count - 1;
        DWORD length = 256;
        FILETIME write_time{};
        ok = RegEnumKeyExW(key, index, names[i], &length, nullptr, nullptr, nullptr, &write_time) == ERROR_SUCCESS &&
             length > 0 && length <= max_name;
        if (!ok) break;
        wchar_t folded[256]{};
        for (DWORD j = 0; j < length; ++j) folded[j] = static_cast<wchar_t>(std::towlower(names[i][j]));
        HKEY subkey = nullptr;
        ok = RegOpenKeyExW(key, folded, 0, KEY_READ, &subkey) == ERROR_SUCCESS;
        if (subkey) RegCloseKey(subkey);
    }
    for (unsigned i = 1; ok && i < 3; ++i) {
        ok = CompareStringOrdinal(names[i - 1], -1, names[i], -1, TRUE) == CSTR_LESS_THAN;
    }
    const double elapsed = 1000.0 * (end.QuadPart - begin.QuadPart) / frequency.QuadPart;
    std::fprintf(report, "%s open_ms=%.3f children=%lu %s\n", sample.name, elapsed,
                 static_cast<unsigned long>(count), ok ? "PASS" : "FAIL");
    RegCloseKey(key);
    return ok;
}

} // namespace

int main()
{
    LARGE_INTEGER frequency;
    if (!QueryPerformanceFrequency(&frequency)) return 1;
    FILE* report = std::fopen("C:\\RegistryChildren.txt", "ab");
    if (!report) return 2;
    constexpr KeySample samples[] = {
        {L"SOFTWARE\\Classes\\CLSID", "CLSID"},
        {L"SOFTWARE\\Classes\\Interface", "Interface"},
    };
    bool ok = true;
    for (const auto& sample : samples) {
        if (!test_children(report, sample, frequency)) ok = false;
    }
    std::fclose(report);
    return ok ? 0 : 3;
}
