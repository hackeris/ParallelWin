#pragma once

// One byte over the session socket, followed by the reply, control, ring and log descriptors.
enum class RendererCommand : unsigned char { Direct3D = 1, OpenGL, DeviceInfo, Vulkan };
