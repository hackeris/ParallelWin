#!/usr/bin/env python3
"""Exercise PE loading, the ARM64 trap, and the fork-only zygote on Linux.

The tiny PE files are test fixtures. They contain no code from Windows.
"""
import argparse
import errno
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


root = Path(__file__).resolve().parents[1]
llvm = Path(os.environ["OHOS_NATIVE_SDK"]) / "llvm/bin"
kernel = root / "build/ohos/native/pocketnt"
NTDLL = """
.text
.globl LdrInitializeThunk, RtlUserThreadStart, NtTerminateProcess, KiUserExceptionDispatcher
LdrInitializeThunk:
    ldr x9, [x0, #8]
    adr x1, NtTerminateProcess
    br x9
RtlUserThreadStart:
    ret
KiUserExceptionDispatcher:
    brk #0
NtTerminateProcess:
    svc #0x55
    ret
"""
EXE = """
.text
.globl SmokeEntry
SmokeEntry:
    mov x9, x1
    mov x0, #-1
    mov w1, #42
    mrs x10, CurrentEL
    cbz x10, 1f
    mov w1, #1
1:
    br x9
"""
APISET = """
.section .apiset,"dr"
.long 6, 28, 0, 0, 28, 28, 0
"""


def pe(work, path, source, options):
    assembly = work / (path.stem + ".s")
    obj = assembly.with_suffix(".obj")
    assembly.write_text(source, encoding="ascii")
    subprocess.run([llvm / "clang", "-target", "aarch64-pc-windows-msvc", "-c", assembly, "-o", obj], check=True)
    subprocess.run([llvm / "lld-link", "/machine:arm64", f"/out:{path}", *options, obj], check=True)


def fixtures(work, guest):
    windows = guest / "Windows" / "System32"
    windows.mkdir(parents=True)
    pe(work, windows / "ntdll.dll", NTDLL, [
        "/dll", "/noentry", "/base:0x180000000", "/export:LdrInitializeThunk",
        "/export:RtlUserThreadStart", "/export:NtTerminateProcess", "/export:KiUserExceptionDispatcher",
    ])
    pe(work, windows / "apisetschema.dll", APISET, ["/dll", "/noentry"])
    pe(work, windows / "smoke.exe", EXE, ["/entry:SmokeEntry", "/subsystem:windows"])
    for name in ("C_1252.NLS", "C_437.NLS", "l_intl.nls"):
        (windows / name).write_bytes(bytes(4096))

def stage_file(source, target):
    try:
        os.link(source, target)
    except OSError as error:
        if error.errno != errno.EXDEV:
            raise
        shutil.copy2(source, target)


def run_qemu(work, linux_image, windows_root):
    options = []
    cpu, memory = "cortex-a72", "768"
    marker = "HONDOWS SMOKE PASSED"
    guest = work / "guest"
    if windows_root:
        shutil.copytree(windows_root, guest, symlinks=True, copy_function=stage_file)
        shell = root / "build/guest/pntshell.exe"
        if shell.is_file():
            target = guest / "Windows/System32/pntshell.exe"
            target.unlink(missing_ok=True)
            shutil.copy2(shell, target)
        options.append("-DHONDOWS_REAL_WINVER")
        cpu, memory = "max", "4096"
        marker = "HONDOWS REAL WINVER PASSED"
    else:
        fixtures(work, guest)
    initrd = work / "initramfs.gz"
    shutil.copy2(kernel, work / "pocketnt")
    subprocess.run([
        llvm / "clang", "--target=aarch64-linux-ohos", "--sysroot=" + str(llvm.parents[1] / "sysroot"),
        "-static", "-O2", *options, root / "tests/smoke-init.c", "-o", work / "init",
    ], check=True)
    for name in ("dev", "proc"):
        (work / name).mkdir()
    members = ["init", "pocketnt", "dev", "proc"]
    members.extend(str(path.relative_to(work)) for path in sorted((work / "guest").rglob("*")))
    members.insert(4, "guest")
    with initrd.open("wb") as output:
        with subprocess.Popen(["gzip", "-1"], stdin=subprocess.PIPE, stdout=output) as gzip:
            subprocess.run(["cpio", "--null", "-o", "-H", "newc"], cwd=work, check=True,
                           input=("\0".join(members) + "\0").encode(), stdout=gzip.stdin)
            gzip.stdin.close()
            if gzip.wait() != 0:
                raise SystemExit("initramfs compression failed")
    result = subprocess.run([
        "qemu-system-aarch64", "-M", "virt", "-cpu", cpu, "-m", memory,
        "-kernel", linux_image.resolve(), "-initrd", initrd, "-no-reboot",
        "-nodefaults", "-display", "none", "-monitor", "none", "-serial", "stdio",
        "-append", "console=ttyAMA0 rdinit=/init loglevel=3 panic=-1",
    ], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=90)
    print(result.stdout)
    if result.returncode != 0 or marker not in result.stdout:
        raise SystemExit("ARM64 Linux smoke test failed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--kernel", type=Path, help="ARM64 Linux Image for QEMU virt")
    mode.add_argument("--fixture", type=Path, help="Write a synthetic Windows root for device smoke tests")
    parser.add_argument("--windows-root", type=Path, help="A small en-US Windows ARM64 root to test winver.exe")
    args = parser.parse_args()
    if args.windows_root and not args.kernel:
        parser.error("--windows-root requires --kernel")
    work_parent = root / "out" if args.windows_root else None
    with tempfile.TemporaryDirectory(prefix="hondows-smoke-", dir=work_parent) as temp:
        work = Path(temp)
        if args.fixture:
            fixtures(work, args.fixture.resolve())
        else:
            run_qemu(work, args.kernel, args.windows_root)
