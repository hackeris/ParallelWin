#pragma once

enum GraphicsRequest { RunProbe = 1, CloseProbe, RunRenderer, RunCompatibleRenderer, RunOpenGL, RunRendererInfo, RunVulkan };
enum GraphicsSupport { SoftwareOnly = 0, Direct3D, Direct3DAndZink };

// Owns the application end of the session's private renderer socket.
void serve_graphics_launcher(int socket, bool compatible);
