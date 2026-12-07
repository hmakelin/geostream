#!/bin/sh
set -eu

repo_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
output_dir=${1:-"$repo_dir/dist/deb"}
mkdir -p "$output_dir"
output_dir=$(CDPATH= cd -- "$output_dir" && pwd)

docker build --platform linux/amd64 \
    -f "$repo_dir/docker/Dockerfile.deb-builder" \
    -t geostream-deb-builder \
    "$repo_dir"

docker run --rm --platform linux/amd64 \
    -v "$repo_dir:/src:ro" \
    -v "$output_dir:/out" \
    geostream-deb-builder

printf 'Debian packages are in %s\n' "$output_dir"