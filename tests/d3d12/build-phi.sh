#!/usr/bin/env bash
# Keep both the dead PHI input and the two live edges of the second loop.
set -euo pipefail
cd "$(dirname "$0")/../.."
work=out/d3d12-build
sdk=${DXC_SDK:-$work/compiler}
if [[ ! -f "$sdk/include/dxc/dxcapi.h" || ! -f "$sdk/lib/libdxcompiler.so" ]]; then
    echo "Build D3D12 with the pinned Linux DXC package first, or set DXC_SDK." >&2
    exit 2
fi
"${CXX:-c++}" -std=c++17 -O2 -Wall -Wextra -Werror -isystem "$sdk/include" tests/d3d12/assemble.cpp \
    -L"$sdk/lib" -ldxcompiler -o "$work/assemble"
LD_LIBRARY_PATH="$sdk/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
    "$work/assemble" tests/d3d12/phi.ll "$work/phi.dxil"
"$sdk/bin/dxc" -dumpbin "$work/phi.dxil" > "$work/phi.txt"
grep -q 'phi i32 .*%dead' "$work/phi.txt"
grep -q 'phi i32 .*%by_one, %one.*%by_two, %two' "$work/phi.txt"
for arch in aarch64 x86_64; do
    cp "$work/phi.dxil" "out/d3d12/$arch/"
done
