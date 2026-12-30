#!/usr/bin/env python3
"""Build Windows probes, or check a report captured in the running desktop."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import difflib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
GUEST = ROOT / "out/pocketnt-source/tests/guest"
PROBES = ROOT / "out/driver-tests"
ARCHES = ("aarch64", "x86_64", "x86")
GL = ("opengl32", "gdi32", "user32")
WIN = ("gdi32", "user32")
UPSTREAM = {
    "graphics": ("d2d1", "dwrite", "d3d11", "dxgi", "dcomp", "d3dcompiler_47", *WIN),
    "direct3d": ("d3d12", "d3d9", "dxgi", "d3dcompiler_47", *WIN),
    "gl_old": GL, "gl_draw": GL, "gl_new": GL,
    "vk_smoke": (), "vk_objects": (), "vk_triangle": (), "vk_draw": (),
}
LOCAL = {
    "gl-srgb": (GL, "GL_SRGB_BLIT_OK 0/24 failed"),
    "gl-uniform-updates": (GL, "GL_UNIFORM_UPDATES_OK"),
    "gl-clear": (GL, "GL_CLEAR_MASK_OK"),
    "gl-shader-shapes": (GL, "GL_SHADER_SHAPES_OK"),
    "gl-client-arrays": (GL, "GL_CLIENT_ARRAYS_OK"),
    "gl-clear-extra": (GL, "GL_CLEAR_EXTRA_OK"),
    "gl-clear-query": (GL, "GL_CLEAR_QUERY_OK"),
    "gl-shader-expressions": (GL, "GL_SHADER_EXPRESSIONS_OK"),
    "gl-clear-layer": (GL, "GL_CLEAR_LAYER_OK"),
    "gl-integer-sampling": (GL, "GL_INTEGER_SAMPLING_OK"),
    "gl-enable-state": (GL, "GL_ENABLE_STATE_OK"),
    "gl-uniform-block": (GL, "GL_UNIFORM_BLOCK_OK"),
    "gl-packed-input": (GL, "GL_PACKED_INPUT_OK"),
    "gl-indirect": (GL, "GL_INDIRECT_OK"),
    "gl-provoking": (GL, "GL_PROVOKING_OK"),
    "gl-primitive-restart": (GL, "GL_PRIMITIVE_RESTART_OK"),
    "gl-stage-store": (("bcrypt", "d3dcompiler_47"), "GL_STAGE_STORE_OK"),
    "gl-stage-parallel": (GL, "GL_STAGE_PARALLEL_OK"),
    "gl-stage-textures": (GL, "GL_STAGE_TEXTURES_OK"),
    "gl-present": (GL, "GL_PRESENT_OK"),
    "gl-pack-alias": (GL, "GL_PACK_ALIAS_OK"),
    "gl-finish": (GL, "GL_FINISH_OK"),
    "gl-cover": (GL, "GL_OCCLUSION_OK"),
    "gl-sparse": (GL, "GL_SPARSE_OK"),
    "gdi-caret": (WIN, "GDI_CARET_OK checks=67"),
    "gdi-memory": (WIN, "GDI_MEMORY_OK"),
    "d3d8": (WIN, "D3D8_OK"),
    "d3d10": (("d3d10", "d3dcompiler_47", "dxgi", "uuid", *WIN), "D3D10_OK"),
    "d3d11-stream-output": (("d3d11", "d3dcompiler_47"), "D3D11_STREAM_OUTPUT_OK"),
    "d3d11-bc": (("d3d11",), "D3D11_BC_OK"),
    "d3d11-bindings": (("d3d11", "d3dcompiler_47", "uuid"), "D3D11_BINDINGS_OK"),
    "d3d11-pass-overlap": (("d3d11", "d3dcompiler_47", "uuid", "dxgi", "user32"), "D3D11_OVERLAP_OK"),
    "d3d11-flush-order": (("d3d11", "uuid"), "D3D11_FLUSH_ORDER_OK"),
    "d3d11-raster-order": (("d3d11", "d3dcompiler_47"), "D3D11_RASTER_ORDER_OK"),
    "d3d11-constant-window": (("d3d11", "d3dcompiler_47", "uuid"), "D3D11_CB_WINDOW_OK"),
    "d3d11-descriptors": (("d3d11", "d3dcompiler_47"), "D3D11_DESCRIPTOR_OK tests=768 misses=0"),
    "d3d11-shared": (("d3d11", "dxgi", "uuid"), "D3D11_SHARED_OK"),
    "d3d11-mips": (("d3d11",), "D3D11_MIPS RGBA16 typeless/FLOAT PASS"),
    "d3d11-uav-clear": (("d3d11",), "D3D11_UAV_CLEAR passed"),
    "d3d11-pipeline-statistics": (("d3d11", "d3dcompiler_47"), "D3D11_PIPELINE_STATS_OK"),
    "d3d11-instance-formats": (("d3d11", "d3dcompiler_47"), "D3D11_INSTANCE_FORMAT_OK"),
    **{f"d3d11-{name}": (("d3d11", "d3dcompiler_47"), f"D3D11_{name.upper().replace('-', '_')}_OK")
       for name in ("atomic", "border", "buffer-offset", "cube-array", "cube-compare",
                    "depth-compare", "depth-pattern", "depth-stencil", "dual-source",
                    "instance", "instance-batch", "instance-ranges", "sample-position",
                    "snorm", "so-raster", "tessellation", "uav-buffer", "uav-lifecycle", "viewports", "wide-input")},
    "window-paint": (WIN, "WINDOW_PAINT_OK"),
    "paint-reentry": (WIN, "PAINT_REENTRY_OK"),
    "paint-frame": (WIN, "PAINT_FRAME_OK"),
    "display-color": (("user32",), "DISPLAY_COLOR_OK"),
    "display-interop": (("dxgi", "ole32", "uuid", "user32"), "DISPLAY_INTEROP_OK"),
    "file-volume": ((), "FILE_VOLUME_OK"),
    "poll-semantics": ((), "[poll-test] PASS"),
    "vulkan-capabilities": (WIN, "ICD capabilities OK, win32 surface 1"),
    "vulkan-external": ((), "External capabilities verified, stable IDs and 40 handle queries OK"),
    "vulkan-layered": ((), "Layered framebuffer 256 layers, 0 mismatches"),
    "vulkan-core11": ((), "Core 1.1 OK"),
    "vulkan-subgroup": ((), "Subgroup OK"),
    "vulkan-device-group": ((), "Device group dispatch 6144 results, 0 mismatches"),
    "vulkan-dispatch": (WIN, "Device names with no ICD target: loader GIPA 0, GDPA 0"),
    "vulkan-features": ((), "four targets, clear index 2, 16384 pixels, 0 mismatches"),
    "vulkan-properties": ((), "Properties loader Vulkan 1.0 request, 7 queries"),
    "vulkan-arrays": ((), "dynamic indexing, copied set, 1024 rebinds"),
    "vulkan-drawparams": ((), "DrawID, signed BaseVertex and BaseInstance"),
    "vulkan-drawpush": ((), "DrawPush 36 GPU-produced draws, two guest push ranges, no shader DrawIndex input, 0 mismatched cases"),
    "vulkan-clip": ((), "Clip distance 4096 pixels, 0 mismatches"),
    "vulkan-maintenance1": ((), "Viewport, winding and trim replay 65536 pixels, 0 mismatches"),
    "vulkan-maintenance2": ((), "Maintenance2 split depth/stencil and mutable views, 4096 pixels, 0 mismatches"),
    "vulkan-slices": ((), "Slice copies, 2D/2D array views 1, 5632 pixels including guards, 0 mismatches"),
    "vulkan-cube-shadow": ((), "Cube shadow 4096 pixels, 0 mismatches"),
    "vulkan-cube-array": ((), "CubeArray 49152 pixels, 0 mismatches"),
    "vulkan-compressed": ((), "2 padded transfers, 0 mismatches"),
    "vulkan-bounds": ((), "4096 pixels, 0 mismatches, depth-only, stencil, clear and padded readback"),
    "vulkan-indirect": ((), "8192 pixels, 0 mismatches, granularity"),
    "vulkan-loader": (WIN, "Loader formats, device and queue OK"),
    "vulkan-window": (WIN, "WSI pixels OK 15, resize/recreate and surface loss OK"),
    "vulkan-dual-window": (WIN, "DualWSI 640 pixels OK, 48 paired + 32 single presents"),
    "vulkan-transfer": ((), "Transfer OK"),
    "vulkan-batch": ((), "Record OK"),
    "vulkan-geometry": ((), "Geometry 4096 pixels, 0 mismatches"),
    "vulkan-texture": ((), "Texture 4096 pixels, 0 mismatches"),
    "vulkan-mapped": ((), "Mapped persistent visibility OK"),
    "vulkan-submit": ((), "Submit 4100 batches, cross-packet semaphore and persistent readback OK"),
    "vulkan-cache": ((), "Cache 4096 pixels, 0 mismatches"),
    "vulkan-compute": ((), "Compute 6144 results, 0 mismatches"),
    "vulkan-descriptor-stream": ((), "Descriptor stream 6156 sets, 3078 results, 0 mismatches"),
    "vulkan-push": ((), "Push descriptor templates 1542 results, 0 mismatches"),
    "vulkan-indexing": ((), "checked values, 0 mismatches, guards OK"),
    "vulkan-multiview": ((), "Multiview OK"),
    "vulkan-storage-class": ((), "Storage class 6144 results, 0 mismatches, descriptor lengths and atomics OK"),
    "vulkan-memory2": ((), "Memory2 dedicated transfers 8192 pixels, 0 mismatches"),
    "vulkan-bind2": ((), "Bind2 4097 buffers, 2 aliased images, 0 mismatches"),
    "vulkan-stage-writes": ((), "results, 0 mismatches"),
    "vulkan-maintenance3": ((), "Maintenance3 descriptor limits and layout queries OK"),
    "vulkan-storage-formats": ((), "values, 0 mismatches"),
    "vulkan-shader-types": ((), "checked values, 0 mismatches"),
    "vulkan-depth": ((), "4096 pixels, 0 mismatches, depth-only, stencil, clear and padded readback"),
    "vulkan-depth-regions": ((), "layers=3 round=1 checked=8388608 mismatches=0"),
    "vulkan-msaa": ((), "8192 pixels, 0 mismatches"),
    "vulkan-queries": ((), "4100 results, padding, unavailable, 32/64-bit timestamps and GPU copy OK"),
    "vulkan-events": ((), "Events host and GPU signals, multi-wait and device reset OK"),
    "vulkan-secondary": ((), "4096 pixels, 0 mismatches, six buffers, two passes, three mapped submissions"),
    "vulkan-subpass": ((), "Subpass 3 passes, preserved attachment, two input reads and secondary, 4096 pixels, 0 mismatches"),
    "vulkan-mrt": ((), "four targets, clear index 2, 16384 pixels, 0 mismatches"),
    "dwrite-gdi": (("dwrite", "gdi32", "uuid"), "private font:"),
    "gdi-glyph-indices": (("gdi32", "usp10"), "face=SimSun"),
    "audio-playback": (("ole32", "uuid", "winmm"), "AUDIO_PLAYBACK_OK"),
}


def cases():
    for cpu in ARCHES:
        for name in (*UPSTREAM, *LOCAL):
            if name == "d3d8" and cpu != "x86":
                # Windows 11 on ARM supplies d3d8.dll in SysWOW64 only.
                continue
            yield cpu, name, ""
            if name == "graphics":
                yield cpu, name, "hw"
            if name == "gl-stage-store":
                yield cpu, name, "--shared"
            if name == "d3d10" or (name.startswith("d3d11-") and name != "d3d11-mips"):
                yield cpu, name, "warp"
            if name == "vulkan-window":
                yield cpu, name, "loader"
                yield cpu, name, "transfer"
                yield cpu, name, "mutable"
                yield cpu, name, "group"
            if name == "vulkan-texture":
                yield cpu, name, "template"
            if name in ("vulkan-texture", "vulkan-cube-array"):
                yield cpu, name, "push"
            if name in ("vulkan-drawparams", "vulkan-drawpush"):
                yield cpu, name, "count"
            if name == "vulkan-multiview":
                yield cpu, name, "renderpass2"
            if name == "vulkan-memory2":
                yield cpu, name, "groups"
            if name == "vulkan-maintenance2":
                yield cpu, name, "formats"


def build(jobs):
    sdk = Path(os.environ["OHOS_NATIVE_SDK"]).resolve() / "sysroot/usr/include"
    zig = os.environ.get("ZIG") or shutil.which("zig")
    compiler = [zig] if zig else [sys.executable, "-m", "ziglang"]
    subprocess.run([ROOT / "scripts/prepare-pocketnt.sh"], check=True)
    PROBES.mkdir(parents=True, exist_ok=True)
    # Keep transcripts next to the binaries they were built for. A later
    # build at another revision can update the PocketNT working tree.
    expected = PROBES / "expected"
    expected.mkdir(exist_ok=True)
    for name in UPSTREAM:
        shutil.copyfile(GUEST / f"{name}.expected", expected / f"{name}.expected")
    commands = ["@echo off", "setlocal", 'cd /d "%~dp0"', "echo DRIVERS >report.txt"]
    pending = []
    with tempfile.TemporaryDirectory(dir=ROOT / "out") as temp, ThreadPoolExecutor(max_workers=jobs) as pool:
        headers = Path(temp)
        # Keep the OHOS libc headers out of the Windows include search path.
        for directory in ("vulkan", "vk_video"):
            (headers / directory).symlink_to(sdk / directory, target_is_directory=True)
        for cpu, name, mode in cases():
            exe = f"{name}-{cpu}.exe"
            if not mode:
                sources = []
                frontend, standard = "c++", "c++20"
                if name in UPSTREAM:
                    source = GUEST / f"src/{name}.cpp"
                    libraries = UPSTREAM[name]
                else:
                    source = ROOT / f"tests/{name}.cpp"
                    libraries = LOCAL[name][0]
                if name == "poll-semantics":
                    frontend, standard = "cc", "c11"
                    source = source.with_suffix(".c")
                    if cpu == "x86_64":
                        sources.append(source.with_name("poll-preserve-x64.S"))
                if name == "graphics":
                    # The upstream pixel coordinates are at 96 DPI. Scope the
                    # setting to this D2D target, leaving the desktop untouched.
                    decl = "D2D1_RENDER_TARGET_PROPERTIES p = {};"
                    text = source.read_text()
                    if text.count(decl) != 1:
                        raise SystemExit("Review the D2D test target in graphics.cpp")
                    source = headers / f"graphics-{cpu}.cpp"
                    source.write_text(text.replace(decl, decl + " p.dpiX = p.dpiY = 96;"))
                print(cpu, name, flush=True)
                cmd = [*compiler, frontend, "-target", f"{cpu}-windows-gnu", "-O2", "-s",
                       f"-std={standard}", "-fms-extensions", "-I", headers, source, *sources,
                       "-o", PROBES / exe, *("-l" + lib for lib in libraries)]
                if name == "gl-stage-store":
                    cmd.extend(["-I", ROOT / "out/pocketnt-source/driver/glicd"])
                if name == "d3d11-raster-order":
                    cmd.extend(["-I", ROOT / "out/pocketnt-source/driver/common"])
                pending.append(pool.submit(subprocess.run, cmd, check=True))
            commands.extend([f"echo BEGIN {cpu} {name} {mode} >>report.txt",
                             f"{exe} {mode} >>report.txt 2>&1", "echo END %errorlevel% >>report.txt"])
        for job in pending:
            job.result()
    commands.append("echo FINISHED >>report.txt")
    (PROBES / "run.cmd").write_bytes(("\r\n".join(commands) + "\r\n").encode("ascii"))


def check(path):
    lines = iter(line.rstrip() for line in path.read_text(errors="replace").splitlines())
    if next(lines, None) != "DRIVERS":
        raise SystemExit("Missing report header")
    passed = failed = 0
    for cpu, name, mode in cases():
        label = f"{cpu} {name} {mode}".rstrip()
        if next(lines, None) != "BEGIN " + label:
            raise SystemExit(f"Incomplete or unexpected report before {label}")
        output = []
        for line in lines:
            if line.startswith("END "):
                code = line[4:]
                break
            output.append(line)
        else:
            raise SystemExit(f"Missing exit status for {label}")
        if name in UPSTREAM:
            expected = (PROBES / "expected" / f"{name}.expected").read_text().splitlines()
            if name == "graphics":
                # Upstream compares WARP then hardware in a single transcript.
                cut = expected.index("exit code 0")
                expected = (expected[cut + 1:-2] if mode else expected[:cut]) + ["[exit 0]"]
            elif name == "direct3d":
                # The launcher in PocketNT prints an extra exit status.
                if expected[-2:] != ["exit code 0", "[exit 0]"]:
                    raise SystemExit("Review the Direct3D launcher transcript")
                expected = expected[:-2] + ["[exit 0]"]
            actual = output + [f"[exit {code}]"]
            delta = list(difflib.unified_diff([s.rstrip() for s in expected], actual, lineterm="", n=1))
            if not delta:
                passed += 1
                continue
            output = delta
        elif code == "0" and any(LOCAL[name][1] in line for line in output):
            passed += 1
            continue
        failed += 1
        print(f"FAIL {label}, exit {code}", *output, sep="\n")
    if next(lines, None) != "FINISHED" or next(lines, None) is not None:
        raise SystemExit("Report is incomplete or has extra output")
    print(f"{passed} passed, {failed} failed")
    return int(failed != 0)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    actions = parser.add_subparsers(dest="action", required=True)
    actions.add_parser("build").add_argument("-j", "--jobs", type=int, default=3)
    actions.add_parser("check").add_argument("report", type=Path)
    args = parser.parse_args()
    sys.exit(build(args.jobs) if args.action == "build" else check(args.report))
