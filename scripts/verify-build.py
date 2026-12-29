#!/usr/bin/env python3
"""Verify the HAP payload and the native standalone tools."""
import os
from pathlib import Path
import struct
import subprocess
import sys
import zipfile

project = Path(__file__).resolve().parent.parent
readelf = Path(os.environ["OHOS_NATIVE_SDK"]) / "llvm/bin/llvm-readelf"


def verify_arm64(data, kind, name):
    if data[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<HH", data, 16) != (kind, 183):
        raise SystemExit(f"{name}: expected little-endian ARM64 ELF type {kind}")


with zipfile.ZipFile(sys.argv[1]) as hap:
    for library in ("libhondows.so", "libhondows_child.so", "libhondows_renderer.so"):
        path = f"libs/arm64-v8a/{library}"
        verify_arm64(hap.read(path), 3, path)
    zink_libraries = ("libEGL_hondows.so", "libgallium-25.0.1.so", "libc++_shared.so")
    if os.environ.get("ZINK_LIBS") or f"libs/arm64-v8a/{zink_libraries[0]}" in hap.namelist():
        for library in zink_libraries:
            path = f"libs/arm64-v8a/{library}"
            verify_arm64(hap.read(path), 3, path)
        for notice in ("Mesa.rst", "libdrm.txt", "LLVM.txt"):
            if not hap.read(f"resources/rawfile/zink-licenses/{notice}"):
                raise SystemExit(f"HAP is missing the Zink dependency notice: {notice}")
    if not any(path.endswith("modules.abc") for path in hap.namelist()):
        raise SystemExit("HAP is missing compiled ArkTS code")
    for notice in ("LICENSE", "ADDITIONAL-TERMS.md"):
        path = f"resources/rawfile/pocketnt-licenses/{notice}"
        if hap.read(path) != (project / "out/pocketnt-source" / notice).read_bytes():
            raise SystemExit(f"HAP contains an unexpected PocketNT license notice: {notice}")
    guest_components = {
        f"resources/rawfile/{name}": project / "out/guest" / name
        for name in ("pntshell.exe", "pntd3d.dll", "pntd3d64.dll", "pntd3d32.dll",
                     "pntsxs.dll", "pntsxs64.dll", "pntsxs32.dll")
    }
    guest_components.update({
        "resources/rawfile/opengl-arm64.dll": project / "out/guest/wgl/opengl32.dll",
        "resources/rawfile/opengl-x64.dll": project / "out/guest/wgl64/opengl32.dll",
        "resources/rawfile/opengl-x86.dll": project / "out/guest/wgl32/opengl32.dll",
    })
    for path, component in guest_components.items():
        if hap.read(path) != component.read_bytes():
            raise SystemExit(f"HAP contains an unexpected guest component: {path}")
    for name in ("pntd3d32.dll", "pntsxs32.dll", "opengl-x86.dll"):
        data = hap.read(f"resources/rawfile/{name}")
        offset, = struct.unpack_from("<I", data, 0x3C)
        if data[:2] != b"MZ" or data[offset:offset + 6] != b"PE\0\0\x4c\x01":
            raise SystemExit(f"{name}: expected an x86 PE image")
    for path in hap.namelist():
        if path not in guest_components and path.lower().endswith((".wim", ".esd", ".iso", ".dll", ".exe")):
            raise SystemExit(f"unexpected guest payload: {path}")

for tool in ("pocketnt", "pntsetup"):
    binary = project / "out/native" / tool
    verify_arm64(binary.read_bytes(), 2, tool)
    segments = subprocess.check_output([readelf, "-l", binary], text=True)
    if "INTERP" in segments:
        raise SystemExit(f"{tool}: expected a standalone static binary")

for library, symbols in (
    ("libhondows_child.so", ("HondowsSession", "HondowsInstall", "HondowsInspectImage",
                            "NativeChildProcess_OnConnect", "NativeChildProcess_MainProc")),
    ("libhondows_renderer.so", ("HondowsRendererProbe", "HondowsRendererRun", "HondowsRendererInfo")),
):
    exports = subprocess.check_output([readelf, "--dyn-syms", "--wide", project / "out/native" / library], text=True)
    for symbol in symbols:
        if not any(line.endswith(" " + symbol) and "GLOBAL" in line and "UND" not in line for line in exports.splitlines()):
            raise SystemExit(f"{library}: missing native entry point {symbol}")
print("HAP, ARM64 native exports and standalone ELF verified")
