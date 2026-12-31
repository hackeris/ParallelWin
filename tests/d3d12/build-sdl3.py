#!/usr/bin/env python3
"""Build SDL's public D3D12 renderer tests. Set SDL3_SDK to a local Windows VC release for offline builds."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "driver/d3d12/tools"))
from fetch_source import verified_file

VERSION = "3.2.30"
ARCHIVE_SHA = "3a93c2182ddaf64692a8907928e6a54467f0f7c1caddf3019cfa69fbf1dfe3f2"
INPUTS_SHA = "8580d692b4b9051d8f6d0891bdeff7d36f2da9927173c9975d11aba06d1998c2"
CPUS = {"aarch64": "arm64", "x86_64": "x64"}


def sdk_root():
    local = os.getenv("SDL3_SDK")
    if local:
        root = Path(local).resolve()
    else:
        cache = ROOT / "out/d3d12-build/sdl"
        name = f"SDL3-devel-{VERSION}-VC.zip"
        url = f"https://github.com/libsdl-org/SDL/releases/download/release-{VERSION}/{name}"
        archive = verified_file(cache / name, url, ARCHIVE_SHA)
        with zipfile.ZipFile(archive) as files:
            root = cache / f"SDL3-{VERSION}"
            for path in files.namelist():
                if path.endswith((".dll", ".lib", ".h", "/LICENSE.txt")):
                    files.extract(path, cache)

    # Also check the inputs of an unpacked SDK. The archive includes debug
    # symbols and projects which need not be present for an offline build.
    checksum = hashlib.sha256()
    libraries = (root / "lib" / arch / name for arch in CPUS.values() for name in ("SDL3.lib", "SDL3.dll"))
    for path in sorted([*root.glob("include/SDL3/*.h"), *libraries, root / "LICENSE.txt"]):
        checksum.update(path.relative_to(root).as_posix().encode() + b"\0")
        checksum.update(hashlib.sha256(path.read_bytes()).digest())
    if checksum.hexdigest() != INPUTS_SHA:
        sys.exit(f"Expected unmodified SDL {VERSION} VC headers, license and ARM64/x64 libraries")
    return root


def main():
    libs = Path(os.getenv("D3D12_LIBS") or ROOT / "build/ohos/d3d12").resolve()
    targets = {"Renderer.exe": HERE.parent / "sdl3-renderer.c", "Sprites.exe": HERE / "sdl3-sprites.c"}
    targets["Atlas.exe"] = HERE / "sdl3-atlas.c"
    for cpu in CPUS:
        for name in ("dxgi.dll", "d3d12.dll"):
            if not (libs / cpu / name).is_file():
                sys.exit(f"Missing {name} for {cpu}, run scripts/build_d3d12.sh or set D3D12_LIBS")
    sdk = sdk_root()
    zig = os.getenv("ZIG") or shutil.which("zig")
    compiler = [zig] if zig else [sys.executable, "-m", "ziglang"]
    for cpu, arch in CPUS.items():
        out = ROOT / "out/d3d12-sdl" / cpu
        out.mkdir(parents=True, exist_ok=True)
        for name in ("dxgi.dll", "d3d12.dll"):
            shutil.copyfile(libs / cpu / name, out / name)
        shutil.copyfile(sdk / "lib" / arch / "SDL3.dll", out / "SDL3.dll")
        shutil.copyfile(sdk / "LICENSE.txt", out / "SDL3-LICENSE.txt")
        for name, source in targets.items():
            subprocess.run([*compiler, "cc", "-target", cpu + "-windows-gnu", "-std=gnu11", "-O2", "-s",
                            "-Wno-pragma-pack", "-I", sdk / "include", source, sdk / "lib" / arch / "SDL3.lib",
                            "-o", out / name], check=True)
            print(out / name, "direct3d12")


if __name__ == "__main__":
    main()
