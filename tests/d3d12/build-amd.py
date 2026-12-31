#!/usr/bin/env python3
"""Build AMD HelloD3D12 and independent window pixel checks.

Set AMD_HELLOD3D12_SRC to a checkout of the pinned revision for an offline build.
Only the WIC sample needs explicit COM initialization on its calling thread.
Each sample presents 512 frames, then exits. Run check-amd-quad.exe,
check-amd-animated.exe and check-amd-texture.exe in the output directory.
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
    manifest = json.loads((HERE / "amd-sources.json").read_text())
    local = os.environ.get("AMD_HELLOD3D12_SRC")
    for name, expected in manifest["files"].items():
        url = f"https://raw.githubusercontent.com/{manifest['repository']}/{manifest['revision']}/{name}"
        source = Path(local) / name if local else None
        verified_file(work / name, url, expected, local=source, source=True)
    # Match the original Windows include spelling on case-sensitive hosts.
    (work / "Windows.h").write_text("#pragma once\n#include_next <windows.h>\n")
    return work / "hellod3d12/src"


def select_sample(work, src, sample, index):
    # The upstream sample selects one of its three renderers at compile
    # time. Change only the switch selector in a generated Main.cpp copy.
    main = src / "Main.cpp"
    if not index:
        return main
    text = main.read_text()
    selector = "const auto sampleId = 0;"
    if text.count(selector) != 1:
        sys.exit("Cannot identify the AMD sample selector")
    target = work / f"{sample}.cpp"
    target.write_text(text.replace(selector, f"const auto sampleId = {index};"))
    if sample != "texture":
        return target
    # Only this example calls WIC. Its WinMain omits the required COM
    # initialization. Supply it around the original entry point, keeping
    # the system runtime, D3D12 DLL and all renderer sources unchanged.
    entry = work / "entry.cpp"
    entry.write_text("""\
#include <windows.h>
#include <objbase.h>
#define WinMain RunTexturedQuad
#include "texture.cpp"
#undef WinMain

int WINAPI WinMain(HINSTANCE current, HINSTANCE previous, LPSTR line, int show) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) return hr;
    int rc = RunTexturedQuad(current, previous, line, show);
    CoUninitialize();
    return rc;
}
""")
    return entry


def build():
    work = ROOT / "out/d3d12-build/amd"
    dest = ROOT / "out/d3d12-amd"
    libs = Path(os.environ.get("D3D12_LIBS") or ROOT / "build/ohos/d3d12").resolve()
    architectures = ("aarch64", "x86_64")
    for arch in architectures:
        for name in ("d3d12.dll", "dxgi.dll"):
            if not (libs / arch / name).is_file():
                sys.exit(f"Missing {name} for {arch}, run scripts/build_d3d12.sh or set D3D12_LIBS")
    src = prepare(work)
    zig = os.environ.get("ZIG") or shutil.which("zig")
    compiler = [zig] if zig else [sys.executable, "-m", "ziglang"]
    samples = {
        "quad": ["D3D12Quad.cpp"],
        "animated": ["D3D12AnimatedQuad.cpp"],
        "texture": ["D3D12TexturedQuad.cpp", "ImageIO.cpp", "Utility.cpp"],
    }
    for arch in architectures:
        out = dest / arch
        out.mkdir(parents=True, exist_ok=True)
        for name in ("d3d12.dll", "dxgi.dll"):
            shutil.copyfile(libs / arch / name, out / name)
        shutil.copyfile(work / "LICENSE.txt", out / "LICENSE.amd.txt")
        common = [*compiler, "c++", "-target", arch + "-windows-gnu", "-std=c++17", "-O2", "-s"]
        for index, (sample, files) in enumerate(samples.items()):
            main = select_sample(work, src, sample, index)
            subprocess.run([*common, "-fms-extensions", "-DNOMINMAX", "-D_uuidof=__uuidof",
                            "-Wno-pragma-pack", "-Wno-address-of-temporary", "-Wno-class-conversion",
                            "-I", work, "-I", src, main, src / "D3D12Sample.cpp", src / "Window.cpp",
                            *(src / name for name in files), "-Wl,--subsystem,windows",
                            "-ld3d12", "-ldxgi", "-luuid", "-ldxguid", "-lgdi32", "-luser32",
                            "-lshell32", "-ld3dcompiler_47", "-lole32", "-lwindowscodecs",
                            "-o", out / f"amd-{sample}.exe"], check=True)
            subprocess.run([*common, "-fno-exceptions", "-fno-rtti", "-DTEST_" + sample.upper(),
                            HERE / "check-amd.cpp", "-lgdi32", "-luser32",
                            "-o", out / f"check-amd-{sample}.exe"], check=True)
        print(out)


if __name__ == "__main__":
    build()
