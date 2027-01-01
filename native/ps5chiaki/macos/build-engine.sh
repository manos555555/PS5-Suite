#!/bin/bash
set -euo pipefail
scripts=$(cd "$(dirname "$0")" && pwd)
if [[ $(uname -sm) != "Darwin arm64" ]]; then
    echo "Use a native arm64 terminal on an Apple Silicon Mac." >&2
    exit 1
fi
for tool in git cmake ninja pkg-config protoc clang make perl; do
    command -v "$tool" >/dev/null || { echo "Missing build tool: $tool" >&2; exit 1; }
done
mkdir -p "$scripts/../build-macos"
cd "$scripts/../build-macos"
export MACOSX_DEPLOYMENT_TARGET=13.0

if [[ ! -x .venv/bin/python ]]; then
    python=${PYTHON:-python3}
    # Some shells put Apple's older Python ahead of Homebrew.
    if [[ -z ${PYTHON:-} && -x /opt/homebrew/bin/python3 ]]; then
        python=/opt/homebrew/bin/python3
    fi
    if ! "$python" -c 'import sys; sys.exit(sys.version_info < (3, 10))'; then
        echo 'Set PYTHON to a Python 3.10+ executable.' >&2
        exit 1
    fi
    "$python" -m venv .venv
fi

# Only patch the dedicated dependency checkout, never the host repository.
checkout_dependency() {
    local dir=$1 url=$2 tag=$3 revision=$4
    if [[ ! -d "$dir/.git" ]]; then
        git clone --depth 1 --branch "$tag" "$url" "$dir"
    fi
    if [[ $(git -C "$dir" rev-parse HEAD) != "$revision" ]]; then
        echo "Unexpected $dir revision. Move $PWD/$dir aside and rebuild." >&2
        exit 1
    fi
}
checkout_dependency chiaki-ng https://github.com/streetpea/chiaki-ng.git v1.10.1 f30da0aaeb96fc0026cc03683153f682352e7d7c
checkout_dependency FFmpeg https://github.com/FFmpeg/FFmpeg.git n8.1.4 b591b1fc0f69af869a2462963b96ef8aeeb456b6
if ! git -C chiaki-ng apply --reverse --check "$scripts/mac-control.patch" 2>/dev/null; then
    git -C chiaki-ng apply "$scripts/mac-control.patch"
fi
git -C chiaki-ng submodule update --init --depth 1 --jobs 4 third-party/{curl,gf-complete,jerasure,nanopb}

export PATH="$PWD/.venv/bin:$PATH"
python3 -c 'import google.protobuf as p; assert p.__version__ == "7.37.1"' 2>/dev/null ||
    python3 -m pip install protobuf==7.37.1

if [[ ! -f local/.complete || "$scripts/sources.txt" -nt local/.complete ||
      "$scripts/build-deps.sh" -nt local/.complete ]]; then
    "$scripts/build-deps.sh"
    touch local/.complete
fi
export PKG_CONFIG_PATH="$PWD/local/lib/pkgconfig"
export PKG_CONFIG_LIBDIR="$PKG_CONFIG_PATH"
cmake -S "$scripts" -B engine -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$MACOSX_DEPLOYMENT_TARGET" -DCMAKE_PREFIX_PATH="$PWD/local" \
    -DOPENSSL_ROOT_DIR="$PWD/local" -DOpus_INCLUDE_DIRS="$PWD/local/include" \
    -DOpus_LIBRARIES="$PWD/local/lib/libopus.a" -DPYTHON_EXECUTABLE="$(command -v python3)"
cmake --build engine --target ps5chiaki
