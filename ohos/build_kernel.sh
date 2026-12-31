#!/usr/bin/env bash
# Builds the PocketNT kernel for HarmonyOS into build/ohos/native: pocketnt and pntsetup, standalone programs for the build
# machine's tests, and libhondows_child.so, which the app's native child processes load. A native child can only run code
# from a shared library, so the kernel and the setup program are compiled into it together with their entry points.
# Needs the HarmonyOS Native SDK (HARMONY_HOME, DEVECO_SDK_HOME or OHOS_NATIVE_SDK); ZINK_LIBS and D3D12_LIBS switch on the
# optional graphics paths, as for build_app.sh.
#   ohos/build_kernel.sh
set -euo pipefail
cd "$(dirname "$0")/.."
. ohos/configure.sh
cmake --build "$out" --target pocketnt pntsetup hondows_child --parallel "${JOBS:-$(nproc)}" >"$out/build-kernel.txt" 2>&1 ||
    { grep -A5 "error" "$out/build-kernel.txt" | head -40; exit 1; }
ls -l "$out"/pocketnt "$out"/pntsetup "$out"/libhondows_child.so
