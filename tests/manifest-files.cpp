#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#ifdef BUILD_COMPONENT
extern "C" __declspec(dllexport) int probe_value() { return 42; }
#else
#include <cstdio>

// The manifest declares only one of two DLLs next to the EXE. A restricted
// search must still resolve that file, without adding the directory to PATH.
int main()
{
    if (!std::freopen("C:\\ManifestFilesProbe.txt", "w", stdout)) return 2;
    const HMODULE declared = LoadLibraryExW(L"ProbeComponent.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!declared) {
        std::printf("Declared component failed to load: %lu\n", GetLastError());
        return 3;
    }
    const auto value = reinterpret_cast<int (*)()>(GetProcAddress(declared, "probe_value"));
    if (!value || value() != 42) return 4;
    FreeLibrary(declared);
    if (LoadLibraryExW(L"OtherComponent.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) return 5;
    std::puts("MANIFEST_FILES_OK");
    return 0;
}
#endif
