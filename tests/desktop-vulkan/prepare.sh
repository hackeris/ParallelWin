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
cp "$probe/presenter.cpp" native/host/desktop_gl.cpp
cp "$probe/frame_gate.hpp" native/graphics/
cp "$probe/pocketnt.patch" patches/2390-test-import-desktop.patch
glslangValidator -V "$probe/desktop.frag" --vn shader_frag -o native/host/shader_frag.h
glslangValidator -V "$probe/fullscreen.vert" --vn shader_vert -o native/host/shader_vert.h
