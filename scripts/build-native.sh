#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/environment.sh
scripts/prepare-pocketnt.sh
with_zink=OFF
if [[ -n ${ZINK_LIBS:-} ]]; then with_zink=ON; fi
with_d3d12=OFF
if [[ -n ${D3D12_LIBS:-} ]]; then
    if [[ ! -s "$D3D12_LIBS/arm64-v8a/libpw_d3d12_host.so" || ! -s "$D3D12_LIBS/licenses/sources.json" ]]; then
        echo "D3D12_LIBS must point to the output directory of scripts/build-d3d12.sh" >&2
        exit 2
    fi
    with_d3d12=ON
fi
cmake -S native -B out/native -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$OHOS_NATIVE_SDK/build/cmake/ohos.toolchain.cmake" \
    -DOHOS_ARCH=arm64-v8a -DOHOS_STL=c++_static \
    -DCMAKE_BUILD_TYPE=Release -DWITH_ZINK="$with_zink" -DWITH_D3D12_TEST="$with_d3d12"
cmake --build out/native --parallel "${JOBS:-$(nproc)}"
