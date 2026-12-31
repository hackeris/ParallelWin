#!/usr/bin/env python3
"""Prepare the original The Powder Toy game for an offline SDL2 D3D12 test.

Run check-powder.exe in either output folder. The game uses a fresh profile
and never joins the online service. For an offline build set POWDER_BIN_DIR
to a directory containing the two unmodified upstream release filenames.
No game executable or data is included in the driver or application.
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "driver/d3d12/tools"))
from fetch_source import verified_file

# These are the free Windows builds linked by the corresponding source tag
# at https://github.com/The-Powder-Toy/The-Powder-Toy/tree/v100.1.400
VERSION = "v100.1.400"
BINARIES = {
    "aarch64": ("msvc", "01021bf9ae2e53daca31a6471b3715bfac6b9f165116effdf394ab8cbb1788d2"),
    "x86_64": ("mingw", "df32b616b31dabae10b82028731ebdfd6867c872198b81f29d418cbafbf460c3"),
}


def main():
    url = f"https://github.com/The-Powder-Toy/The-Powder-Toy/releases/download/{VERSION}/"
    local = os.getenv("POWDER_BIN_DIR")
    libs = Path(os.getenv("D3D12_LIBS") or ROOT / "build/ohos/d3d12")
    zig = os.getenv("ZIG") or shutil.which("zig")
    compiler = [zig] if zig else [sys.executable, "-m", "ziglang"]
    for cpu, (toolchain, digest) in BINARIES.items():
        name = f"powder-{VERSION}-{cpu}-windows-{toolchain}.exe"
        out = ROOT / "out/d3d12-powder" / cpu
        out.mkdir(parents=True, exist_ok=True)
        verified_file(out / "Powder.exe", url + name, digest, local=Path(local) / name if local else None)
        for dll in ("d3d12.dll", "dxgi.dll"):
            shutil.copyfile(libs / cpu / dll, out / dll)
        subprocess.run([*compiler, "c++", "-target", cpu + "-windows-gnu", "-std=c++20", "-O2", "-s",
                        "-fno-rtti", "-fno-exceptions", "-Wno-pragma-pack", HERE / "check-powder.cpp",
                        "-o", out / "check-powder.exe", "-luser32", "-lgdi32"], check=True)
        print(out / "check-powder.exe")


if __name__ == "__main__":
    main()
