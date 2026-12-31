#!/usr/bin/env python3
"""Build Microsoft D3D12 desktop samples and independent window checks.

Use --dynamic-indexing to build the 120-material city and its matching
window checker in out/d3d12-dynamic. Use --predication for the moving
occluder and its window checker in out/d3d12-queries. Use --multithreading
for the Squid Room shadow scene in out/d3d12-threads and --small-resources
for placed and committed checkerboards in out/d3d12-small.

Offline inputs use DIRECTX_SAMPLES_SRC, DIRECTX_HEADERS_SRC,
DIRECTXMATH_SRC and PIXEVENTS_SRC. Each points to a repository root.
"""
import argparse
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

parser = argparse.ArgumentParser(description=__doc__)
choices = parser.add_mutually_exclusive_group()
choices.add_argument("--dynamic-indexing", action="store_true")
choices.add_argument("--predication", action="store_true")
choices.add_argument("--multithreading", action="store_true")
choices.add_argument("--small-resources", action="store_true")
args = parser.parse_args()
runtime_shaders = args.multithreading or args.small_resources
if args.small_resources:
    SAMPLE, SCENE, INPUTS = "D3D12SmallResources", "small", "small_files"
elif args.multithreading:
    SAMPLE, SCENE, INPUTS = "D3D12Multithreading", "threads", "thread_files"
elif args.predication:
    SAMPLE, SCENE, INPUTS = "D3D12PredicationQueries", "queries", "query_files"
elif args.dynamic_indexing:
    SAMPLE, SCENE, INPUTS = "D3D12DynamicIndexing", "dynamic", "dynamic_files"
else:
    SAMPLE, SCENE, INPUTS = "D3D12Bundles", "city", "files"
WORK = ROOT / "out/d3d12-build" / SCENE
DEST = ROOT / f"out/d3d12-{SCENE}"


def prepare():
    licenses = []
    for module in json.loads((HERE / "city-sources.json").read_text()):
        repo = module["repo"]
        local = os.environ.get(module["variable"])
        # The standard device/legacy-barrier implementation precedes
        # the sample's ID3D12Device10 requirement. Build it unmodified.
        revision = module.get("legacy_ref", module["ref"]) if runtime_shaders else module["ref"]
        directory = WORK / repo.split("/")[1]
        files = module.get(INPUTS, module["files"])
        for name, expected in files.items():
            url = f"https://raw.githubusercontent.com/{repo}/{revision}/{name}"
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
    if args.predication or runtime_shaders:
        # The Zig Windows headers omit the prototype, but the matching
        # DXGI import library has the symbol. Keep the sample's API call.
        with (WORK / "build.h").open("a") as header:
            header.write('extern "C" HRESULT WINAPI DXGIDeclareAdapterRemovalSupport(void);\n')
    return licenses


def build():
    libs = Path(os.environ.get("D3D12_LIBS") or ROOT / "build/ohos/d3d12").resolve()
    arches = ("aarch64", "x86_64")
    for arch in arches:
        for name in ("d3d12.dll", "dxgi.dll"):
            if not (libs / arch / name).is_file():
                sys.exit(f"Missing {name} for {arch}, run scripts/build_d3d12.sh or set D3D12_LIBS")
    dxc = os.environ.get("DXC") or shutil.which("dxc") or WORK.parent / "compiler/bin/dxc"
    if not runtime_shaders and not shutil.which(str(dxc)):
        sys.exit("Set DXC to the DirectX Shader Compiler executable")
    zig = os.environ.get("ZIG") or shutil.which("zig")
    compiler = [zig] if zig else [sys.executable, "-m", "ziglang"]
    licenses = prepare()
    src = WORK / "DirectX-Graphics-Samples/Samples/Desktop" / SAMPLE / "src"
    checker_flags = ["-DDYNAMIC_MATERIALS"] if args.dynamic_indexing else []
    if args.predication or runtime_shaders:
        sources = (SAMPLE, "DXSample", "Main", "Win32Application")
        if runtime_shaders:
            # The sample compiles its original HLSL through D3DCompileFromFile.
            if args.multithreading:
                sources += ("Camera", "FrameResource")
            shaders = {}
        else:
            shaders = {"shaders_VSMain": ("VS", "shaders"), "shaders_PSMain": ("PS", "shaders")}
    else:
        sources = (SAMPLE, "DXSample", "FrameResource", "Main", "SimpleCamera", "Win32Application")
        shaders = {"shader_mesh_simple_vert": ("VS", "shader_mesh_simple_vert")}
        pixels = (("shader_mesh_dynamic_indexing_pixel",) if args.dynamic_indexing else
                  ("shader_mesh_simple_pixel", "shader_mesh_alt_pixel"))
        shaders.update({name: ("PS", name) for name in pixels})
    for name, (stage, source) in shaders.items():
        subprocess.run([dxc, "-T", stage.lower() + "_6_0", "-E", stage + "Main",
                        "-Fo", WORK / (name + ".cso"), src / (source + ".hlsl")], check=True)
    for arch in arches:
        out = DEST / arch
        out.mkdir(parents=True, exist_ok=True)
        for file in licenses:
            shutil.copyfile(file, out / f"LICENSE.{file.parent.name}.txt")
        for name in ("d3d12.dll", "dxgi.dll"):
            shutil.copyfile(libs / arch / name, out / name)
        if not args.predication and not args.small_resources:
            asset = "SquidRoom.bin" if args.multithreading else "occcity.bin"
            shutil.copyfile(src / asset, out / asset)
        if runtime_shaders:
            shutil.copyfile(src / "shaders.hlsl", out / "shaders.hlsl")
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
                        "-lshell32", "-ld3dcompiler_47", "-lole32", "-o", out / f"{SAMPLE}.exe"],
                       check=True)
        checker = f"check-{SCENE}" if args.predication or runtime_shaders else "check-city"
        subprocess.run([*common, *checker_flags, "-fno-exceptions", "-fno-rtti", HERE / f"{checker}.cpp",
                        "-lgdi32", "-luser32", "-o", out / f"{checker}.exe"], check=True)
        print(out)


if __name__ == "__main__":
    build()
