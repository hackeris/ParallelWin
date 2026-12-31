#!/usr/bin/env python3
"""Build the upstream Nuklear D3D12 demo and its external window test.

Set NUKLEAR_SRC to a local checkout for an offline build. Run check-nuklear.exe
in either output directory to start the original application and exercise its UI.
Run check-indices.exe alongside the bridge to test sparse texture bindings.
"""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "driver/d3d12/tools"))
from fetch_source import verified_file


def main():
    lock = json.loads((HERE / "nuklear.json").read_text())
    sources = ROOT / "out/d3d12-build/nuklear" / lock["revision"]
    local = os.getenv("NUKLEAR_SRC")
    url = "https://raw.githubusercontent.com/Immediate-Mode-UI/Nuklear/" + lock["revision"] + "/"
    libs = Path(os.getenv("D3D12_LIBS") or ROOT / "build/ohos/d3d12")
    zig = os.getenv("ZIG") or shutil.which("zig")
    compiler = [zig] if zig else [sys.executable, "-m", "ziglang"]
    for name, digest in lock["files"].items():
        verified_file(sources / name, url + name, digest, local=Path(local) / name if local else None, source=True)
    for cpu in ("aarch64", "x86_64"):
        out = ROOT / "out/d3d12-nuklear" / cpu
        out.mkdir(parents=True, exist_ok=True)
        for name in ("dxgi.dll", "d3d12.dll"):
            shutil.copyfile(libs / cpu / name, out / name)
        shutil.copyfile(sources / "LICENSE", out / "Nuklear-LICENSE.txt")
        options = ["-target", cpu + "-windows-gnu", "-O2", "-s", "-Wno-pragma-pack",
                   "-ffile-prefix-map=" + str(sources) + "=Nuklear"]
        # The sample passes typed COM out-pointers to SDK void** parameters.
        subprocess.run([*compiler, "cc", *options, "-std=gnu11", "-Wno-incompatible-pointer-types",
                        "-include", HERE / "nuklear-mingw.h",
                        sources / "demo/d3d12/main.c", "-o", out / "Nuklear.exe",
                        "-luuid", "-luser32", "-lgdi32", "-ld3d12", "-ldxgi"], check=True)
        subprocess.run([*compiler, "c++", *options, "-std=c++20", "-fno-rtti", "-fno-exceptions",
                        HERE / "check-nuklear.cpp", "-o", out / "check-nuklear.exe",
                        "-luser32", "-lgdi32"], check=True)
        subprocess.run([*compiler, "c++", *options, "-std=c++20", "-fno-rtti", "-fno-exceptions",
                        "-fms-extensions", "-I", sources / "demo/d3d12",
                        HERE / "check-indices.cpp", "-luuid", "-ld3d12",
                        "-o", out / "check-indices.exe"], check=True)
        print(out / "check-nuklear.exe", out / "check-indices.exe")


if __name__ == "__main__":
    main()
