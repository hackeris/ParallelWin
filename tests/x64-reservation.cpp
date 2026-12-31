// Build for x64. Exercise the sparse page map used by large allocators
// after the process loader and a relocatable DLL have chosen addresses.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <cstdio>

int main()
{
    static_assert(sizeof(void*) == 8);
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    auto library = LoadLibraryW(L"version.dll");
    if (!library) return 1;

    constexpr SIZE_T size = SIZE_T{256} << 30;
    const SIZE_T page = info.dwPageSize;
    for (unsigned pass = 0; pass < 2; ++pass) {
        auto* base = static_cast<unsigned char*>(VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_READWRITE));
        if (!base) {
            std::printf("reserve failed %lu\n", GetLastError());
            return 2;
        }
        MEMORY_BASIC_INFORMATION m{};
        if (reinterpret_cast<std::uintptr_t>(base) % info.dwAllocationGranularity ||
            !VirtualQuery(base, &m, sizeof(m)) || m.State != MEM_RESERVE ||
            m.AllocationBase != base || m.RegionSize != size)
            return 3;
        unsigned char* points[] = {base, base + size / 2, base + size - page};
        for (auto* address : points) {
            if (VirtualAlloc(address, page, MEM_COMMIT, PAGE_READWRITE) != address ||
                !VirtualQuery(address, &m, sizeof(m)) || m.State != MEM_COMMIT ||
                m.AllocationBase != base || m.RegionSize != page)
                return 4;
            *address = static_cast<unsigned char>(1 + (address - base) / (size / 4));
        }
        if (*points[0] != 1 || *points[1] != 3 || *points[2] != 4 ||
            !VirtualQuery(base + page, &m, sizeof(m)) || m.State != MEM_RESERVE)
            return 5;
        if (!VirtualFree(base, 0, MEM_RELEASE)) return 6;
    }
    FreeLibrary(library);
    std::puts("X64_RESERVATION_OK");
    return 0;
}
