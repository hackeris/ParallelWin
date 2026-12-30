#!/usr/bin/env python3
"""Prepare the unmodified x64 Cataclysm: Dark Days Ahead release for D3D12.

Set CDDA_ARCHIVE to the original graphics-only ZIP for an offline build.
Run check-cdda.exe in the output directory. It starts a new tutorial in a
unique user directory with the bundled RetroDays tileset. On devices with
a 16K sampled-image limit and sufficient free memory, --ultimate tests the
larger default graphics pack. Both checks require a 1024x640 client area.
No game content is included in the driver or in the app.
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "graphics/d3d12/tools"))
from fetch_source import verified_file

# https://github.com/CleverRaven/Cataclysm-DDA/tree/c753546249bbe4ca728629b3df07f9c698c765bf
VERSION = "2026-12-30-0612"
ZIP = f"cdda-windows-with-graphics-x64-{VERSION}.zip"
SHA256 = "74d0825a1f817f47e7e53628d737226e2d4ece1e6db6e551fd4ade6c6d33c1c0"


def main():
    local = os.getenv("CDDA_ARCHIVE")
    url = f"https://github.com/CleverRaven/Cataclysm-DDA/releases/download/cdda-experimental-{VERSION}/{ZIP}"
    base = ROOT / "out/d3d12-cdda"
    archive = verified_file(base / ZIP, url, SHA256, local=Path(local) if local else None)
    out = base / "x86_64"
    with zipfile.ZipFile(archive) as game:
        game.extractall(out)
    libs = Path(os.getenv("D3D12_LIBS") or ROOT / "out/d3d12")
    for dll in ("d3d12.dll", "dxgi.dll"):
        shutil.copyfile(libs / "x86_64" / dll, out / dll)
    zig = os.getenv("ZIG") or shutil.which("zig")
    compiler = [zig] if zig else [sys.executable, "-m", "ziglang"]
    subprocess.run([*compiler, "c++", "-target", "x86_64-windows-gnu", "-std=c++20", "-O2", "-s",
                    "-fno-rtti", "-fno-exceptions", "-Wno-pragma-pack", HERE / "check-cdda.cpp",
                    "-o", out / "check-cdda.exe", "-luser32", "-lgdi32"], check=True)
    print(out / "check-cdda.exe")


if __name__ == "__main__":
    main()
