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
    for library in ("libhondows.so", "libhondows_child.so", "libhondows_renderer.so", "libhondows_vulkan.so"):
        path = f"libs/arm64-v8a/{library}"
        verify_arm64(hap.read(path), 3, path)
    d3d12_host = "libs/arm64-v8a/libpw_d3d12_host.so"
    d3d12_notices = "resources/rawfile/d3d12-licenses/"
    d3d12 = os.environ.get("D3D12_LIBS")
    has_transport = b"ParallelWinD3D12ProcessV1" in hap.read("libs/arm64-v8a/libhondows_vulkan.so")
    if bool(d3d12) != has_transport:
        raise SystemExit("Unexpected D3D12 transport configuration in the Vulkan service")
    if d3d12:
        data = hap.read(d3d12_host)
        verify_arm64(data, 3, d3d12_host)
        exports = subprocess.check_output([readelf, "--dyn-syms", "--wide", "-"], input=data).decode()
        defined = {line.split()[-1] for line in exports.splitlines() if "GLOBAL" in line and "UND" not in line}
        for symbol in ("ParallelWinD3D12ProcessV1", "ParallelWinD3D12ShutdownV1", "ParallelWinD3D12PresentV1"):
            if symbol not in defined:
                raise SystemExit(f"Missing D3D12 host entry point: {symbol}")
        # Legacy hosts use readback. New hosts must expose both halves of the shared path.
        shared = {"ParallelWinD3D12GetDeviceV1", "ParallelWinD3D12PresentSharedV1"}
        if shared & defined and not shared <= defined:
            raise SystemExit("Incomplete D3D12 shared presentation exports")
        notices = Path(d3d12) / "licenses"
        for name in ("sources.json", "vkd3d-proton/COPYING", "vkd3d-proton/LICENSE"):
            if not (notices / name).is_file():
                raise SystemExit(f"Missing D3D12 notice: {name}")
        for file in notices.rglob("*"):
            if file.is_file() and hap.read(d3d12_notices + file.relative_to(notices).as_posix()) != file.read_bytes():
                raise SystemExit(f"Unexpected D3D12 notice: {file.name}")
    elif d3d12_host in hap.namelist() or any(name.startswith(d3d12_notices) for name in hap.namelist()):
        raise SystemExit("Default build contains D3D12 test files")
    zink_libraries = ("libEGL_hondows.so", "libgallium-25.0.1.so", "libc++_shared.so")
    zink = bool(os.environ.get("ZINK_LIBS"))
    if zink:
        for library in zink_libraries:
            path = f"libs/arm64-v8a/{library}"
            verify_arm64(hap.read(path), 3, path)
        for notice in ("Mesa.rst", "libdrm.txt", "LLVM.txt"):
            if not hap.read(f"resources/rawfile/zink-licenses/{notice}"):
                raise SystemExit(f"HAP is missing the Zink dependency notice: {notice}")
    elif any(name.startswith("resources/rawfile/zink-licenses/") or
             name.endswith(("/libEGL_hondows.so", "/libgallium-25.0.1.so")) for name in hap.namelist()):
        raise SystemExit("Default build contains unexpected Zink files")
    if not any(path.endswith("modules.abc") for path in hap.namelist()):
        raise SystemExit("HAP is missing compiled ArkTS code")
    for notice in ("LICENSE", "ADDITIONAL-TERMS.md"):
        path = f"resources/rawfile/pocketnt-licenses/{notice}"
        if hap.read(path) != (project / "out/pocketnt-source" / notice).read_bytes():
            raise SystemExit(f"HAP contains an unexpected PocketNT license notice: {notice}")
    guest = project / "out/guest"
    manifest = "parallelwin-vulkan.json"
    if hap.read(f"resources/rawfile/{manifest}") != (project / "graphics" / manifest).read_bytes():
        raise SystemExit("Unexpected Windows Vulkan ICD manifest")
    guest_components = {"resources/rawfile/pntshell.exe": (guest / "pntshell.exe", "COFF-ARM64", set())}
    for suffix, arch, machine in (("", "arm64", "COFF-ARM64"), ("64", "x64", "COFF-x86-64"), ("32", "x86", "COFF-i386")):
        for library, symbols in {
            "pntaudio": {"ActivateAudioInterfaceAsync", "DllGetClassObject", "DllCanUnloadNow",
                         "DriverProc", "widMessage", "wodMessage"},
            "pntd3d": {"OpenAdapter10_2"},
            "pntgl": {"DrvCreateContext", "DrvSetContext", "DrvGetProcAddress", "DrvSwapBuffers"},
            "pntsxs": {"SxsFindClrClassInformation"},
            "pntui": {"DllCanUnloadNow", "DllGetActivationFactory"},
            "pntvk": {"vk_icdNegotiateLoaderICDInterfaceVersion", "vk_icdGetInstanceProcAddr",
                      "vk_icdGetPhysicalDeviceProcAddr"},
        }.items():
            name = f"{library}{suffix}.dll"
            guest_components[f"resources/rawfile/{name}"] = (guest / name, machine, symbols)
        if zink:
            guest_components[f"resources/rawfile/opengl-{arch}.dll"] = (
                guest / f"wgl{suffix}/opengl32.dll", machine,
                set((project / "graphics/wgl.def").read_text().split("EXPORTS", 1)[1].split())
            )
    for path, (component, machine, required) in guest_components.items():
        if hap.read(path) != component.read_bytes():
            raise SystemExit(f"HAP contains an unexpected guest component: {path}")
        info = subprocess.check_output([readelf.with_name("llvm-readobj"), "--coff-exports", component], text=True)
        if f"Format: {machine}" not in info.splitlines():
            raise SystemExit(f"{component.name}: expected a {machine} image")
        names = {line.split()[1] for line in info.splitlines() if line.strip().startswith("Name: ")}
        if required - names:
            raise SystemExit(f"{component.name}: missing exports {sorted(required - names)}")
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
    ("libhondows_vulkan.so", ("HondowsVulkanRun",)),
):
    exports = subprocess.check_output([readelf, "--dyn-syms", "--wide", project / "out/native" / library], text=True)
    for symbol in symbols:
        if not any(line.endswith(" " + symbol) and "GLOBAL" in line and "UND" not in line for line in exports.splitlines()):
            raise SystemExit(f"{library}: missing native entry point {symbol}")
print("HAP, ARM64 native exports and standalone ELF verified")
