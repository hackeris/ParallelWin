#!/usr/bin/env bash
# Builds the opt-in Direct3D 12 test component (driver/d3d12) into build/ohos/d3d12: the HarmonyOS renderer library and the
# Windows d3d12.dll and dxgi.dll, from pinned vkd3d-proton sources (driver/d3d12/vkd3d/sources.json). The normal HAP build never
# runs this script; pass the printed directory as D3D12_LIBS to ohos/build_app.sh or ohos/sign_app.sh to add it. VKD3D_SRC names a
# local checkout with the pinned commits; otherwise the sources are fetched. Needs Meson, Ninja, widl and the HarmonyOS Native SDK.
#   scripts/build_d3d12.sh
set -euo pipefail
cd "$(dirname "$0")/.."
source ohos/environment.sh
export OHOS_NATIVE_SDK

module=$PWD/driver/d3d12
work=$PWD/build/ohos/d3d12-build
out=$PWD/build/ohos/d3d12
mkdir -p "$work" "$out"
exec 9>"$work/build.lock"
flock 9

POCKETNT_SOURCE="$PWD"
if [[ ! -f "$POCKETNT_SOURCE/driver/common/vk_dxgi.hpp" ]]; then
    echo 'driver/common/vk_dxgi.hpp is missing: the tree lacks the DXGI protocol header the D3D12 component needs.' >&2
    exit 2
fi
export POCKETNT_SOURCE
export PYTHONDONTWRITEBYTECODE=1
fetch=()
if [[ -z "${VKD3D_SRC:-}" ]]; then
    fetch+=(--fetch)
fi
python3 "$module/tools/build-host.py" --out "$out" --work "$work" --jobs "${JOBS:-3}" "${fetch[@]}"
python3 "$module/tools/build-guest.py" --out "$out" --work "$work"
printf 'D3D12_LIBS=%s\n' "$out"
