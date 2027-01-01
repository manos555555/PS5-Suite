#!/bin/bash
# Exercise the packaged libraries without connecting to a console.
set -euo pipefail
scripts=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$scripts/../../.." && pwd)
app="$root/dist/macos-arm64/PS5 Suite.app"
bin="$app/Contents/MacOS"
cd "$scripts/../build-macos"
codesign --verify --deep --strict "$app"
work=$(mktemp -d "$PWD/.smoke.XXXXXXXX")
trap 'rm -rf "$work"' EXIT

# The embedded FFmpeg build only decodes. Use a separate encoder for test frames.
.venv/bin/python -c 'import imageio_ffmpeg' 2>/dev/null ||
    .venv/bin/python -m pip install imageio-ffmpeg==0.8.2
ffmpeg=$(.venv/bin/python -c 'import imageio_ffmpeg as f; print(f.get_ffmpeg_exe())')
for codec in h264 hevc; do
    if [[ "$codec" == h264 ]]; then enc=(libx264); else enc=(libx265 -x265-params log-level=error); fi
    "$ffmpeg" -v error -f lavfi -i color=red:s=128x96 -frames:v 1 \
        -c:v "${enc[@]}" -tune zerolatency -f "$codec" "$work/red.$codec"
done
dotnet run --project "$scripts/smoke" -c Release -- "$bin" "$work"
clang -Ichiaki-ng/lib/include -Iengine/chiaki-ng/lib/include -Ilocal/include \
    -Ichiaki-ng/third-party/curl/include "$scripts/smoke/audio.c" -L"$bin" -lps5chiaki \
    -Wl,-rpath,"$bin" -o "$work/audio"
"$work/audio"
