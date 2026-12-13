#!/bin/sh
# The Kindle build's steps, run from the source root in the build
# environment (kindle/docker/install-deps.sh): by kindle/build.sh, in Docker
# or directly (--native, as CI does).
#
#   sh kindle/build-inside.sh [package]
set -e
root=$(pwd)
build=$root/kindle/build
dist=$root/kindle/dist/vcmi

# FBInk (e-ink refreshes): a static library, Kindle flavour.
if [ ! -f kindle/third_party/FBInk/Release/libfbink.a ]; then
    make -s -C kindle/third_party/FBInk staticlib KINDLE=1 MINIMAL=1 \
        CC=arm-linux-gnueabihf-gcc AR=arm-linux-gnueabihf-ar RANLIB=arm-linux-gnueabihf-ranlib \
        CFLAGS="-O2 -fPIC" > /dev/null
fi

# Only the game: no launcher, map editor, dedicated server, video (FFmpeg),
# MMAI (needs onnxruntime), Discord, tests or translations. ENABLE_EINK: the
# Kindle port.
cmake -S . -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$root/kindle/docker/armhf.cmake" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$build/install" \
    -DENABLE_MONOLITHIC_INSTALL=ON \
    -DENABLE_LAUNCHER=OFF -DENABLE_EDITOR=OFF -DENABLE_SERVER=OFF \
    -DENABLE_VIDEO=OFF -DENABLE_MMAI=OFF -DENABLE_DISCORD=OFF \
    -DENABLE_TRANSLATIONS=OFF -DENABLE_TEST=OFF -DENABLE_GITVERSION=OFF \
    -DENABLE_SDL3=OFF -DENABLE_CCACHE=OFF \
    -DENABLE_EINK=ON > /dev/null
ninja -C "$build" -j"$(nproc)"

[ "$1" = package ] || exit 0

rm -rf "$build/install"
ninja -C "$build" install > /dev/null
rm -rf "$dist"
mkdir -p "$(dirname "$dist")"
cp -a "$build/install" "$dist"
# Every shared library the game needs, plus the loader, from the same
# Debian: the Kindle runs it with this loader, whatever its own glibc is.
mkdir -p "$dist/lib"
for elf in $(find "$dist" -type f \( -name vcmiclient -o -name "*.so*" \)); do
    lddtree -l --root / "$elf" 2> /dev/null || true
done | sort -u | while read -r f; do
    case "$f" in "$root"/*) continue ;; esac
    [ -f "$f" ] && cp -L "$f" "$dist/lib/"
done
# glibc converts text encodings (Heroes 3 texts are Windows code pages)
# with modules it loads from its own build path, which the Kindle lacks:
# run.sh points GCONV_PATH here.
cp -a /usr/lib/arm-linux-gnueabihf/gconv "$dist/lib/gconv"
cp kindle/device/run.sh kindle/device/VCMI.sh "$dist/"
mkdir -p "$dist/defaults"
cp kindle/device/settings.json "$dist/defaults/settings.json"
du -sh "$dist"
