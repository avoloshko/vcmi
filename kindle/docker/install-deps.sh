#!/bin/sh
# Installs what the Kindle build needs on Debian trixie (amd64 or arm64):
# the ARM hard-float cross compiler and every VCMI dependency as Debian's
# prebuilt armhf packages. Used by kindle/docker/Dockerfile and by CI.
set -e
dpkg --add-architecture armhf
apt-get update
DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    crossbuild-essential-armhf make cmake ninja-build pkgconf python3 file ca-certificates git zip \
    pax-utils patchelf \
    libsdl2-dev:armhf libsdl2-image-dev:armhf libsdl2-ttf-dev:armhf libsdl2-mixer-dev:armhf \
    libboost-dev:armhf libboost-filesystem-dev:armhf libboost-program-options-dev:armhf \
    libboost-iostreams-dev:armhf libboost-locale-dev:armhf libboost-thread-dev:armhf \
    libtbb-dev:armhf libluajit-5.1-dev:armhf libminizip-dev:armhf libsquish-dev:armhf \
    libfmt-dev:armhf libcurl4-openssl-dev:armhf liblzma-dev:armhf zlib1g-dev:armhf
rm -rf /var/lib/apt/lists/*
