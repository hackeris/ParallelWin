// Exercise the active Windows target. Do not assume an adapter LUID or
// confuse the source (desktop) ID with the target (display) ID.
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0a00
#endif
#define NTDDI_VERSION NTDDI_WIN11_GA
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <vector>

namespace {
template<class T>
bool query(T& value, const DISPLAYCONFIG_PATH_TARGET_INFO& target, DISPLAYCONFIG_DEVICE_INFO_TYPE type) {
    struct Guarded {
        T data{};
        unsigned guard = 0x78563412;
    } item;
    auto& header = item.data.header;
    header = {type, sizeof(T), target.adapterId, target.id};
    const auto original = header;
    auto status = DisplayConfigGetDeviceInfo(&header);
    if (status || std::memcmp(&header, &original, sizeof(header)) || item.guard != 0x78563412) {
        std::printf("type=%d status=%ld guard=%x\n", int(type), status, item.guard);
        return false;
    }
    value = item.data;
    header.id ^= 0x80000000u;
    if (DisplayConfigGetDeviceInfo(&header) == ERROR_SUCCESS) {
        std::printf("type=%d invalid target accepted\n", int(type));
        return false;
    }
    header = original;
    header.size -= sizeof(UINT32);
    if (DisplayConfigGetDeviceInfo(&header) == ERROR_SUCCESS || item.guard != 0x78563412) {
        std::printf("type=%d short query accepted\n", int(type));
        return false;
    }
    return true;
}
}  // namespace

int main() {
    constexpr UINT32 flags = QDC_ONLY_ACTIVE_PATHS;
    UINT32 paths = 0, modes = 0;
    if (GetDisplayConfigBufferSizes(flags, &paths, &modes) || !paths || !modes) return 1;
    std::vector<DISPLAYCONFIG_PATH_INFO> path(paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> mode(modes);
    if (QueryDisplayConfig(flags, &paths, path.data(), &modes, mode.data(), nullptr) || !paths) return 2;
    for (unsigned i = 0; i < paths; ++i) {
        auto& target = path[i].targetInfo;
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO basic{};
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 color{};
        DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
        static_assert(sizeof(basic) == 32 && sizeof(color) == 36 && sizeof(white) == 24);
        bool ok = query(white, target, DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL);
        ok &= query(color, target, DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2);
        ok &= query(basic, target, DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO);
        std::printf("target %u flags=%x/%x channels=%u/%u mode=%u white=%u\n", i,
                    basic.value, color.value, basic.bitsPerColorChannel, color.bitsPerColorChannel,
                    unsigned(color.activeColorMode), unsigned(white.SDRWhiteLevel));
        if (!ok || basic.value || color.value || basic.colorEncoding != DISPLAYCONFIG_COLOR_ENCODING_RGB ||
            color.colorEncoding != basic.colorEncoding || basic.bitsPerColorChannel != 8 ||
            color.bitsPerColorChannel != basic.bitsPerColorChannel ||
            color.activeColorMode != DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR || white.SDRWhiteLevel != 1000)
            return 3;
    }
    std::puts("DISPLAY_COLOR_OK");
}
