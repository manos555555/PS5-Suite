#!/bin/bash
# Called by build-engine.sh inside the private build directory.
set -euo pipefail
scripts=$(cd "$(dirname "$0")" && pwd)
cd "$scripts/../build-macos"
prefix="$PWD/local"
jobs=$(sysctl -n hw.ncpu)
mkdir -p deps "$prefix"

while read -r sha url; do
    file="deps/${url##*/}"
    if [[ ! -f $file ]]; then
        curl -fsSL --retry 3 --output "$file.part" "$url"
        echo "$sha  $file.part" | shasum -a 256 -c -
        mv "$file.part" "$file"
    fi
    echo "$sha  $file" | shasum -a 256 -c -
    [[ -d ${file%.tar.gz} ]] || tar -C deps -xzf "$file"
done < "$scripts/sources.txt"

mkdir -p ffmpeg-build
(
    cd ffmpeg-build
    ../FFmpeg/configure --prefix="$prefix" --disable-programs --disable-doc \
        --disable-everything --disable-autodetect --disable-network --disable-debug \
        --disable-avdevice --disable-avfilter --enable-pic --enable-static --disable-shared \
        --enable-decoder=h264,hevc --enable-parser=h264,hevc --enable-swscale
    make -j"$jobs"
    make install
)
cd deps
(
    cd openssl-3.5.10
    ./Configure darwin64-arm64-cc no-shared no-tests --prefix="$prefix" \
        --openssldir=/etc/ssl -mmacosx-version-min="$MACOSX_DEPLOYMENT_TARGET"
    make -j"$jobs" build_libs
    make install_dev
)
build_cmake_dep() {
    local dir="$1"
    shift
    cmake -S "$dir" -B "$dir-build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_OSX_DEPLOYMENT_TARGET="$MACOSX_DEPLOYMENT_TARGET" \
        -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF -DCMAKE_POLICY_VERSION_MINIMUM=3.5 "$@"
    cmake --build "$dir-build" --target install
}
build_cmake_dep opus-1.6.1
build_cmake_dep json-c-0.19 -DBUILD_STATIC_LIBS=ON
build_cmake_dep miniupnpc-2.3.5 -DUPNPC_BUILD_SHARED=OFF -DUPNPC_BUILD_TESTS=OFF -DUPNPC_BUILD_SAMPLE=OFF
build_cmake_dep libevent-2.1.13-stable -DEVENT__LIBRARY_TYPE=STATIC -DEVENT__DISABLE_OPENSSL=ON \
    -DEVENT__DISABLE_TESTS=ON -DEVENT__DISABLE_SAMPLES=ON -DEVENT__DISABLE_BENCHMARK=ON
