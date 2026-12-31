// Private ICD/UMD handshake. No D3D slot is reserved. The only buffer which
// carries raster state is the one registered on this D3D device at startup.
#pragma once
#include <windows.h>

namespace pntgl {
struct RasterControl {
    UINT last, reserved[3];
};
using SendControl = void (WINAPI*)(void*, const RasterControl*);
using RegisterControl = BOOL (WINAPI*)(SendControl, void*);
}  // namespace pntgl
