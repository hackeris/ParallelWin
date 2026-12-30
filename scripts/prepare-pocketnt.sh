#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
revision=$(<pocketnt.lock)
ref=${POCKETNT_SOURCE:-.temp/ref/PocketNT}
dst=out/pocketnt-source
mkdir -p out
exec 9>out/pocketnt-prepare.lock
flock 9
if [[ -n ${POCKETNT_SOURCE:-} ]]; then
    if ! git -C "$ref" cat-file -e "$revision^{commit}" 2>/dev/null; then
        printf 'POCKETNT_SOURCE 指定的 Git 仓库中找不到提交 %s：%s\n' "$revision" "$ref" >&2
        exit 2
    fi
else
    if [[ ! -d "$ref/.git" ]]; then
        git init -q "$ref"
        git -C "$ref" remote add origin https://github.com/everettjf/PocketNT.git
    fi
    if ! git -C "$ref" cat-file -e "$revision^{commit}" 2>/dev/null; then
        git -C "$ref" fetch --depth 1 https://github.com/everettjf/PocketNT.git "$revision"
    fi
fi
stamp=$(sha256sum scripts/prepare-pocketnt.sh pocketnt.lock patches/*.patch)
if [[ -f "$dst/.port-inputs" && $(<"$dst/.port-inputs") == "$stamp" ]]; then
    exit 0
fi
work=$(mktemp -d out/pocketnt-source.XXXXXXXX)
trap 'if [[ -n "$work" ]]; then python3 -c "import shutil,sys; shutil.rmtree(sys.argv[1])" "$work"; fi' EXIT
git -C "$ref" archive "$revision" LICENSE ADDITIONAL-TERMS.md kernel setup shell \
    driver/audio driver/common driver/glicd driver/gpu driver/sxs driver/ui driver/umd driver/vulkan \
    scripts/make_rootfs.py tests/guest |
    tar -x -C "$work"
for patch_file in patches/*.patch; do
    patch -s -d "$work" -p1 --batch --forward --fuzz=0 --no-backup-if-mismatch < "$patch_file"
done
printf '%s\n' "$stamp" > "$work/.port-inputs"
python3 - "$work" "$dst" <<'PY'
import pathlib
import shutil
import sys

source, destination = map(pathlib.Path, sys.argv[1:])
if destination.exists():
    # Copy updates in place so Ninja can rebuild with the same source directory.
    files = {path.relative_to(source) for path in source.rglob("*") if path.is_file()}
    stamp_file = pathlib.Path(".port-inputs")
    for relative in sorted(files - {stamp_file}):
        path = source / relative
        output = destination / relative
        if not output.is_file() or output.read_bytes() != path.read_bytes():
            output.parent.mkdir(parents=True, exist_ok=True)
            path.replace(output)
    for path in destination.rglob("*"):
        if path.is_file() and path.relative_to(destination) not in files:
            path.unlink()
    (source / stamp_file).replace(destination / stamp_file)
    shutil.rmtree(source)
else:
    source.rename(destination)
PY
work=
