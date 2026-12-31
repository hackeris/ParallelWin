#!/usr/bin/env bash
# Produce a separate source tree. Never change an existing checkout or
# enable the probe in a standard HAP, including after a failed build.
set -euo pipefail
if [[ $# != 1 ]]; then
    echo 'Usage: tests/desktop-vulkan/prepare.sh NEW_DIRECTORY' >&2
    exit 2
fi
mkdir -- "$1"
stage=$(cd -- "$1" && pwd)
cd "$(dirname "$0")/../.."
git archive HEAD | tar xf - -C "$stage"
cd "$stage"
probe=tests/desktop-vulkan
patch -s -p1 --batch --fuzz=0 <"$probe/host.patch"
cp "$probe/presenter.cpp" ohos/host/app/desktop_gl.cpp
cp "$probe/frame_gate.hpp" ohos/host/graphics/
patch -s -p1 --batch --fuzz=0 <"$probe/pocketnt.patch"
glslangValidator -V "$probe/desktop.frag" --vn shader_frag -o ohos/host/app/shader_frag.h
glslangValidator -V "$probe/fullscreen.vert" --vn shader_vert -o ohos/host/app/shader_vert.h
