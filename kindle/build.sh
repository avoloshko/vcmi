#!/bin/sh
# Builds VCMI for Kindle (ARM hard-float, glibc): kindle/README.md.
#
#   kindle/build.sh [package]            in Docker (builds the image once)
#   kindle/build.sh --native [package]   directly, on Debian trixie with
#                                        kindle/docker/install-deps.sh run (CI)
#
# package: kindle/dist/vcmi/, the game with every library it needs.
set -e
kindle=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$kindle")
native=
if [ "$1" = --native ]; then
    native=1
    shift
fi

# FBInk (e-ink refreshes), at the revision the presenter is tested with.
FBINK_REF=bab62e96716ef978dab52048eb4d1c79a8eecfa7
if [ ! -d "$kindle/third_party/FBInk/.git" ]; then
    git clone -q https://github.com/NiLuJe/FBInk.git "$kindle/third_party/FBInk"
    git -C "$kindle/third_party/FBInk" checkout -q $FBINK_REF
    git -C "$kindle/third_party/FBInk" submodule update -q --init --recursive
fi

if [ -n "$native" ]; then
    cd "$root"
    exec sh kindle/build-inside.sh "$@"
fi
image=vcmi-kindle-build
docker image inspect $image > /dev/null 2>&1 || docker build -t $image "$kindle/docker"
docker run --rm -v "$root:/src" -w /src $image sh kindle/build-inside.sh "$@"
