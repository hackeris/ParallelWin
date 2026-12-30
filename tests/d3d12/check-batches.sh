#!/usr/bin/env bash
# Linux Vulkan regression. To build the native library first, from the repository root run
# python3 graphics/d3d12/tools/build-host.py --native --fetch --work out/d3d12-build --out out/d3d12
# For offline builds set VKD3D_SRC to the pinned checkout and omit --fetch.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
work=${D3D12_WORK:-"$root/out/d3d12-build"}
libs=${D3D12_LIBS:-"$root/out/d3d12"}/native
if [[ ! -f "$libs/libpw_d3d12_host.so" || ! -s "$work/vkd3d-source" ]]; then
    echo "Build the Linux library with build-host.py --native before running this check." >&2
    exit 2
fi
src=$(<"$work/vkd3d-source")
"${CC:-cc}" -std=gnu11 -O2 -Wall -Wextra -Werror -I"$root/graphics/d3d12" \
    "$root/tests/d3d12/index-cache.c" -o "$work/index-cache"
"$work/index-cache"
"${CC:-cc}" -std=gnu11 -O2 -Wall -Wextra -Werror \
    -I"$root/graphics/d3d12" -I"$src/subprojects/Vulkan-Headers/include" \
    "$root/tests/d3d12/budget.c" -o "$work/budget"
"$work/budget"
"${CC:-cc}" -std=gnu11 -O2 -Wall -Wextra -Werror \
    -I"$root/graphics/d3d12" -I"$src/subprojects/Vulkan-Headers/include" \
    "$root/tests/d3d12/wire-batches.c" -L"$libs" -lpw_d3d12_host -l:libvulkan.so.1 \
    -o "$work/wire-batches"
export LD_LIBRARY_PATH="$libs${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
# Both paths must accept the same packets and reject the same invalid ones.
for disabled in '' 'VK_EXT_robustness2,VK_KHR_copy_commands2'; do
    VKD3D_DISABLE_EXTENSIONS="$disabled" timeout 30s "$work/wire-batches"
    VKD3D_DISABLE_EXTENSIONS="$disabled" timeout 30s "$work/wire-batches" --base
    VKD3D_DISABLE_EXTENSIONS="$disabled" timeout 30s "$work/wire-batches" --legacy
done
