#!/usr/bin/env bash
# Builds Mesa's Zink (OpenGL on Vulkan) for HarmonyOS into build/ohos/zink: libEGL_hondows.so, libgallium and libc++_shared.so
# with their notices, from pinned libdrm and mesa-ohos sources; ohos/mesa.patch is applied to Mesa. MESA_SOURCE and LIBDRM_SOURCE
# name local checkouts with the pinned commits; otherwise the sources are fetched into .temp/ref. Needs Meson, Ninja, pkg-config
# and the HarmonyOS Native SDK. Pass the printed directory as ZINK_LIBS to build_app.sh or sign_app.sh.
#   ohos/build_zink.sh
set -euo pipefail
cd "$(dirname "$0")/.."
source ohos/environment.sh

project=$PWD
work=$project/build/ohos/zink-build
prefix=$work/prefix
cross=$work/arm64-ohos.ini
output=$project/build/ohos/zink
mkdir -p "$work" "$output"
exec 9>"$work/build.lock"
flock 9

prepare_source() {
    local name=$1 url=$2 revision=$3 source_option=$4 patch_file=${5:-}
    local source=$work/$name reference=${!source_option:-} stamp
    if [[ -n "$reference" ]]; then
        if ! git -C "$reference" cat-file -e "$revision^{commit}" 2>/dev/null; then
            printf '%s 指定的 Git 仓库中找不到提交 %s：%s\n' "$source_option" "$revision" "$reference" >&2
            exit 2
        fi
    else
        reference=$project/.temp/ref/zink-$name.git
        if [[ ! -d "$reference" ]]; then
            git init -q --bare "$reference"
        fi
        if ! git -C "$reference" cat-file -e "$revision^{commit}" 2>/dev/null; then
            git -C "$reference" fetch --depth 1 "$url" "$revision"
        fi
    fi

    stamp="$revision"
    if [[ -n "$patch_file" ]]; then
        stamp+=" $(sha256sum "$patch_file")"
    fi
    if [[ -f "$source/.hondows-source" && $(<"$source/.hondows-source") == "$stamp" ]]; then
        return
    fi

    mkdir -p "$source"
    git -C "$reference" archive "$revision" | tar -x -C "$source"
    if [[ -n "$patch_file" ]]; then
        patch -s -d "$source" -p1 --batch --forward --fuzz=0 < "$patch_file"
    fi
    printf '%s\n' "$stamp" > "$source/.hondows-source"
}

prepare_source libdrm https://gitee.com/openharmony/third_party_libdrm.git \
    bdd6856d4a488121c120237c2b7c33b17f6a1df1 LIBDRM_SOURCE
prepare_source mesa https://github.com/winehua/mesa-ohos.git \
    e975a707302d57423d5a1ccc3ab3dad473a4dc46 MESA_SOURCE ohos/mesa.patch

cat > "$cross" <<EOF
[binaries]
c = ['$OHOS_NATIVE_SDK/llvm/bin/clang', '--target=aarch64-linux-ohos', '--sysroot=$OHOS_NATIVE_SDK/sysroot']
cpp = ['$OHOS_NATIVE_SDK/llvm/bin/clang++', '--target=aarch64-linux-ohos', '--sysroot=$OHOS_NATIVE_SDK/sysroot']
ar = '$OHOS_NATIVE_SDK/llvm/bin/llvm-ar'
strip = '$OHOS_NATIVE_SDK/llvm/bin/llvm-strip'
pkg-config = 'pkg-config'

[properties]
needs_exe_wrapper = true
pkg_config_libdir = '$prefix/lib/pkgconfig'

[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
EOF

meson setup --reconfigure "$work/libdrm-out" "$work/libdrm" --cross-file "$cross" --prefix "$prefix" --libdir lib \
    -Ddefault_library=static -Dauto_features=disabled -Dtests=false -Dinstall-test-programs=false -Dbuildtype=release
meson install -C "$work/libdrm-out"
meson setup --reconfigure "$work/mesa-out" "$work/mesa" --cross-file "$cross" --prefix "$prefix" --libdir lib \
    -Dbuildtype=release -Dplatforms=[] -Degl-native-platform=surfaceless -Dgallium-drivers=zink -Dvulkan-drivers=[] \
    -Degl-lib-suffix=_hondows -Degl=enabled -Dopengl=true -Dgles1=disabled -Dgles2=disabled -Dglx=disabled \
    -Dgbm=disabled -Dglvnd=disabled -Dshared-glapi=enabled -Dshader-cache=disabled -Dllvm=disabled -Ddraw-use-llvm=false \
    -Dzstd=disabled -Dzlib=disabled -Dxmlconfig=disabled -Dexpat=disabled -Dvideo-codecs=[] -Dlibunwind=disabled \
    -Dvalgrind=disabled -Dbuild-tests=false -Dxlib-lease=disabled -Dc_link_args=-lhilog_ndk.z -Dcpp_link_args=-lhilog_ndk.z
ninja -C "$work/mesa-out" -j "${ZINK_JOBS:-12}"

install -m 755 "$work/mesa-out/src/egl/libEGL_hondows.so" \
    "$work/mesa-out/src/gallium/targets/dri/libgallium-25.0.1.so" \
    "$OHOS_NATIVE_SDK/llvm/lib/aarch64-linux-ohos/libc++_shared.so" "$output/"
"$OHOS_NATIVE_SDK/llvm/bin/llvm-strip" --strip-unneeded "$output"/{libEGL_hondows.so,libgallium-25.0.1.so}

mkdir -p "$output/licenses/mesa"
cp -R "$work/mesa/licenses/." "$output/licenses/mesa/"
install -m 644 "$work/mesa/docs/license.rst" "$output/licenses/Mesa.rst"
install -m 644 "$work/libdrm/LICENSE" "$output/licenses/libdrm.txt"
install -m 644 "$OHOS_NATIVE_SDK/llvm/NOTICE" "$output/licenses/LLVM.txt"
printf '%s\n' "$output"
