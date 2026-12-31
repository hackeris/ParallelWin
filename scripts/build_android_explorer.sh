#!/usr/bin/env bash
# Build the PocketNT comparison app with the portable Explorer startup probes.
set -euo pipefail
cd "$(dirname "$0")/.."
project=$PWD
# The comparison app is built from the upstream revision the legacy patch
# series was made against; the probe patches themselves live on legacy/main.
legacy=${PARALLELWIN_LEGACY:-legacy/main}
revision=$(git show "$legacy:pocketnt.lock")
source_dir=${POCKETNT_SOURCE:-.}
sdk=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}
: "${sdk:?Set ANDROID_HOME or ANDROID_SDK_ROOT to the Android SDK}"
if ! git -C "$source_dir" cat-file -e "$revision^{commit}" 2>/dev/null; then
    echo "Set POCKETNT_SOURCE to a Git checkout containing $revision" >&2
    exit 2
fi

mkdir -p "$project/build"
stage=$(mktemp -d "$project/build/android-explorer.XXXXXXXX")
trap 'python3 -c "import shutil,sys; shutil.rmtree(sys.argv[1])" "$stage"' EXIT
git -C "$source_dir" archive "$revision" | tar -x -C "$stage"

# On Android, syscalls enter the original PocketNT dispatcher through SIGSYS.
# Share the phase probes and adapt only the call counter at that entry point.
python3 - "$stage" "$legacy" <<'PY'
from pathlib import Path
import re
import subprocess
import sys

stage = Path(sys.argv[1])
legacy = sys.argv[2]

def legacy_patch(filename):
    return subprocess.check_output(["git", "show", f"{legacy}:patches/{filename}"], text=True)

def extract_sections(filename, destination, paths):
    source = legacy_patch(filename)
    sections = re.split(r"(?=^diff --git )", source, flags=re.MULTILINE)
    selected = [section for section in sections
                if any(section.startswith(f"diff --git a/kernel/src/{path} ") for path in paths)]
    if len(selected) != len(paths):
        raise SystemExit(f"Could not find all portable probes in {filename}")
    (stage / destination).write_text("".join(selected))


source = legacy_patch("0041-explorer-startup-timeline.patch")
patch = re.split(r"(?=^diff --git )", source, flags=re.MULTILINE)
(stage / "android-timeline.patch").write_text(
    "".join(section for section in patch if not section.startswith("diff --git a/kernel/src/syscall.cpp "))
)
breakdown = legacy_patch("0044-measure-explorer-activation-and-image-loading.patch")
# Android returns a failed shared-view mapping to the caller as well.
shared_result = "        if (nt_success(s)) return s;"
(stage / "android-breakdown.patch").write_text(
    breakdown.replace("-" + shared_result, "-        return s;")
             .replace("+" + "    " + shared_result, "+            return s;")
)
extract_sections("0045-measure-explorer-slow-services.patch", "android-slow.patch",
                 {"explorer_startup.hpp", "registry.cpp"})
extract_sections("0051-profile-image-copy-and-startup-services.patch", "android-journal.patch",
                 {"registry.cpp"})
extract_sections("0053-trace-worker-and-window-surface-setup.patch", "android-worker.patch",
                 {"main.cpp", "win32k/dc.cpp", "win32k/window.cpp"})
extract_sections("0075-profile-explorer-rpc-and-cpu-usage.patch", "android-usage.patch",
                 {"explorer_startup.hpp", "nt/alpc.cpp", "win32k/window.cpp"})
extract_sections("0080-profile-workstation-service-startup.patch", "android-workstation.patch",
                 {"explorer_startup.hpp", "nt/pipe.cpp", "win32k/host.cpp"})
path = stage / "kernel/src/image.cpp"
source = path.read_text()
for old, new in (
    ("    if (!full_pread(sec.fd, image, std::min<u32>(img.size_of_headers, img.file_size), 0)) return false;",
     """    const bool measure = startup_services_enabled();
    {
        StartupSpan headers("image-header-read", measure);
        if (!full_pread(sec.fd, image, std::min<u32>(img.size_of_headers, img.file_size), 0)) return false;
    }"""),
    ("        if (raw && sc.raw_off && !full_pread(sec.fd, image + sc.va, raw, sc.raw_off)) return false;",
     """        if (raw && sc.raw_off) {
            char bytes[24]{};
            if (measure) std::snprintf(bytes, sizeof bytes, "%u", raw);
            StartupSpan read("image-source-read", measure, bytes);
            if (!full_pread(sec.fd, image + sc.va, raw, sc.raw_off)) return false;
        }"""),
):
    if source.count(old) != 1:
        raise SystemExit("Update the Android image IO probe for the new PocketNT loader")
    source = source.replace(old, new)
path.write_text(source)

path = stage / "kernel/src/nt/pipe.cpp"
source = path.read_text()
include = '#include "../file.hpp"'
request = "        win32k::want_workstation();"
if source.count(include) != 1 or source.count(request) != 1:
    raise SystemExit("Update the Android probe for the new Workstation pipe path")
path.write_text(source.replace(include, '#include "../explorer_startup.hpp"\n' + include).replace(
    request, '        StartupSpan start("workstation-pipe", startup_services_enabled());\n' + request
))
path = stage / "kernel/src/trap.cpp"
source = path.read_text()
source, used = re.subn(r'(?m)^        regs\[32\] = g_ntdll\.LdrInitializeThunk;\n',
    '''        regs[32] = g_ntdll.LdrInitializeThunk;
        if (startup_services_enabled() && th->tid == process().main_tid &&
            startup_program(process().image_path, process().command_line)) startup_usage_checkpoint("guest-entry");
''', source)
if used != 1 or source.count('#include "log.hpp"') != 1:
    raise SystemExit("Update the Android probe for the new PocketNT guest entry")
path.write_text(source.replace('#include "log.hpp"', '#include "log.hpp"\n#include "explorer_startup.hpp"'))
path = stage / "kernel/src/syscall.cpp"
source = path.read_text()
for line, insertion in (
    ('#include "syscall.hpp"', '\n#include "explorer_startup.hpp"'),
    ("void dispatch_syscall(u32 ssn, Call& c) {", "\n    StartupSyscall startup(ssn, false);"),
    ("    if (!c.replaced) c.x(0) = r;", "\n    startup.complete();"),
):
    if source.count(line) != 1:
        raise SystemExit(f"Update the Android probe for the new PocketNT dispatcher ({line})")
    source = source.replace(line, line + insertion)
needle = "        r = s.fn(c);"
if source.count(needle) != 1:
    raise SystemExit("Could not find the Android service body for the startup probe")
source = source.replace(needle, '''        static const bool trace_startup_process = startup_services_enabled() &&
            (startup_program(process().image_path, process().command_line) ||
             startup_image_is(process().image_path, u"pntshell.exe"));
        StartupSpan service("slow-service", trace_startup_process, s.name);
        r = s.fn(c);
        service.finish(5000000);''')
path.write_text(source)

# With this private directory the test device has the same C/D layout.
# The comparison never needs a grant to inspect the user's external files.
path = stage / "app/src/com/pocketnt/app/Kernel.java"
source = path.read_text()
original = '''        driveD = Older.mayUseFiles(ctx);
        if (driveD) {
            cmd.add("--drive");
            cmd.add("D=" + WindowsFiles.storage() + "=" + ctx.getString(R.string.phone));
        }'''
comparison = '''        File testDrive = new File(ctx.getFilesDir(), "explorer-probe-drive-d");
        driveD = testDrive.isDirectory() || Older.mayUseFiles(ctx);
        if (driveD) {
            cmd.add("--drive");
            cmd.add(testDrive.isDirectory() ? "D=" + testDrive + "=下载"
                    : "D=" + WindowsFiles.storage() + "=" + ctx.getString(R.string.phone));
        }'''
if source.count(original) != 1:
    raise SystemExit("Update the Android probe for the new PocketNT drive setup")
path.write_text(source.replace(original, comparison))
PY
patch -d "$stage" -p1 --batch --no-backup-if-mismatch < "$stage/android-timeline.patch"
patch -d "$stage" -p1 --batch --no-backup-if-mismatch < "$stage/android-breakdown.patch"
for phases in slow journal worker; do
    patch -d "$stage" -p1 --batch --fuzz=0 --no-backup-if-mismatch < "$stage/android-$phases.patch"
done
patch -d "$stage" -p1 --batch --fuzz=0 --no-backup-if-mismatch \
    < <(git show "$legacy:patches/0056-profile-window-procedures-and-surface-sizes.patch")
patch -d "$stage" -p1 --batch --fuzz=0 --no-backup-if-mismatch < "$stage/android-usage.patch"
patch -d "$stage" -p1 --batch --fuzz=0 --no-backup-if-mismatch < "$stage/android-workstation.patch"

platform=$(printf '%s\n' "$sdk"/platforms/android-* | sort -V | tail -n 1)
javap=${JAVA_HOME:+$JAVA_HOME/bin/}javap
if ! "$javap" -classpath "$platform/android.jar" android.view.View | grep 'POINTER_CAPTURE_MODE_ABSOLUTE' >/dev/null; then
    # Older SDKs can build the measurement APK with ordinary pointer capture.
    sed -i 's/panel\.requestPointerCapture(View\.POINTER_CAPTURE_MODE_ABSOLUTE)/panel.requestPointerCapture()/' \
        "$stage/app/src/com/pocketnt/app/PanelActivity.java"
fi

if [[ -n ${ZIG:-} ]]; then
    zig=$(realpath "$ZIG")
    mkdir "$stage/tools"
    ln -s "$zig" "$stage/tools/zig"
    export PATH="$stage/tools:$PATH"
fi
command -v zig >/dev/null
export ANDROID_HOME="$sdk"
export POCKETNT_APP_ID=${POCKETNT_APP_ID:-com.pocketnt.app.explorerprobe}
bash "$stage/scripts/build_apk.sh"
install -m 0644 "$stage/build-apk/PocketNT.apk" "$project/build/PocketNT-Explorer.apk"
printf '%s\n' "$project/build/PocketNT-Explorer.apk"
