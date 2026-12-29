#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

entry=${1:?Specify the entry module directory}
libs="$entry/libs/arm64-v8a"
raw="$entry/src/main/resources/rawfile"
mkdir -p "$libs" "$raw"
mkdir -p "$raw/pocketnt-licenses"
cp out/pocketnt-source/{LICENSE,ADDITIONAL-TERMS.md} "$raw/pocketnt-licenses/"
cp out/native/{libhondows,libhondows_child,libhondows_renderer}.so "$libs/"
cp out/guest/{pntshell.exe,pntd3d.dll,pntd3d64.dll,pntd3d32.dll} "$raw/"
cp out/guest/{pntsxs.dll,pntsxs64.dll,pntsxs32.dll} "$raw/"
cp out/guest/wgl/opengl32.dll "$raw/opengl-arm64.dll"
cp out/guest/wgl64/opengl32.dll "$raw/opengl-x64.dll"
cp out/guest/wgl32/opengl32.dll "$raw/opengl-x86.dll"
