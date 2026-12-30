#!/usr/bin/env python3
"""Compare win32k direct presentation with ordinary composition on a Linux host."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SRC = ROOT / "out/pocketnt-source"


def source(name, start, stop):
    """Keep these snippets verbatim so the test follows changes in the prepared driver."""
    text = (SRC / "kernel/src/win32k" / name).read_text()
    try:
        first = text.index(start)
        last = text.index(stop, first)
    except ValueError:
        raise SystemExit(f"Check the prepared win32k/{name} and the test boundary {start!r}") from None
    line = text.count("\n", 0, first) + 1
    return f'#line {line} "win32k/{name}"\n{text[first:last]}\n'


def main():
    if not (SRC / "kernel/src/win32k/host.cpp").is_file():
        raise SystemExit("Prepare the patched source with scripts/prepare-pocketnt.sh first")
    with tempfile.TemporaryDirectory(dir=ROOT / "out", prefix="test-desktop-direct-") as temp:
        work = Path(temp)
        (work / "types.inc").write_text(
            source("host.hpp", "constexpr u64 kFrameHeader", "\n\n") +
            source("host.cpp", "struct FrameHeader {", "u8* g_frame") +
            source("gdi.hpp", "enum GdiType", "struct Brush :") +
            source("draw.hpp", "inline Rect intersect", "// COLORREF") +
            source("window.hpp", "struct DirectClient", "struct Display {"))
        (work / "screen.inc").write_text(
            source("region.cpp", "void subtract", "}  // namespace") +
            source("blend.hpp", "inline void swap_rb_row", "// Branchless ternary raster") +
            source("window.cpp", "Rect beside_maximized", "Window* window_from_point") +
            source("paint.cpp", "Rect shadow_bounds", "void damage(Window*") +
            source("host.cpp", "u32 mix(", "// Where a window") +
            source("host.cpp", "bool see_through", "// What DirectComposition") +
            source("host.cpp", "Rect visible_frame", "u64 g_waits") +
            "namespace {\n" + source("host.cpp", "static u8* desktop_map()", "void write_bmp") +
            "}\n" + source("draw.cpp", "void put_frame(", "// NtGdiStretchBlt"))
        exe = work / "desktop-direct"
        cmd = [
            os.environ.get("CXX", "c++"), "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
            "-Wno-sign-compare", "-Wno-missing-field-initializers", *shlex.split(os.environ.get("CXXFLAGS", "")),
            "-UNDEBUG", "-I", work, "-I", SRC / "driver/common", HERE / "desktop-direct.cpp", "-o", exe,
        ]
        subprocess.run(cmd, cwd=work, check=True)
        subprocess.run([exe], cwd=work, check=True)


if __name__ == "__main__":
    main()
