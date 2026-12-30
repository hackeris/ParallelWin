#!/usr/bin/env python3
"""Build unmodified Microsoft D3D12 samples for the application-local driver."""
import argparse
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
import sys
import urllib.request

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
WORK = ROOT / "out/d3d12-build/hello"
DEST = ROOT / "out/d3d12-hello"
SAMPLES = ("HelloTriangle", "HelloFrameBuffering", "HelloTexture", "HelloConstBuffers")


def prepare(sample):
    """Use developer checkouts if specified, otherwise cache only the pinned files."""
    work = WORK / sample
    for module in json.loads((HERE / "hello-sources.json").read_text()):
        local = os.environ.get(module["variable"])
        folder = module["directory"]
        if module["variable"] == "DIRECTX_SAMPLES_SRC" and Path(folder).name != sample:
            continue
        for name, expected in module["files"].items():
            path = work / ("include/d3dx12" if name == "d3dx12.h" else "") / name
            path.parent.mkdir(exist_ok=True, parents=True)
            if local:
                data = (Path(local) / folder / name).read_bytes()
            elif path.exists() and hashlib.sha256(path.read_bytes()).hexdigest() == expected:
                continue
            else:
                url = f"https://raw.githubusercontent.com/{module['repo']}/{module['ref']}/{folder}/{name}"
                with urllib.request.urlopen(url, timeout=60) as response:
                    data = response.read()
            data = data.replace(b"\r\n", b"\n")
            if hashlib.sha256(data).hexdigest() != expected:
                sys.exit(f"Unexpected source for {name}, check the revision in hello-sources.json")
            path.write_bytes(data)

    # The upstream solution uses case-insensitive SDK header names.
    (work / "D3Dcompiler.h").write_text("#include <d3dcompiler.h>\n")
    (work / "DirectXMath.h").write_text("#include <directxmath.h>\n")
    return work


def build(sample):
    driver = Path(os.environ.get("D3D12_LIBS") or ROOT / "out/d3d12").resolve()
    if not (driver / "aarch64/d3d12.dll").is_file():
        sys.exit("Build the driver package first with scripts/build-d3d12.sh")
    zig = os.environ.get("ZIG") or shutil.which("zig")
    compiler = [zig] if zig else [sys.executable, "-m", "ziglang"]
    dxc = os.environ.get("DXC") or shutil.which("dxc") or WORK.parent / "compiler/bin/dxc"
    if not shutil.which(str(dxc)):
        sys.exit("Set DXC to the DirectX Shader Compiler executable")
    work = prepare(sample)
    for arch in ("aarch64", "x86_64"):
        out = DEST / sample / arch
        out.mkdir(parents=True, exist_ok=True)
        for name in ("d3d12.dll", "dxgi.dll"):
            shutil.copyfile(driver / arch / name, out / name)
        for stage in ("VS", "PS"):
            subprocess.run([dxc, "-T", stage.lower() + "_6_0", "-E", stage + "Main",
                            "-Fo", out / f"shaders_{stage}Main.cso", work / "shaders.hlsl"], check=True)
        common = [*compiler, "c++", "-target", arch + "-windows-gnu", "-O2", "-s",
                  "-std=c++17", "-fms-extensions", "-DUNICODE", "-D_UNICODE", "-DNOMINMAX"]
        sources = [work / (name + ".cpp") for name in
                   ("D3D12" + sample, "DXSample", "Win32Application", "Main")]
        subprocess.run([*common, "-Wno-address-of-temporary", "-Wno-pragma-pack",
                        "-D_uuidof=__uuidof", "-include", HERE / "wrl-file.h", "-I", work,
                        "-Wl,--subsystem,windows", *sources, "-o", out / (sample + ".exe"),
                        "-lgdi32", "-luser32", "-lshell32", "-ldxgi", "-ld3d12",
                        "-ld3dcompiler_47", "-luuid", "-ldxguid"], check=True)
        subprocess.run([*common, "-DTEST_" + sample.upper(), HERE / "check-hello.cpp",
                        "-o", out / "check-hello.exe",
                        "-luser32", "-lgdi32"], check=True)
        print(out)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sample", action="append", choices=SAMPLES)
    for selected in parser.parse_args().sample or SAMPLES:
        build(selected)
