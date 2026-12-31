#!/bin/sh
# Builds the Motif library, for one macOS CPU, from its source archive.
# CMake runs this once per CPU when BUILD_OPENZINC_MOTIF is on.
#
# Usage: build_motif.sh <motif archive> <arm64|x86_64> <work folder> <install folder> <X11 folder>
set -e
archive=$1 cpu=$2 work=$3 prefix=$4 x11=$5

rm -rf "$work" "$prefix"
mkdir -p "$work"
tar -xzf "$archive" -C "$work" --strip-components 1
cd "$work"

# Only the system's own tools and libraries: Homebrew's have a single CPU
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH
[ "$cpu" = arm64 ] && host=aarch64 || host=$cpu

step() {
    if ! "$@" >>build.log 2>&1; then
        tail -30 build.log
        echo "Building Motif for $cpu failed: see $work/build.log" >&2
        exit 1
    fi
}

# Naming both the same makes configure treat this as a native build; it runs
# its Intel checks through Rosetta.
step ./configure --build=$host-apple-darwin --host=$host-apple-darwin --prefix="$prefix" \
    --enable-static --disable-shared --disable-printing --disable-xft --disable-jpeg --disable-png \
    --x-includes="$x11/include" --x-libraries="$x11/lib" \
    CC="clang -arch $cpu -std=gnu99" \
    CFLAGS="-O2 -w -Wno-error=implicit-function-declaration -Wno-error=implicit-int -Wno-error=int-conversion -Wno-error=incompatible-function-pointer-types"
step make -j4 -C include
step make -j4 -C lib/Xm
step make -C include install
step make -C lib/Xm install

# What's needed is installed now
cd /
rm -rf "$work"
