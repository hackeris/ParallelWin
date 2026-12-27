#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/environment.sh

project=$PWD
work=$project/.temp/ref/mesa-ohos-build
prefix=$work/prefix
cross=$work/arm64-ohos.ini
output=$project/out/zink
mkdir -p "$work" "$output"
exec 9>"$work/build.lock"
flock 9

prepare_source() {
    local name=$1 url=$2 revision=$3 patch_file=${4:-}
    local source=$work/$name cache=$project/.temp/ref/zink-$name.git stamp
    stamp="$revision"
    if [[ -n "$patch_file" ]]; then
        stamp+=" $(sha256sum "$patch_file")"
    fi
    if [[ -f "$source/.hondows-source" && $(<"$source/.hondows-source") == "$stamp" ]]; then
        return
    fi

    if [[ ! -d "$cache" ]]; then
        git init -q --bare "$cache"
    fi
    if ! git --git-dir="$cache" cat-file -e "$revision^{commit}" 2>/dev/null; then
        git --git-dir="$cache" fetch --depth 1 "$url" "$revision"
    fi

    mkdir -p "$source"
    git --git-dir="$cache" archive "$revision" | tar -x -C "$source"
    if [[ -n "$patch_file" ]]; then
        patch -s -d "$source" -p1 --batch --forward --fuzz=0 < "$patch_file"
    fi
    printf '%s\n' "$stamp" > "$source/.hondows-source"
}

prepare_source libdrm https://gitee.com/openharmony/third_party_libdrm.git \
    bdd6856d4a488121c120237c2b7c33b17f6a1df1
prepare_source mesa https://github.com/winehua/mesa-ohos.git \
    e975a707302d57423d5a1ccc3ab3dad473a4dc46 graphics/mesa-ohos.patch

cat > "$cross" <<EOF
[binaries]
c = ['$HONDOWS_NDK/llvm/bin/clang', '--target=aarch64-linux-ohos', '--sysroot=$HONDOWS_NDK/sysroot']
cpp = ['$HONDOWS_NDK/llvm/bin/clang++', '--target=aarch64-linux-ohos', '--sysroot=$HONDOWS_NDK/sysroot']
ar = '$HONDOWS_NDK/llvm/bin/llvm-ar'
strip = '$HONDOWS_NDK/llvm/bin/llvm-strip'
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
ninja -C "$work/mesa-out" -j "${HONDOWS_ZINK_JOBS:-12}"

install -m 755 "$work/mesa-out/src/egl/libEGL_hondows.so" \
    "$work/mesa-out/src/gallium/targets/dri/libgallium-25.0.1.so" \
    "$HONDOWS_NDK/llvm/lib/aarch64-linux-ohos/libc++_shared.so" "$output/"
"$HONDOWS_NDK/llvm/bin/llvm-strip" --strip-unneeded "$output"/{libEGL_hondows.so,libgallium-25.0.1.so}

mkdir -p "$output/licenses/mesa"
cp -R "$work/mesa/licenses/." "$output/licenses/mesa/"
install -m 644 "$work/mesa/docs/license.rst" "$output/licenses/Mesa.rst"
install -m 644 "$work/libdrm/LICENSE" "$output/licenses/libdrm.txt"
install -m 644 "$HONDOWS_NDK/llvm/NOTICE" "$output/licenses/LLVM.txt"
printf '%s\n' "$output"
