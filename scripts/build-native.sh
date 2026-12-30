#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/environment.sh
scripts/prepare-pocketnt.sh
with_zink=OFF
if [[ -n ${ZINK_LIBS:-} ]]; then with_zink=ON; fi
cmake -S native -B out/native -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$OHOS_NATIVE_SDK/build/cmake/ohos.toolchain.cmake" \
    -DOHOS_ARCH=arm64-v8a -DOHOS_STL=c++_static \
    -DCMAKE_BUILD_TYPE=Release -DWITH_ZINK="$with_zink"
cmake --build out/native --parallel "${JOBS:-$(nproc)}"
