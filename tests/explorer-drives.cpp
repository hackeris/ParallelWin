// Times Windows drive queries and Shell enumeration without creating an Explorer window.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <cstdio>

namespace {
LARGE_INTEGER frequency;

LONGLONG stamp()
{
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}

double elapsed(LONGLONG start)
{
    return 1000.0 * (stamp() - start) / frequency.QuadPart;
}

void measure_drives()
{
    const auto start = stamp();
    const DWORD drives = GetLogicalDrives();
    std::printf("DRIVES mask=%08lx duration=%.3f ms\n", drives, elapsed(start));
    for (unsigned i = 0; i < 26; ++i) {
        if (!(drives & (1u << i))) continue;
        const wchar_t root[] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', 0};
        const auto type_start = stamp();
        const UINT type = GetDriveTypeW(root);
        const double type_ms = elapsed(type_start);
        wchar_t filesystem[MAX_PATH]{};
        const auto info_start = stamp();
        const BOOL info = GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, nullptr, filesystem, MAX_PATH);
        const double info_ms = elapsed(info_start);
        ULARGE_INTEGER available{}, total{}, free{};
        const auto space_start = stamp();
        const BOOL space = GetDiskFreeSpaceExW(root, &available, &total, &free);
        std::printf("DRIVE %ls type=%u %.3f ms volume=%d %.3f ms space=%d %.3f ms\n",
                    root, type, type_ms, info, info_ms, space, elapsed(space_start));
    }
}

HRESULT measure_items(IShellFolder* folder, IEnumIDList* list)
{
    const auto all = stamp();
    HRESULT result;
    for (;;) {
        PITEMID_CHILD item = nullptr;
        const auto start = stamp();
        result = list->Next(1, &item, nullptr);
        const double item_ms = elapsed(start);
        if (result != S_OK) break;

        STRRET value{};
        wchar_t name[MAX_PATH]{};
        const auto name_start = stamp();
        HRESULT name_result = folder->GetDisplayNameOf(item, SHGDN_NORMAL, &value);
        if (SUCCEEDED(name_result)) name_result = StrRetToBufW(&value, item, name, MAX_PATH);
        std::printf("COMPUTER item=%ls next=%.3f ms name=%.3f ms hr=%08lx\n",
                    name, item_ms, elapsed(name_start), static_cast<unsigned long>(name_result));
        CoTaskMemFree(item);
    }
    std::printf("COMPUTER enum total=%.3f ms hr=%08lx\n", elapsed(all), static_cast<unsigned long>(result));
    return result;
}

HRESULT measure_computer_folder()
{
    PIDLIST_ABSOLUTE computer = nullptr;
    auto start = stamp();
    HRESULT result = SHGetKnownFolderIDList(FOLDERID_ComputerFolder, 0, nullptr, &computer);
    std::printf("COMPUTER pidl hr=%08lx duration=%.3f ms\n", static_cast<unsigned long>(result), elapsed(start));
    if (FAILED(result)) return result;

    IShellFolder* folder = nullptr;
    start = stamp();
    result = SHBindToObject(nullptr, computer, nullptr, IID_IShellFolder, reinterpret_cast<void**>(&folder));
    std::printf("COMPUTER folder hr=%08lx duration=%.3f ms\n", static_cast<unsigned long>(result), elapsed(start));
    CoTaskMemFree(computer);
    if (FAILED(result)) return result;

    IEnumIDList* list = nullptr;
    start = stamp();
    result = folder->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &list);
    std::printf("COMPUTER begin enum hr=%08lx duration=%.3f ms\n", static_cast<unsigned long>(result), elapsed(start));
    if (list) {
        result = measure_items(folder, list);
        list->Release();
    }
    folder->Release();
    return result;
}
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (!QueryPerformanceFrequency(&frequency)) return 1;
    measure_drives();

    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(com)) {
        std::printf("COMPUTER COM initialization hr=%08lx\n", static_cast<unsigned long>(com));
        return 2;
    }
    const HRESULT result = measure_computer_folder();
    CoUninitialize();
    if (FAILED(result)) return 3;
    std::puts("COMPUTER_PROBE_DONE");
    return 0;
}
