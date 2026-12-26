#!/bin/sh
# SPDX-FileCopyrightText: 2026 jerbanpls
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Build and install the SDL 3 release this project pins (version, URL and
# SHA-256: CT_SDL3_* in CMakeLists.txt), as a shared library. For CI and the
# AppImage; a normal build uses the system's SDL 3, or -DCT_SDL3_BUILD=ON.
#
#   packaging/build-sdl3.sh PREFIX [WORKDIR]
#
# Then: cmake -S . -B build -DCMAKE_PREFIX_PATH=PREFIX
#
# WORKDIR (default: a temporary one, removed at the end) keeps the download
# and the build. SDL's configure stops when the development files of an X11
# or Wayland part are missing; they are in .github/actions/sdl3/action.yml
# for Ubuntu 24.04. Environment: CMAKE, JOBS.
set -eu

[ $# -ge 1 ] || { echo "usage: build-sdl3.sh PREFIX [WORKDIR]" >&2; exit 2; }
repo=$(cd "$(dirname "$0")/.." && pwd)
prefix=$(mkdir -p "$1" && cd "$1" && pwd)
if [ $# -ge 2 ]; then
    work=$(mkdir -p "$2" && cd "$2" && pwd)
else
    work=$(mktemp -d)
    trap 'rm -rf "$work"' EXIT
fi
cmake=${CMAKE:-cmake}
jobs=${JOBS:-$(nproc)}

pin() { sed -n "s/^set(CT_SDL3_$1 \([^ )]*\))\$/\1/p" "$repo/CMakeLists.txt"; }
version=$(pin VERSION)
sha=$(pin SHA256)
[ -n "$version" ] && [ -n "$sha" ] || { echo "build-sdl3.sh: no CT_SDL3 pin in CMakeLists.txt" >&2; exit 1; }

tar="$work/SDL3-$version.tar.gz"
if [ ! -f "$tar" ]; then
    curl -fL --retry 3 -o "$tar.part" \
        "https://github.com/libsdl-org/SDL/releases/download/release-$version/SDL3-$version.tar.gz"
    mv "$tar.part" "$tar"
fi
echo "$sha  $tar" | sha256sum -c - >/dev/null || {
    echo "build-sdl3.sh: SHA-256 mismatch for $tar" >&2
    exit 1
}
rm -rf "$work/SDL3-$version" "$work/build"
tar -xzf "$tar" -C "$work"
"$cmake" -S "$work/SDL3-$version" -B "$work/build" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib \
    -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_TEST_LIBRARY=OFF
"$cmake" --build "$work/build" -j "$jobs"
"$cmake" --install "$work/build"
echo "build-sdl3.sh: SDL $version in $prefix"
