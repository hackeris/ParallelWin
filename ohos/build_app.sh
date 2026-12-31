#!/usr/bin/env bash
# Builds everything the app ships and assembles the HAP into build/ohos/hap/ParallelWin-<mode>-unsigned.hap: the kernel and
# the host libraries (build_kernel.sh, build_host.sh), the Windows components (scripts/build_driver.sh, scripts/build_shell.sh),
# then hvigor in ohos/app. Needs the HarmonyOS Native SDK and DevEco's command line tools (hvigorw, ohpm), and Zig for the
# Windows components. ZINK_LIBS and D3D12_LIBS add the experimental graphics paths. Signing is sign_app.sh.
#   ohos/build_app.sh [debug|release]     (default: debug)
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-debug}
case "$mode" in
    debug|release) ;;
    *) echo "usage: $0 [debug|release]" >&2; exit 2 ;;
esac
# Puts hvigorw and ohpm in PATH and exports OHOS_NATIVE_SDK for verify_build.py.
source ohos/environment.sh
ohos/build_kernel.sh
ohos/build_host.sh
scripts/build_driver.sh
scripts/build_shell.sh
ohos/stage_runtime.sh ohos/app/entry
mkdir -p build/ohos/hap
# The hvigor project root is ohos/app.
(cd ohos/app && ohpm install --all && hvigorw assembleHap --mode module -p product=default -p buildMode="$mode" --no-daemon)
hap=build/ohos/hap/ParallelWin-$mode-unsigned.hap
cp ohos/app/entry/build/default/outputs/default/entry-default-unsigned.hap "$hap"
python3 ohos/verify_build.py "$hap"
echo "$hap"
