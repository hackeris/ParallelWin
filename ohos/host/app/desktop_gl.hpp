#pragma once

#include "desktop_damage.hpp"

struct NativeWindow;

namespace display::gles {
enum class Result { Ready, Changed, Busy, Failed };
struct Upload {
    uint64_t copied_bytes = 0;
    bool persistent = false;
};

// Calls are synchronous on the XComponent event loop. The render thread
// keeps the EGL binding. It never retains source pixels or callbacks.
Result prepare(NativeWindow* window, int width, int height, const uint8_t* source,
               const pnt_desktop::DamageRegions& updates, uint64_t epoch, bool (*stable)(uint64_t),
               Upload& out);
bool submit(int width, int height);
bool detach();
void release();
}  // namespace display::gles
