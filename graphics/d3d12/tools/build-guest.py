#!/usr/bin/env python3
"""Build application-local Windows components and public COM tests."""

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tarfile
import urllib.request
from pathlib import Path

tools = Path(__file__).resolve().parent
module = tools.parent
guest = module / "guest"
tests = module.parents[1] / "tests/d3d12"
parser = argparse.ArgumentParser()
parser.add_argument("--work", type=Path, required=True)
parser.add_argument("--out", type=Path, required=True)
args = parser.parse_args()
work = args.work.resolve()
out = args.out.resolve()
work.mkdir(exist_ok=True, parents=True)
env = dict(os.environ)
env["PYTHONDONTWRITEBYTECODE"] = "1"
if env.get("ZIG"):
    tool = shutil.which(env["ZIG"])
    if not tool:
        sys.exit("ZIG must point to an executable.")
    zig = [str(Path(tool).resolve())]
elif shutil.which("zig"):
    zig = ["zig"]
else:
    zig = [sys.executable, "-m", "ziglang"]


def zig_output(arg):
    return subprocess.check_output(zig + [arg], text=True).strip()


if zig_output("version") != "0.17.0":
    sys.exit("D3D12 test DLLs need Zig 0.17.0.")
libdir = re.search(r'\.lib_dir\s*=\s*"([^"]+)"', zig_output("env"))
if not libdir:
    sys.exit("Unable to locate the Zig Windows headers.")
env["PW_SDK"] = str(Path(libdir.group(1)).resolve() / "libc/include/any-windows-any")
env["PW_GUEST"] = str(guest)
env["VKD3D_SRC"] = (work / "vkd3d-source").read_text().strip()
env["PW_TESTS"] = str(tests)
protocol = Path(env["POCKETNT_SOURCE"]).resolve() / "driver/common"


def run(*cmd):
    subprocess.run([str(x) for x in cmd], cwd=work, env=env, check=True)


def find_dxc():
    if env.get("DXC"):
        path = shutil.which(env["DXC"])
        if not path:
            sys.exit("DXC does not point to an executable.")
        return str(Path(path).resolve())
    if platform.system() != "Linux" or platform.machine() != "x86_64":
        sys.exit("Set DXC to a local DirectX Shader Compiler executable.")
    data = json.loads((module / "vkd3d/sources.json").read_text())["dxc-linux-x86_64"]
    package = Path(env["DXC_ARCHIVE"]) if "DXC_ARCHIVE" in env else work / "dxc.tar.gz"
    if not package.is_file() and "DXC_ARCHIVE" not in env:
        temp = work / "compiler-download.part"
        with urllib.request.urlopen(data["url"], timeout=120) as source, temp.open("wb") as target:
            shutil.copyfileobj(source, target)
        if hashlib.sha256(temp.read_bytes()).hexdigest() != data["sha256"]:
            sys.exit("DXC download does not match the expected release hash.")
        temp.replace(package)
    if hashlib.sha256(package.read_bytes()).hexdigest() != data["sha256"]:
        sys.exit("DXC archive does not match the expected release hash.")
    compiler = work / "compiler"
    with tarfile.open(package, mode="r:gz") as src:
        src.extractall(compiler, filter="data")
    return str(compiler / "bin/dxc")


env["DXC"] = find_dxc()
run(sys.executable, tools / "generate.py")
run(sys.executable, tools / "fixture.py")
for cpu in ("aarch64", "x86_64"):
    target = out / cpu
    target.mkdir(parents=True, exist_ok=True)
    common = [
        "-target",
        cpu + "-windows-gnu",
        "-O2",
        "-Wno-pragma-pack",
        "-I" + str(work),
        "-I" + str(module),
        "-I" + str(protocol),
    ]
    cpp = ["-std=c++20", "-fno-exceptions", "-fno-rtti", "-fms-extensions", *common]
    obj = work / ("transport-" + cpu + ".obj")
    run(*zig, "c++", *cpp, "-c", guest / "transport.cpp", "-o", obj)
    run(
        *zig,
        "cc",
        "-std=gnu11",
        *common,
        "-shared",
        "-s",
        guest / "d3d12.c",
        guest / "d3d12.def",
        obj,
        "-o",
        target / "d3d12.dll",
        "-luuid",
    )
    run(
        *zig,
        "c++",
        *cpp,
        "-s",
        "-shared",
        guest / "dxgi.cpp",
        guest / "dxgi.def",
        "-lgdi32",
        "-luser32",
        "-luuid",
        "-o",
        target / "dxgi.dll",
    )
    for name, flags in [("pw12.exe", []), ("pw12-draw.exe", ["-DTEST_PIPELINES"])]:
        run(
            *zig,
            "cc",
            "-std=gnu11",
            *common,
            *flags,
            "-s",
            tests / "smoke.c",
            "-o",
            target / name,
            "-luuid",
        )
    run(
        *zig,
        "c++",
        *cpp,
        "-s",
        tests / "flip.cpp",
        "-luser32",
        "-lgdi32",
        "-luuid",
        "-ld3d12",
        "-ldxgi",
        "-o",
        target / "flip.exe",
    )
