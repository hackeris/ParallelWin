#!/usr/bin/env python3
"""Build the MiniEngine queue and allocator integration test.

DIRECTX_SAMPLES_SRC may point to an offline DirectX-Graphics-Samples
checkout. Use DXC to override the compiler installed by build-d3d12.sh.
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


def prepare(work):
    modules = json.loads((HERE / "city-sources.json").read_text())
    module = next(entry for entry in modules if entry["repo"] == "microsoft/DirectX-Graphics-Samples")
    local = os.getenv(module["variable"])
    for name, checksum in module["mini_files"].items():
        url = f"https://raw.githubusercontent.com/{module['repo']}/{module['legacy_ref']}/{name}"
        source = Path(local) / name if local else None
        verified_file(work / name, url, checksum, local=source, source=True)
    return work / "MiniEngine/Core"


def main():
    libs = Path(os.getenv("D3D12_LIBS") or ROOT / "build/ohos/d3d12").resolve()
    work = Path(os.getenv("D3D12_WORK") or ROOT / "build/ohos/d3d12-build").resolve()
    dxc = os.getenv("DXC") or work / "compiler/bin/dxc"
    if not shutil.which(str(dxc)):
        sys.exit("Set DXC to a DirectX Shader Compiler executable or run scripts/build_d3d12.sh first.")
    work = work / "mini"
    source = prepare(work)
    shader = work / "transform.dxil"
    subprocess.run([dxc, "-T", "cs_6_0", "-E", "main", "-O3", "-Qstrip_debug", "-Qstrip_reflect",
                    "-Fo", shader, HERE / "transform.hlsl"], check=True)
    (work / "mini-shader.h").write_text("static const BYTE code[] = {" +
                                         ",".join(map(hex, shader.read_bytes())) + "};\n")
    zig = os.getenv("ZIG") or shutil.which("zig")
    compiler = [zig] if zig else [sys.executable, "-m", "ziglang"]
    for arch in ("aarch64", "x86_64"):
        out = ROOT / "out/d3d12-mini" / arch
        out.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(work / "LICENSE", out / "LICENSE.DirectX-Graphics-Samples.txt")
        shutil.copyfile(libs / arch / "d3d12.dll", out / "d3d12.dll")
        subprocess.run([*compiler, "c++", "-target", arch + "-windows-gnu", "-std=c++17", "-O2",
                        "-s", "-fms-extensions", "-DUNICODE", "-D_UNICODE", "-Wno-pragma-pack",
                        "-I", HERE / "mini", "-I", source, "-I", work,
                        source / "CommandListManager.cpp", source / "CommandAllocatorPool.cpp",
                        HERE / "mini/queues.cpp", "-ld3d12", "-ldxguid", "-luuid",
                        "-o", out / "check-mini.exe"], check=True)
        print(out / "check-mini.exe")


if __name__ == "__main__":
    main()
