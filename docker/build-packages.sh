#!/bin/sh
set -eu

workdir=$(mktemp -d)
trap 'rm -rf "$workdir"' EXIT

for arch in amd64 arm64; do
    mkdir "$workdir/source"
    tar -C /src --exclude=./.git --exclude=./build --exclude='./obj-*' \
        --exclude=./dist -cf - . | tar -C "$workdir/source" -xf -
    (
        cd "$workdir/source"
        if [ "$arch" = arm64 ]; then
            DEB_BUILD_OPTIONS="${DEB_BUILD_OPTIONS:+$DEB_BUILD_OPTIONS }nocheck" \
                dpkg-buildpackage -aarm64 -us -uc -b
        else
            dpkg-buildpackage -us -uc -b
        fi
    )
    cp "$workdir"/*.deb /out/
    rm -rf "$workdir/source" "$workdir"/*.deb

    if [ "$arch" = amd64 ]; then
        apt-get update -qq
        apt-get remove -y libgdal-dev libgstreamer-plugins-base1.0-dev \
            libgstreamer1.0-dev libonnxruntime-dev libopencv-dev
        apt-get install -y --no-install-recommends \
            libgdal-dev:arm64 libgstreamer-plugins-base1.0-dev:arm64 \
            libgstreamer1.0-dev:arm64 libonnxruntime-dev:arm64 libopencv-dev:arm64
    fi
done