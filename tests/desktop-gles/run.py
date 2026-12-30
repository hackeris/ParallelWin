#!/usr/bin/env python3
"""Exercise native desktop presentation using Mesa and a virtual X11 display."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
WRAPPERS = (
    "eglCreateWindowSurface", "eglSwapBuffers", "glTexSubImage2D", "eglQueryAPI", "eglChooseConfig",
    "eglCreateContext", "eglMakeCurrent", "eglSwapInterval", "eglDestroySurface", "eglQuerySurface",
    "glGetIntegerv", "glCreateShader", "glCheckFramebufferStatus", "glTexStorage2D",
    "glMapBufferRange", "glClientWaitSync",
)


def pkg_config(*args):
    return subprocess.check_output(["pkg-config", *args], text=True).strip()


def main():
    native = ROOT / "native"
    common = ROOT / "out/pocketnt-source/driver/common"
    if not common.is_dir():
        raise SystemExit("Prepare the patched source with scripts/prepare-pocketnt.sh first")
    libs = shlex.split(pkg_config("--cflags", "--libs", "x11", "egl", "glesv2", "libuv"))
    libdir = pkg_config("--variable=libdir", "egl")
    with tempfile.TemporaryDirectory(dir=ROOT / "out", prefix="test-desktop-gles-") as temp:
        exe = Path(temp) / "desktop-gles"
        env = dict(os.environ, TMPDIR=temp, EGL_PLATFORM="x11", MESA_SHADER_CACHE_DISABLE="true",
                   LIBGL_ALWAYS_SOFTWARE="1")
        if libdir:
            env["LD_LIBRARY_PATH"] = os.pathsep.join(filter(None, [libdir, env.get("LD_LIBRARY_PATH")]))
        cmd = [
            os.environ.get("CXX", "c++"), "-std=c++20", "-pthread", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-sign-compare",
            "-I", HERE / "mock", "-I", common, "-I", native / "host", "-I", native / "audio",
            HERE / "desktop-gles.cpp", native / "host/desktop_gl.cpp", "-o", exe, *libs,
            *("-Wl,--wrap=" + name for name in WRAPPERS),
        ]
        subprocess.run(cmd, cwd=temp, check=True)
        subprocess.run(["xvfb-run", "-a", "--server-args=-screen 0 3220x3220x24", exe],
                       env=env, cwd=temp, check=True)


if __name__ == "__main__":
    main()
