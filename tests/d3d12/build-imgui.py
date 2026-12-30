#!/usr/bin/env python3
"""Build Dear ImGui's unmodified Win32 DX12 example and a pixel test of its renderer."""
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

WORK = ROOT / "out/d3d12-build/imgui"
DEST = ROOT / "out/d3d12-imgui"


def prepare():
    """Verify a local checkout or download just the required files into the build tree."""
    local = os.environ.get("IMGUI_SRC")
    manifest = json.loads((HERE / "imgui-sources.json").read_text())
    for name, expected in manifest["files"].items():
        target = WORK / name
        url = f"https://raw.githubusercontent.com/{manifest['repository']}/{manifest['revision']}/{name}"
        source = Path(local) / name if local else None
        verified_file(target, url, expected, local=source, source=True)


def build():
    libs = Path(os.environ.get("D3D12_LIBS") or ROOT / "out/d3d12").resolve()
    architectures = ("aarch64", "x86_64")
    for arch in architectures:
        for name in ("d3d12.dll", "dxgi.dll"):
            if not (libs / arch / name).is_file():
                sys.exit(f"Missing {name} for {arch}, run scripts/build-d3d12.sh or set D3D12_LIBS")
    prepare()
    zig = os.environ.get("ZIG") or shutil.which("zig")
    compiler = [zig] if zig else [sys.executable, "-m", "ziglang"]
    core = [WORK / name for name in ("imgui.cpp", "imgui_draw.cpp", "imgui_tables.cpp",
                                     "imgui_widgets.cpp", "backends/imgui_impl_dx12.cpp")]
    targets = {
        "imgui.exe": [WORK / "examples/example_win32_directx12/main.cpp",
                      WORK / "imgui_demo.cpp", WORK / "backends/imgui_impl_win32.cpp"],
        "gui.exe": [HERE / "imgui-backend.cpp"],
    }
    for arch in architectures:
        out = DEST / arch
        out.mkdir(parents=True, exist_ok=True)
        for name in ("d3d12.dll", "dxgi.dll"):
            shutil.copyfile(libs / arch / name, out / name)
        shutil.copyfile(WORK / "LICENSE.txt", out / "LICENSE.imgui.txt")
        for name, sources in targets.items():
            subprocess.run([*compiler, "c++", "-target", arch + "-windows-gnu", "-O2", "-s",
                            "-std=c++17", "-fms-extensions", "-DNDEBUG", "-DUNICODE", "-D_UNICODE",
                            "-fno-rtti", "-fno-exceptions", "-Wno-pragma-pack",
                            "-I", WORK, "-I", WORK / "backends", *sources, *core, "-o", out / name,
                            "-lgdi32", "-luser32", "-ldwmapi", "-limm32", "-lole32", "-luuid",
                            "-ld3d12", "-ldxgi", "-ld3dcompiler_47"], check=True)
        print(out)


if __name__ == "__main__":
    build()
