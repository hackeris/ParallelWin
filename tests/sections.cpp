#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>

int main(int argc, char** argv)
{
    if (argc != 2) return 1;
    using CreateSection = LONG(NTAPI*)(HANDLE*, ACCESS_MASK, void*, LARGE_INTEGER*, ULONG, ULONG, HANDLE);
    const auto create = reinterpret_cast<CreateSection>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtCreateSection"));
    if (!create) return 2;
    const HANDLE file = CreateFileA(argv[1], GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (file == INVALID_HANDLE_VALUE) return 3;
    HANDLE section = nullptr;
    LARGE_INTEGER size{};
    size.QuadPart = 0x4000;
    constexpr ACCESS_MASK read_section = 0x0004;
    constexpr ACCESS_MASK write_section = 0x0002;
    const auto empty = create(&section, read_section, nullptr, nullptr, PAGE_READONLY, SEC_COMMIT, file);
    if (empty >= 0) CloseHandle(section);
    const auto oversized = create(&section, read_section, nullptr, &size, PAGE_READONLY, SEC_COMMIT, file);
    if (oversized >= 0) CloseHandle(section);
    const auto extended = create(&section, read_section | write_section, nullptr, &size, PAGE_READWRITE, SEC_COMMIT, file);
    if (extended >= 0) CloseHandle(section);
    LARGE_INTEGER actual{};
    const bool valid_size = GetFileSizeEx(file, &actual) && actual.QuadPart == size.QuadPart;
    CloseHandle(file);
    std::printf("section status: empty=%08lx oversized=%08lx extended=%08lx file=%lld\n",
                static_cast<unsigned long>(empty), static_cast<unsigned long>(oversized),
                static_cast<unsigned long>(extended), static_cast<long long>(actual.QuadPart));
    return static_cast<unsigned long>(empty) == 0xc0000156 && static_cast<unsigned long>(oversized) == 0xc0000040 &&
           extended == 0 && valid_size ? 0 : 4;
}
