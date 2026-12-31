#!/usr/bin/env bash
# Run stream.exe in each application-local directory on the same device.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out="${STREAM_OUT:-$root/out/d3d12-stream}"
if [[ -n "${ZIG:-}" ]]; then
    zig=("$ZIG")
elif command -v zig >/dev/null; then
    zig=(zig)
else
    zig=(python3 -m ziglang)
fi
for cpu in aarch64 x86_64; do
    dir="$out/$cpu"
    mkdir -p "$dir"
    "${zig[@]}" cc -target "$cpu-windows-gnu" -O2 -std=gnu11 -s -Wno-pragma-pack \
        "$here/stream-latency.c" -o "$dir/stream.exe" -luuid
    cp "${D3D12_LIBS:-$root/build/ohos/d3d12}/$cpu/d3d12.dll" "$dir/"
    if [[ -n "${D3D12_BASE_LIBS:-}" ]]; then
        mkdir -p "$dir/base"
        cp "$dir/stream.exe" "$D3D12_BASE_LIBS/$cpu/d3d12.dll" "$dir/base/"
    fi
done
