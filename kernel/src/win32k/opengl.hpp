#pragma once

#include "../../../driver/common/opengl_bridge.hpp"
#include "../nt.hpp"

namespace pn::win32k {
NTSTATUS opengl_escape(u64 packet, u32 size);
}
