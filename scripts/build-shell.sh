#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
scripts/prepare-pocketnt.sh
zig_version=0.17.0
if [[ -n ${ZIG:-} ]]; then
    compiler=("$ZIG")
elif command -v zig >/dev/null; then
    compiler=(zig)
else
    compiler=(python3 -m ziglang)
fi
if [[ $("${compiler[@]}" version) != "$zig_version" ]]; then
    echo "构建 PocketNT 的 Windows 组件需要 Zig $zig_version。请设置 ZIG 或将 Zig 加入 PATH。" >&2
    exit 2
fi
mkdir -p out/guest
"${compiler[@]}" c++ -std=c++20 -target aarch64-windows-gnu -O2 -s \
    -fno-exceptions -fno-rtti -municode -Wl,--subsystem,windows -DUNICODE -D_UNICODE \
    -Wno-pragma-pack -o out/guest/pntshell.exe out/pocketnt-source/shell/*.cpp \
    -luser32 -lgdi32 -lshell32 -lole32 -luuid -ladvapi32 -lwindowscodecs -lversion -lcomctl32 -lshlwapi -lsecur32 -lnetapi32
for cpu in aarch64 x86_64 x86; do
    case "$cpu" in
        aarch64) suffix= ;;
        x86_64) suffix=64 ;;
        x86) suffix=32 ;;
    esac
    "${compiler[@]}" c++ -std=c++20 -target "$cpu-windows-gnu" -O2 -s -fno-exceptions -fno-rtti -fms-extensions \
        -shared -o "out/guest/pntaudio$suffix.dll" out/pocketnt-source/driver/audio/*.cpp \
        out/pocketnt-source/driver/audio/pntaudio.def -lole32 -luser32
    "${compiler[@]}" c++ -target "$cpu-windows-gnu" -O2 -s -fno-exceptions -fno-rtti -Wno-pragma-pack \
        -shared -o "out/guest/pntd3d$suffix.dll" out/pocketnt-source/driver/umd/*.cpp \
        out/pocketnt-source/driver/umd/pntd3d.def -luser32 -lntdll
    "${compiler[@]}" c++ -std=c++20 -target "$cpu-windows-gnu" -O2 -s -fms-extensions \
        -shared -o "out/guest/pntgl$suffix.dll" out/pocketnt-source/driver/glicd/*.cpp \
        out/pocketnt-source/driver/glicd/pntgl.def -lbcrypt -lshell32 -ld3d11 -ldxgi -ld3dcompiler_47 -lgdi32 -luser32
    "${compiler[@]}" c++ -std=c++20 -target "$cpu-windows-gnu" -O2 -s -fno-exceptions -fno-rtti \
        -shared -o "out/guest/pntui$suffix.dll" out/pocketnt-source/driver/ui/{tracker.cpp,pntui.def}
    "${compiler[@]}" c++ -std=c++20 -target "$cpu-windows-gnu" -O2 -s -fno-exceptions -fno-rtti \
        -shared -o "out/guest/pntsxs$suffix.dll" out/pocketnt-source/driver/sxs/{cache.cpp,pntsxs.rc,pntsxs.def} \
        -lole32 -lshlwapi -luser32
    "${compiler[@]}" c++ -std=c++20 -target "$cpu-windows-gnu" -O2 -s -fno-exceptions -fno-rtti \
        -shared -o "out/guest/pntvk$suffix.dll" out/pocketnt-source/driver/vulkan/{icd_dll.cpp,icd_client.cpp,pntvk.def} \
        -lgdi32 -lkernel32
    if [[ -z ${ZINK_LIBS:-} ]]; then continue; fi
    mkdir -p "out/guest/wgl$suffix"
    "${compiler[@]}" c++ -std=c++20 -target "$cpu-windows-gnu" -O2 -s -fno-exceptions -fno-rtti -shared \
        -I out/pocketnt-source/driver/common -o "out/guest/wgl$suffix/opengl32.dll" graphics/wgl.cpp \
        graphics/wgl.def -luser32 -lgdi32
done
