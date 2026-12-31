#!/usr/bin/env bash
# Puts what the app ships into the entry module: the native libraries from build/ohos/native, the Windows components from
# build/guest, PocketNT's notices and the Windows Vulkan ICD manifest. Everything goes under the module's libs/ and
# resources/rawfile/, which are generated here and never committed. With D3D12_LIBS or ZINK_LIBS the experimental
# Direct3D 12 host and the Zink libraries are added; without them, anything a previous experimental build left is removed.
#   ohos/stage_runtime.sh ohos/app/entry
set -euo pipefail
cd "$(dirname "$0")/.."

entry=${1:?Specify the entry module directory}
libs="$entry/libs/arm64-v8a"
raw="$entry/src/main/resources/rawfile"
mkdir -p "$libs" "$raw" "$raw/pocketnt-licenses"
cp {LICENSE,ADDITIONAL-TERMS.md} "$raw/pocketnt-licenses/"
cp build/ohos/native/{libhondows,libhondows_child,libhondows_renderer,libhondows_vulkan}.so "$libs/"
cp build/guest/pntshell.exe "$raw/"
cp build/guest/{pntaudio,pntd3d,pntgl,pntsxs,pntui,pntvk}{,64,32}.dll "$raw/"
# Windows looks for the manifest under this name (driver/vulkan's registry entries).
cp driver/vulkan/pntvk.json "$raw/parallelwin-vulkan.json"
# Only the test host and its notices belong in an opt-in HAP. Applications
# select the experimental DLLs in their own directory on the Windows side.
if [[ -d "$raw/d3d12-licenses" ]]; then
    python3 -c "import shutil,sys; shutil.rmtree(sys.argv[1])" "$raw/d3d12-licenses"
fi
if [[ -n ${D3D12_LIBS:-} ]]; then
    cp -R "$D3D12_LIBS/licenses" "$raw/d3d12-licenses"
    cp "$D3D12_LIBS/arm64-v8a/libpw_d3d12_host.so" "$libs/"
else
    rm -f "$libs/libpw_d3d12_host.so"
fi
# Unsigned builds reuse the entry module. Never let a previous experimental
# build silently override the Windows ICD in a subsequent default build.
if [[ -d "$raw/zink-licenses" ]]; then
    python3 -c "import shutil,sys; shutil.rmtree(sys.argv[1])" "$raw/zink-licenses"
    rm -f "$libs"/{libEGL_hondows.so,libgallium-25.0.1.so,libc++_shared.so}
fi
if [[ -n ${ZINK_LIBS:-} ]]; then
    cp -R "$ZINK_LIBS/licenses" "$raw/zink-licenses"
    cp "$ZINK_LIBS"/{libEGL_hondows.so,libgallium-25.0.1.so,libc++_shared.so} "$libs/"
    cp build/guest/wgl/opengl32.dll "$raw/opengl-arm64.dll"
    cp build/guest/wgl64/opengl32.dll "$raw/opengl-x64.dll"
    cp build/guest/wgl32/opengl32.dll "$raw/opengl-x86.dll"
else
    rm -f "$raw"/opengl-{arm64,x64,x86}.dll
fi
