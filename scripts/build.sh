#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/environment.sh
mode=${1:-debug}
case "$mode" in
    debug|release) ;;
    *) echo '用法：scripts/build.sh [debug|release]' >&2; exit 2 ;;
esac
scripts/build-native.sh
scripts/build-shell.sh
mkdir -p entry/libs/arm64-v8a entry/src/main/resources/rawfile out/hap
cp out/guest/{pntshell.exe,pntd3d.dll,pntd3d64.dll} entry/src/main/resources/rawfile/
cp out/guest/wgl/opengl32.dll entry/src/main/resources/rawfile/opengl-arm64.dll
cp out/guest/wgl64/opengl32.dll entry/src/main/resources/rawfile/opengl-x64.dll
cp out/native/{libhondows,libhondows_child,libhondows_renderer}.so entry/libs/arm64-v8a/
ohpm install --all
hvigorw assembleHap --mode module -p product=default -p buildMode="$mode" --no-daemon
hap="out/hap/Hondows-$mode-unsigned.hap"
cp entry/build/default/outputs/default/entry-default-unsigned.hap "$hap"
python3 scripts/verify-build.py "$hap"
printf '%s\n' "$hap"
