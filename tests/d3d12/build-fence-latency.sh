#!/usr/bin/env bash
# Run each resulting wait.exe beside its d3d12.dll on the same host backend.
# Compare wait.log on the same CPU architecture. This script never deploys files.
set -euo pipefail
script="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$script/../.." && pwd)"
if (( $# > 2 )); then
    echo 'Usage: build-fence-latency.sh [D3D12_LIBS [SECOND_D3D12_LIBS]]' >&2
    exit 2
fi
out="${FENCE_OUT:-$root/out/d3d12-fence}"
libs=("${1:-${D3D12_LIBS:-$root/build/ohos/d3d12}}")
if (( $# == 2 )); then
    libs+=("$2")
fi
labels=(base candidate)
if [[ -n "${ZIG:-}" ]]; then
    zig=("$ZIG")
elif command -v zig >/dev/null; then
    zig=(zig)
else
    zig=(python3 -m ziglang)
fi
if [[ "$("${zig[@]}" version)" != 0.17.0 ]]; then
    echo 'Use Zig 0.17.0, matching the D3D12 test DLL toolchain.' >&2
    exit 2
fi
for kit in "${libs[@]}"; do
    for cpu in aarch64 x86_64; do
        if [[ ! -f "$kit/$cpu/d3d12.dll" ]]; then
            printf 'Missing %s/%s/d3d12.dll\n' "$kit" "$cpu" >&2
            exit 2
        fi
    done
done
for cpu in aarch64 x86_64; do
    mkdir -p "$out/$cpu/base"
    exe="$out/$cpu/base/wait.exe"
    "${zig[@]}" cc -target "$cpu-windows-gnu" -std=gnu11 -O2 -Wno-pragma-pack -s \
        "$script/fence-latency.c" -o "$exe" -luuid
    for i in "${!libs[@]}"; do
        target="$out/$cpu/${labels[$i]}"
        mkdir -p "$target"
        if (( i != 0 )); then
            cp "$exe" "$target/wait.exe"
        fi
        cp "${libs[$i]}/$cpu/d3d12.dll" "$target/d3d12.dll"
        printf '%s/%s\n' "$cpu" "${labels[$i]}"
        (cd "$target" && sha256sum wait.exe d3d12.dll)
    done
done
