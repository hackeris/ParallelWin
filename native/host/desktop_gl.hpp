#pragma once

#include "desktop_damage.hpp"

struct NativeWindow;

namespace display::gles {
enum class Result { Ready, Changed, Failed };

// Only the XComponent event loop owns the surface. Neither the input pointer
// nor a current EGL binding is retained between preparation and presentation.
Result prepare(NativeWindow* window, int width, int height, const uint8_t* source,
               const pnt_desktop::DamageRegions& updates, uint64_t epoch, bool (*stable)(uint64_t),
               uint64_t& copied_bytes);
bool submit(int width, int height);
bool detach();
void release();
}  // namespace display::gles
