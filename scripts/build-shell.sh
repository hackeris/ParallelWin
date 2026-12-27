#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
scripts/prepare-pocketnt.sh
zig_version=0.17.0
if [[ -n ${ZIG:-} ]]; then
    compiler=("$ZIG")
elif command -v zig >/dev/null; then
    compiler=(zig)
elif [[ -x .temp/ref/zig-python/ziglang/zig ]]; then
    compiler=("$PWD/.temp/ref/zig-python/ziglang/zig")
else
    compiler=(python3 -m ziglang)
fi
if [[ $("${compiler[@]}" version) != "$zig_version" ]]; then
    echo "构建 PocketNT 的 Windows 组件需要 Zig $zig_version。" >&2
    exit 2
fi
mkdir -p out/guest
"${compiler[@]}" c++ -std=c++20 -target aarch64-windows-gnu -O2 -s \
    -fno-exceptions -fno-rtti -municode -Wl,--subsystem,windows -DUNICODE -D_UNICODE \
    -Wno-pragma-pack -o out/guest/pntshell.exe out/pocketnt-source/shell/*.cpp \
    -luser32 -lgdi32 -lshell32 -lole32 -luuid -ladvapi32 -lwindowscodecs -lversion -lcomctl32 -lshlwapi -lsecur32 -lnetapi32
for cpu in aarch64 x86_64; do
    suffix=
    if [[ "$cpu" == x86_64 ]]; then suffix=64; fi
    "${compiler[@]}" c++ -target "$cpu-windows-gnu" -O2 -s -fno-exceptions -fno-rtti -Wno-pragma-pack \
        -shared -o "out/guest/pntd3d$suffix.dll" out/pocketnt-source/driver/umd/*.cpp -luser32 -lntdll
    mkdir -p "out/guest/wgl$suffix"
    "${compiler[@]}" c++ -std=c++20 -target "$cpu-windows-gnu" -O2 -s -fno-exceptions -fno-rtti -shared \
        -I out/pocketnt-source/driver/common -o "out/guest/wgl$suffix/opengl32.dll" graphics/wgl.cpp -luser32 -lgdi32
done
