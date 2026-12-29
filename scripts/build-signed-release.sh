#!/usr/bin/env bash
# Assemble a Release HAP or APP with developer-provided signing material.
set -euo pipefail
cd "$(dirname "$0")/.."
project=$PWD
version_code=${1:-}
package_type=${2:-hap}
signing_profile=${SIGNING_PROFILE:-}
if [[ ! "$version_code" =~ ^[1-9][0-9]*$ || ! "$package_type" =~ ^(hap|app)$ ]]; then
    echo '用法：scripts/build-signed-release.sh <versionCode> [hap|app]' >&2
    exit 2
fi
if [[ ! -f "$signing_profile" ]]; then
    echo '请通过 SIGNING_PROFILE 指定可读取的签名配置文件。' >&2
    exit 2
fi
source scripts/environment.sh
signing_tool=${HAP_SIGN_TOOL:-$OHOS_NATIVE_SDK/../toolchains/lib/hap-sign-tool.jar}
if [[ ! -f "$signing_tool" ]]; then
    echo '请通过 HAP_SIGN_TOOL 指定 hap-sign-tool.jar。' >&2
    exit 2
fi
scripts/build-native.sh
scripts/build-shell.sh

# The staged build profile contains signing credentials. Keep the project private.
umask 077
mkdir -p .temp "out/$package_type"
stage=$(mktemp -d "$project/.temp/signed-release.XXXXXXXX")
trap 'python3 -c "import shutil,sys; shutil.rmtree(sys.argv[1])" "$stage"' EXIT
cp -R AppScope hvigor "$stage/"
cp build-profile.json5 hvigorfile.ts oh-package.json5 "$stage/"
mkdir -p "$stage/entry"
cp -R entry/src "$stage/entry/"
cp entry/{build-profile.json5,hvigorfile.ts,oh-package.json5,oh-package-lock.json5} "$stage/entry/"
scripts/stage-runtime.sh "$stage/entry"
if [[ -n ${ZINK_LIBS:-} ]]; then
    cp "$ZINK_LIBS"/{libEGL_hondows.so,libgallium-25.0.1.so,libc++_shared.so} "$stage/entry/libs/arm64-v8a/"
    cp -R "$ZINK_LIBS/licenses" "$stage/entry/src/main/resources/rawfile/zink-licenses"
fi

python3 - "$stage" "$signing_profile" "$version_code" <<'PY'
import json
from pathlib import Path
import re
import sys

stage = Path(sys.argv[1])
profile = Path(sys.argv[2]).resolve(strict=True)
code = int(sys.argv[3])


def load(path):
    return json.loads(re.sub(r",\s*([}\]])", r"\1", path.read_text(encoding="utf-8")))


def save(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


app = stage / "AppScope/app.json5"
data = load(app)
data["app"]["versionCode"] = code
save(app, data)

build_profile = stage / "build-profile.json5"
data = load(build_profile)
config = load(profile)
if "app" in config:
    config = next(item for item in config["app"]["signingConfigs"] if item["name"] == "default")
for key in ("storeFile", "certpath", "profile"):
    path = Path(config["material"][key]).expanduser()
    if not path.is_absolute():
        relative = profile.parent / path
        path = relative if relative.is_file() else profile.parent / path.name
    config["material"][key] = str(path.resolve(strict=True))
data["app"]["signingConfigs"] = [config]
data["app"]["products"][0]["signingConfig"] = config["name"]
save(build_profile, data)
PY

task=assembleHap
scope=module
if [[ "$package_type" == app ]]; then
    task=assembleApp
    scope=project
fi
(
    cd "$stage"
    ohpm install --all
    hvigorw "$task" --mode "$scope" -p product=default -p buildMode=release --no-daemon
)
hap="$stage/entry/build/default/outputs/default/entry-default-signed.hap"
package=$hap
if [[ "$package_type" == app ]]; then
    apps=("$stage"/build/outputs/default/*-default-signed.app)
    if [[ ${#apps[@]} -ne 1 || ! -f "${apps[0]}" ]]; then
        echo '未找到唯一的签名 APP 包。' >&2
        exit 1
    fi
    package=${apps[0]}
    hap="$stage/entry-default.hap"
    python3 - "$package" "$hap" <<'PY'
import shutil
import sys
import zipfile

with zipfile.ZipFile(sys.argv[1]) as package, package.open("entry-default.hap") as entry:
    with open(sys.argv[2], "wb") as hap:
        shutil.copyfileobj(entry, hap)
PY
fi
python3 "$project/scripts/verify-build.py" "$hap"
java -jar "$signing_tool" verify-app -inFile "$package" \
    -outCertChain "$stage/cert-chain.cer" -outProfile "$stage/provision.p7b"
python3 - "$hap" "$stage/AppScope/app.json5" "$package" <<'PY'
import json
import sys
import zipfile

with zipfile.ZipFile(sys.argv[1]) as hap:
    module = json.loads(hap.read("module.json"))
with open(sys.argv[2], encoding="utf-8") as manifest:
    expected = json.load(manifest)["app"]
app = module["app"]
if (any(app[key] != expected[key] for key in ("bundleName", "versionCode", "versionName")) or
        app["debug"] or app["buildMode"] != "release"):
    raise SystemExit("Unexpected package identity or build mode")
if sys.argv[3] != sys.argv[1]:
    permissions = {permission["name"] for permission in module["module"]["requestPermissions"]}
    if "ohos.permission.READ_PASTEBOARD" not in permissions:
        raise SystemExit("APP is missing the clipboard read permission declared for distribution")
    with zipfile.ZipFile(sys.argv[3]) as package:
        summary = json.loads(package.read("pack.info"))["summary"]["app"]
    if (summary["bundleName"] != expected["bundleName"] or
            summary["version"]["code"] != expected["versionCode"] or
            summary["version"]["name"] != expected["versionName"]):
        raise SystemExit("Unexpected APP bundle or version in pack.info")
print("Bundle, version and Release mode verified")
PY
artifact="$project/out/$package_type/ParallelWin-release-signed.$package_type"
install -m 0644 "$package" "$artifact"
printf '%s\n' "$artifact"
