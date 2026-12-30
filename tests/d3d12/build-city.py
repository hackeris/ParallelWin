#!/usr/bin/env python3
"""Build Microsoft's D3D12Bundles city scene and check-city.exe.

Offline inputs use DIRECTX_SAMPLES_SRC, DIRECTX_HEADERS_SRC,
DIRECTXMATH_SRC and PIXEVENTS_SRC. Each points to a repository root.
"""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "graphics/d3d12/tools"))
from fetch_source import verified_file

WORK = ROOT / "out/d3d12-build/city"
DEST = ROOT / "out/d3d12-city"


def prepare():
    licenses = []
    for module in json.loads((HERE / "city-sources.json").read_text()):
        repo = module["repo"]
        local = os.environ.get(module["variable"])
        directory = WORK / repo.split("/")[1]
        for name, expected in module["files"].items():
            url = f"https://raw.githubusercontent.com/{repo}/{module['ref']}/{name}"
            source = Path(local) / name if local else None
            target = verified_file(directory / name, url, expected, local=source, source=not name.endswith(".bin"))
            if name.startswith("LICENSE"):
                licenses.append(target)
    # Preserve upstream rendering and shader code. The GNU Windows headers
    # need case folding and a portable spelling of the two debug-name macros.
    (WORK / "D3Dcompiler.h").write_text("#pragma once\n#include_next <d3dcompiler.h>\n")
    (WORK / "build.h").write_text("""\
#pragma once
#include "wrl-file.h"
#include "stdafx.h"
#include "DXSampleHelper.h"
#include <algorithm>
using std::min;
using std::max;
#undef NAME_D3D12_OBJECT
#undef NAME_D3D12_OBJECT_INDEXED
#define NAME_D3D12_OBJECT(x) SetName((x).Get(), L"" #x)
#define NAME_D3D12_OBJECT_INDEXED(x,n) SetNameIndexed((x)[n].Get(), L"" #x,n)
""")
    return licenses


def build():
    libs = Path(os.environ.get("D3D12_LIBS") or ROOT / "out/d3d12").resolve()
    arches = ("aarch64", "x86_64")
    for arch in arches:
        for name in ("d3d12.dll", "dxgi.dll"):
            if not (libs / arch / name).is_file():
                sys.exit(f"Missing {name} for {arch}, run scripts/build-d3d12.sh or set D3D12_LIBS")
    dxc = os.environ.get("DXC") or shutil.which("dxc") or WORK.parent / "compiler/bin/dxc"
    if not shutil.which(str(dxc)):
        sys.exit("Set DXC to the DirectX Shader Compiler executable")
    zig = os.environ.get("ZIG") or shutil.which("zig")
    compiler = [zig] if zig else [sys.executable, "-m", "ziglang"]
    licenses = prepare()
    src = WORK / "DirectX-Graphics-Samples/Samples/Desktop/D3D12Bundles/src"
    sources = ("D3D12Bundles", "DXSample", "FrameResource", "Main", "SimpleCamera", "Win32Application")
    shaders = ("shader_mesh_simple_vert", "shader_mesh_simple_pixel", "shader_mesh_alt_pixel")
    for name in shaders:
        stage = "vs" if name.endswith("vert") else "ps"
        subprocess.run([dxc, "-T", stage + "_6_0", "-E", stage.upper() + "Main",
                        "-Fo", WORK / (name + ".cso"), src / (name + ".hlsl")], check=True)
    for arch in arches:
        out = DEST / arch
        out.mkdir(parents=True, exist_ok=True)
        for file in licenses:
            shutil.copyfile(file, out / f"LICENSE.{file.parent.name}.txt")
        for name in ("d3d12.dll", "dxgi.dll"):
            shutil.copyfile(libs / arch / name, out / name)
        shutil.copyfile(src / "occcity.bin", out / "occcity.bin")
        for shader in shaders:
            shutil.copyfile(WORK / (shader + ".cso"), out / (shader + ".cso"))
        common = [*compiler, "c++", "-target", arch + "-windows-gnu", "-std=c++17", "-O2", "-s"]
        subprocess.run([*common, "-fms-extensions", "-DUNICODE", "-D_UNICODE", "-DNOMINMAX",
                        "-D_uuidof=__uuidof", "-Wno-pragma-pack", "-Wno-address-of-temporary",
                        "-Wno-class-conversion", "-I", WORK, "-I", WORK / "DirectXMath/Inc",
                        "-I", WORK / "DirectX-Headers/include/directx", "-I", WORK / "PixEvents/include",
                        "-I", src, "-I", HERE, "-include", WORK / "build.h",
                        *(src / (name + ".cpp") for name in sources), "-Wl,--subsystem,windows",
                        "-ld3d12", "-ldxgi", "-luuid", "-ldxguid", "-lgdi32", "-luser32",
                        "-lshell32", "-ld3dcompiler_47", "-lole32", "-o", out / "D3D12Bundles.exe"],
                       check=True)
        subprocess.run([*common, "-fno-exceptions", "-fno-rtti", HERE / "check-city.cpp",
                        "-lgdi32", "-luser32", "-o", out / "check-city.exe"], check=True)
        print(out)


if __name__ == "__main__":
    build()
