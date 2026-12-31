#!/usr/bin/env bash
# Builds what runs on the HarmonyOS side of the app's own process and of the renderer processes into build/ohos/native:
# libhondows.so (the display, sound, input and the launcher of the renderer processes), libhondows_renderer.so (the host half
# of the Direct3D driver, driver/gpu) and libhondows_vulkan.so (the host half of the Vulkan driver, driver/vulkan). Each
# renderer runs in a native child process of its own.
#   ohos/build_host.sh
set -euo pipefail
cd "$(dirname "$0")/.."
. ohos/configure.sh
cmake --build "$out" --target hondows hondows_renderer hondows_vulkan --parallel "${JOBS:-$(nproc)}" >"$out/build-host.txt" 2>&1 ||
    { grep -A5 "error" "$out/build-host.txt" | head -40; exit 1; }
ls -l "$out"/libhondows.so "$out"/libhondows_renderer.so "$out"/libhondows_vulkan.so
