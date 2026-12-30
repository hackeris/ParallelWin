#!/usr/bin/env python3
"""Build the isolated D3D12 test backend from immutable upstream revisions."""

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parent
vk = root.parent / "vkd3d"
lock = json.loads((vk / "sources.json").read_text())
parser = argparse.ArgumentParser()
parser.add_argument("--work", type=Path, required=True)
parser.add_argument("--out", type=Path, required=True)
parser.add_argument("--vkd3d-src", type=Path, default=os.getenv("VKD3D_SRC"))
parser.add_argument("--gamepunk-src", type=Path, default=os.getenv("GAMEPUNK_SRC"))
parser.add_argument("--sdk", type=Path, default=os.getenv("OHOS_NATIVE_SDK"))
parser.add_argument(
    "--fetch", action="store_true", help="fetch pinned public Git objects into the build tree"
)
parser.add_argument("--native", action="store_true", help="build Linux test library instead of OHOS")
parser.add_argument("--jobs", type=int, default=3)
args = parser.parse_args()
if args.gamepunk_src:
    print(
        "Using the optional, locally supplied GamePunk shader pass. Check permission before distributing this build.",
        file=sys.stderr,
    )
if not args.vkd3d_src and not args.fetch:
    parser.error("pass --vkd3d-src or --fetch")
if not args.native and not args.sdk:
    parser.error("set OHOS_NATIVE_SDK or pass --sdk")
if args.jobs < 1:
    parser.error("jobs must be positive")
out = args.work.resolve()
product = args.out.resolve()
out.mkdir(parents=True, exist_ok=True)
env = dict(os.environ)
env.pop("GP_SHADER", None)
env.update(PW12_OUT=str(out))


def run(*cmd, cwd=None):
    subprocess.run([str(x) for x in cmd], cwd=cwd, env=env, check=True)


def git_path(repo, entry):
    rev = entry["revision"]
    if (
        repo
        and (repo / ".git").exists()
        and subprocess.run(
            ["git", "-C", repo, "cat-file", "-e", rev + "^{commit}"], stderr=subprocess.DEVNULL
        ).returncode
        == 0
    ):
        return repo
    if not args.fetch:
        sys.exit("revision %s missing from %s. Initialize its submodules or pass --fetch." % (rev, repo))
    cache = out / "git-cache" / rev
    if not cache.exists():
        cache.parent.mkdir(exist_ok=True)
        run("git", "init", "--bare", cache)
    if subprocess.run(
        ["git", "-C", cache, "cat-file", "-e", rev + "^{commit}"], stderr=subprocess.DEVNULL
    ).returncode:
        run("git", "-C", cache, "fetch", "--no-tags", "--depth=1", entry["url"], rev)
    return cache


def materialize(entry, dest):
    src = git_path(args.vkd3d_src / entry["path"] if args.vkd3d_src else None, entry)
    dest.mkdir(exist_ok=True, parents=True)
    with subprocess.Popen(
        ["git", "-C", src.resolve(), "archive", "--format=tar", entry["revision"]], stdout=subprocess.PIPE
    ) as child:
        with tarfile.open(fileobj=child.stdout, mode="r|") as archive:
            archive.extractall(dest, filter="data")
        if child.wait():
            sys.exit("git archive failed for " + entry["url"])


patches = sorted(vk.glob("*.patch"))
if args.gamepunk_src:
    gp = args.gamepunk_src.resolve()
    for name, digest in lock["optional-gamepunk"]["sha256"].items():
        if hashlib.sha256((gp / name).read_bytes()).hexdigest() != digest:
            sys.exit("GamePunk mismatch: " + name)
    env["GP_SHADER"] = str(gp / "guest/vulkan")
    patches = [p for p in patches if not p.name.startswith("0003-")]
snapshot = hashlib.sha256(
    b"content-v3" + (vk / "sources.json").read_bytes() + b"".join(p.read_bytes() for p in patches)
).hexdigest()[:16]
base = out / ("vkd3d-" + snapshot)
src = base / "src"
base.mkdir(exist_ok=True)
# A failed or interrupted fetch must never become a cached input.
if not src.exists():
    with tempfile.TemporaryDirectory(dir=base, prefix="extract-") as tmp:
        staged = Path(tmp) / "source"
        for entry in lock["vkd3d-proton"]["repositories"]:
            materialize(entry, staged / entry["path"])
        for patch in patches:
            run("patch", "-p1", "--batch", "--forward", "--fuzz=0", "-i", patch, cwd=staged)
        staged.rename(src)
(out / "vkd3d-source").write_text(str(src) + "\n")
licenses = product / "licenses"
for entry in lock["vkd3d-proton"]["repositories"]:
    path = entry["path"]
    target = licenses / "vkd3d-proton" / path
    target.mkdir(parents=True, exist_ok=True)
    for name in entry["licenses"]:
        source = src / path / name
        if source.is_dir():
            shutil.copytree(source, target / name, dirs_exist_ok=True)
        else:
            shutil.copyfile(source, target / name)
# dxil-spirv vendors the decoder and the SPIR-V writer directly. These
# components carry their copyright and redistribution terms in source files.
notices = []
base_sources = src / "subprojects/dxil-spirv/third_party"
for component in ("bc-decoder", "glslang-spirv"):
    for file in sorted((base_sources / component).iterdir()):
        if file.suffix not in (".cpp", ".h"):
            continue
        text = file.read_text()
        if text.startswith("/*"):
            header = text[: text.index("*/") + 2]
        else:
            lines = []
            for line in text.splitlines():
                if not line.startswith("//"):
                    break
                lines.append(line)
            header = "\n".join(lines)
        if "copyright" not in header.lower():
            sys.exit(f"Missing source notice in {file.name}")
        notices.append(file.relative_to(src).as_posix() + "\n" + header)
(licenses / "third-party.txt").write_text("\n\n".join(notices) + "\n")
if not args.native:
    llvm_notice = args.sdk / "llvm/NOTICE"
    if llvm_notice.is_file():
        shutil.copyfile(llvm_notice, licenses / "LLVM-NOTICE.txt")
shutil.copyfile(vk / "sources.json", licenses / "sources.json")
shutil.copyfile(vk / "NOTICE.md", licenses / "NOTICE.md")
(licenses / "profile.json").write_text(
    json.dumps(
        {
            "build": snapshot,
            "patches": [p.name for p in patches],
            "optionalGamePunk": bool(args.gamepunk_src),
        },
        indent=2,
    )
    + "\n"
)
wid = shutil.which("widl") or shutil.which("x86_64-w64-mingw32-widl")
if not wid:
    sys.exit("The Wine IDL compiler widl is required.")
tools = base / "tools"
tools.mkdir(exist_ok=True)
wrapper = tools / "widl"
if wrapper.is_symlink() and wrapper.resolve() != Path(wid).resolve():
    wrapper.unlink()
if not wrapper.exists():
    wrapper.symlink_to(Path(wid).resolve())
env["PATH"] = str(tools) + os.pathsep + env["PATH"]
build = base / ("native" if args.native else "arm64")
config = []
if not args.native:
    sdk = args.sdk.resolve()
    env["OHOS_NATIVE_SDK"] = str(sdk)
    cc = sdk / "llvm/bin"
    sysroot = sdk / "sysroot"
    if not (cc / "clang").exists():
        sys.exit("No clang found under the specified OHOS native SDK.")
    ini = base / "ohos.ini"
    cross = f"""[binaries]
c = '{cc}/clang'
cpp = '{cc}/clang++'
ar = '{cc}/llvm-ar'
ranlib = '{cc}/llvm-ranlib'
strip = '{cc}/llvm-strip'
widl = '{tools}/widl'
[properties]
needs_exe_wrapper = true
[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'armv8-a'
endian = 'little'
[built-in options]
c_args = ['--target=aarch64-linux-ohos','--sysroot={sysroot}','-ffixed-x18','-ffile-prefix-map={base}=vkd3d']
cpp_args = ['--target=aarch64-linux-ohos','--sysroot={sysroot}','-ffixed-x18','-ffile-prefix-map={base}=vkd3d']
c_link_args = ['--target=aarch64-linux-ohos','--sysroot={sysroot}']
cpp_link_args = ['--target=aarch64-linux-ohos','--sysroot={sysroot}']
"""
    if not ini.exists() or ini.read_text() != cross:
        ini.write_text(cross)
    config = ["--cross-file", ini]
if not (build / "build.ninja").exists():
    run(
        "meson",
        "setup",
        build,
        src,
        *config,
        "-Dbuildtype=release",
        "-Doptimization=2",
        "-Denable_d3d12=false",
        "-Dpw12_build_id=" + snapshot,
        "-Denable_trace=false",
        "--wrap-mode=nodownload",
    )
run("ninja", "-j", args.jobs, "-C", build, "libs/vkd3d/libvkd3d-proton.so.3.0.0")
run(sys.executable, root / "link.py", build)

folder = "native" if args.native else "arm64"
library = "libpw_d3d12_host.so"
target = product / ("native" if args.native else "arm64-v8a")
target.mkdir(exist_ok=True, parents=True)
shutil.copyfile(out / folder / library, target / library)
