// Private DXGI packet. The two IDs belong to the queue and image in
// this process's D3D12 daemon. No guest pointers cross into that daemon.
#pragma once
#include "vk_protocol.hpp"

namespace pntvk {
constexpr u32 kDXGIPresent = 0x50573150;
// Used only by win32k and the daemon. A shared target is negotiated before
// submitting any GPU work. The guest still issues the original Present.
constexpr u32 kDXGISharedPresent = 0x50573153;
constexpr u32 kDXGIFrameFd = 0x20000001u;  // exact flags, arg = width << 32 | height
struct DXGIPresent {
    u64 hwnd;
    u32 queue, image, width, height, format, interval;

    bool valid() const {
        return hwnd && queue && image && width && width <= 4096 && height && height <= 4096 &&
               (format == 37 || format == 44) && interval <= 4;
    }
    PresentFrameReq frame() const {
        return {0, 0, 0, hwnd, width, height, format, 0};
    }
};
static_assert(sizeof(DXGIPresent) == 32);

// DXGI_SCALING_NONE extends the guest request only. The kernel consumes
// these fields under the window lock and forwards the original frame to
// the daemon. Its GPU copy always covers the entire unscaled image.
struct DXGIUnscaledPresent {
    DXGIPresent frame;
    u32 background_rgb;  // 0x00RRGGBB, alpha ignored for HWND swap chains
    u32 reserved;
};
static_assert(sizeof(DXGIUnscaledPresent) == 40);
}  // namespace pntvk
