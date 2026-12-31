# Configures build/ohos/native with the HarmonyOS toolchain. Sourced by build_kernel.sh and build_host.sh after they
# have changed to the repository root; leaves `out` set to that build directory. ZINK_LIBS and D3D12_LIBS switch on the
# optional graphics paths in CMakeLists.txt, as build_app.sh does for the HAP.
source ohos/environment.sh
out=$PWD/build/ohos/native
mkdir -p "$out"
with_zink=OFF
if [[ -n ${ZINK_LIBS:-} ]]; then with_zink=ON; fi
with_d3d12=OFF
if [[ -n ${D3D12_LIBS:-} ]]; then
    if [[ ! -s "$D3D12_LIBS/arm64-v8a/libpw_d3d12_host.so" || ! -s "$D3D12_LIBS/licenses/sources.json" ]]; then
        echo "D3D12_LIBS must be the output directory of scripts/build_d3d12.sh" >&2
        exit 2
    fi
    with_d3d12=ON
fi
cmake -S ohos -B "$out" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$OHOS_NATIVE_SDK/build/cmake/ohos.toolchain.cmake" \
    -DOHOS_ARCH=arm64-v8a -DOHOS_STL=c++_static \
    -DCMAKE_BUILD_TYPE=Release -DWITH_ZINK="$with_zink" -DWITH_D3D12_TEST="$with_d3d12" >"$out/configure.txt" 2>&1 ||
    { tail -30 "$out/configure.txt"; exit 1; }
