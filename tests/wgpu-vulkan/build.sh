#!/usr/bin/env bash
# Optional standalone test using Cargo and LLVM-MinGW on PATH. Install the
# Rust targets listed below with rustup target add. Pass one or more of
# aarch64, x86_64 and x86 to build a subset. See README.md for execution.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out=$root/out/wgpu-vulkan
export CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$root/out/wgpu-target}"
if (( $# == 0 )); then set -- aarch64 x86_64 x86; fi
for arch in "$@"; do
    case "$arch" in
        aarch64) target=aarch64-pc-windows-gnullvm ;;
        x86_64)  target=x86_64-pc-windows-gnu ;;
        x86)     target=i686-pc-windows-gnu ;;
        *) echo "Unsupported architecture $arch" >&2; exit 2 ;;
    esac
    cargo rustc --manifest-path "$here/Cargo.toml" --locked --release --target "$target" \
        -- -C strip=symbols -C link-arg=-Wl,--stack,8388608
    mkdir -p "$out"
    cp "$CARGO_TARGET_DIR/$target/release/vkcompat_probe.exe" "$out/wgpu-vulkan-$arch.exe"
done
