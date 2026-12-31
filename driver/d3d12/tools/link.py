"""Relink the exact Meson target with the private dispatch and C bridge.

Reuse the flags and generated IDL headers of the pinned build. The public
Vulkan and D3D12 entry points remain inaccessible outside of this library.
"""

import os
import shlex
import subprocess
import sys
from pathlib import Path

name = "libs/vkd3d/libvkd3d-proton.so.3.0.0"
root = Path(__file__).resolve().parents[1] / "host"
gp = Path(os.environ["GP_SHADER"]) if os.environ.get("GP_SHADER") else None
for spec in sys.argv[1:]:
    build = Path(spec).resolve()
    arm = build.name.startswith("arm")
    dst = Path(os.environ["PW12_OUT"]) / ("arm64" if arm else "native")
    dst.mkdir(exist_ok=True, parents=True)
    # Ninja generates a concrete compile and link graph including toolchain,
    # sysroot, include paths and every transitive shader compiler dependency.
    commands = subprocess.check_output(
        ["ninja", "-C", build, "-t", "commands", name], text=True
    ).splitlines()
    dbg = next(shlex.split(c) for c in commands if c.endswith("/debug.c") and "libvkd3d_common" in c)
    cc = dbg[: dbg.index("-MD")]
    link = shlex.split(commands[-1])

    def compile_object(flags, src, obj):
        extra = [
            "-ffile-prefix-map=" + str(root) + "=bridge",
            "-I" + str(root),
            "-I" + str(root.parent),
            "-Wno-declaration-after-statement",
        ]
        if gp:
            extra += ["-ffile-prefix-map=" + str(gp) + "=guest/vulkan", "-I" + str(gp)]
        subprocess.run(flags + extra + ["-c", str(src), "-o", str(obj)], cwd=build, check=True)

    # Reuse the shader parser already linked into vkd3d-proton.
    shader = next(shlex.split(c) for c in commands if c.endswith("/vkd3d_shader_main.c"))
    indices = dst / "texture-index.o"
    compile_object(shader[: shader.index("-MD")], root / "texture-index.c", indices)
    link[1:1] = [str(indices)]
    sources = [root / "host.c", root / "dispatch.c"]
    if gp:
        cc.append("-DPW12_USE_GP=1")
        sources.append(gp / "descriptor-spirv.c")
    sources.append(root / "host-present.c")
    for src in sources:
        obj = dst / (src.stem + ".o")
        compile_object(cc, src, obj)
        link[1:1] = [str(obj)]
    file = dst / "libpw_d3d12_host.so"
    link[link.index("-o") + 1] = str(file)
    link = [("-Wl,-soname,libpw_d3d12_host.so" if x.startswith("-Wl,-soname,") else x) for x in link]
    link[1:1] = ["-Wl,--version-script=" + str(root / "exports.map"), "-Wl,--exclude-libs,ALL"]
    if arm:
        link.insert(1, "-static-libstdc++")
    subprocess.run(link, cwd=build, check=True)
    if arm:
        file.with_suffix(".unstripped").write_bytes(file.read_bytes())
        subprocess.run(
            [Path(os.environ["OHOS_NATIVE_SDK"]) / "llvm/bin/llvm-strip", "--strip-unneeded", file],
            check=True,
        )
