#!/usr/bin/env python3
"""Build Dear ImGui's unmodified Win32 DX12 example and a pixel test of its renderer."""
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

VERSIONS = ("1.91.9b", "1.93.1")


def prepare(work, suffix):
    """Verify a local checkout or download just the required files into the build tree."""
    local = os.environ.get("IMGUI_SRC")
    manifest = json.loads((HERE / f"imgui-sources{suffix}.json").read_text())
    for name, expected in manifest["files"].items():
        target = work / name
        url = f"https://raw.githubusercontent.com/{manifest['repository']}/{manifest['revision']}/{name}"
        source = Path(local) / name if local else None
        verified_file(target, url, expected, local=source, source=True)


def build(version):
    suffix = "" if version == VERSIONS[0] else f"-{version}"
    work = ROOT / f"out/d3d12-build/imgui{suffix}"
    dest = ROOT / f"out/d3d12-imgui{suffix}"
    libs = Path(os.environ.get("D3D12_LIBS") or ROOT / "build/ohos/d3d12").resolve()
    architectures = ("aarch64", "x86_64")
    for arch in architectures:
        for name in ("d3d12.dll", "dxgi.dll"):
            if not (libs / arch / name).is_file():
                sys.exit(f"Missing {name} for {arch}, run scripts/build_d3d12.sh or set D3D12_LIBS")
    prepare(work, suffix)
    zig = os.environ.get("ZIG") or shutil.which("zig")
    compiler = [zig] if zig else [sys.executable, "-m", "ziglang"]
    core = [work / name for name in ("imgui.cpp", "imgui_draw.cpp", "imgui_tables.cpp",
                                     "imgui_widgets.cpp", "backends/imgui_impl_dx12.cpp")]
    targets = {
        "imgui.exe": [work / "examples/example_win32_directx12/main.cpp",
                      work / "imgui_demo.cpp", work / "backends/imgui_impl_win32.cpp"],
        "gui.exe": [HERE / "imgui-backend.cpp"],
    }
    for arch in architectures:
        out = dest / arch
        out.mkdir(parents=True, exist_ok=True)
        for name in ("d3d12.dll", "dxgi.dll"):
            shutil.copyfile(libs / arch / name, out / name)
        shutil.copyfile(work / "LICENSE.txt", out / "LICENSE.imgui.txt")
        for name, sources in targets.items():
            subprocess.run([*compiler, "c++", "-target", arch + "-windows-gnu", "-O2", "-s",
                            "-std=c++17", "-fms-extensions", "-DNDEBUG", "-DUNICODE", "-D_UNICODE",
                            "-fno-rtti", "-fno-exceptions", "-Wno-pragma-pack",
                            "-I", work, "-I", work / "backends", *sources, *core, "-o", out / name,
                            "-lgdi32", "-luser32", "-ldwmapi", "-limm32", "-lole32", "-luuid",
                            "-ld3d12", "-ldxgi", "-ld3dcompiler_47"], check=True)
        print(out)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", choices=VERSIONS, default=VERSIONS[0],
                        help="Dear ImGui release to build (default: %(default)s)")
    build(parser.parse_args().version)
