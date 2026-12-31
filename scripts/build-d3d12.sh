#!/usr/bin/env bash
# Build an opt-in D3D12 test package. The normal HAP build never runs this script.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/environment.sh
export OHOS_NATIVE_SDK

module=$PWD/driver/d3d12
work=$PWD/out/d3d12-build
out=$PWD/out/d3d12
mkdir -p "$work" "$out"
exec 9>"$work/build.lock"
flock 9

POCKETNT_SOURCE="$PWD"
if [[ ! -f "$POCKETNT_SOURCE/driver/common/vk_dxgi.hpp" ]]; then
    echo '树内 driver/common 缺少平行窗 D3D12 的 DXGI 协议头文件。' >&2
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
