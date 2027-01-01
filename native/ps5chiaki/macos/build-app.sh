#!/bin/bash
set -euo pipefail
scripts=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$scripts/../../.." && pwd)
cache="$root/native/ps5chiaki/build-macos"
project="$root/client-avalonia"
out="$root/dist/macos-arm64"
if ! dotnet --list-sdks | grep -q '^10\.'; then
    echo "Install the .NET 10 SDK for Apple Silicon." >&2
    exit 1
fi
"$scripts/build-engine.sh"
mkdir -p "$out"
work=$(mktemp -d "$out/.package.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
app="$work/PS5 Suite.app"
bin="$app/Contents/MacOS"
resources="$app/Contents/Resources"
mkdir -p "$bin" "$resources"
cd "$project"
version=$(sed -n 's/.*<Version>\([^<]*\)<\/Version>.*/\1/p' PS5Suite.csproj)
dotnet publish PS5Suite.csproj -c Release -r osx-arm64 --self-contained true \
    -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=false \
    -p:DebugType=None -o "$bin"
cp "$cache/engine/libps5chiaki.dylib" "$bin/"
strip -x "$bin/libps5chiaki.dylib"
clang -dynamiclib -fobjc-arc -arch arm64 -O2 -mmacosx-version-min=13.0 \
    -framework Foundation -framework AppKit -framework CoreGraphics -framework AudioToolbox -framework GameController \
    -install_name @rpath/libSuiteMac.dylib macOS/SuiteMac.m -o "$bin/libSuiteMac.dylib"
icons="$work/PS5Suite.iconset"
mkdir "$icons"
for size in 16 32 128 256 512; do
    sips -s format png -z "$size" "$size" ps5_logo.png --out "$icons/icon_${size}x${size}.png" >/dev/null
    sips -s format png -z "$((size*2))" "$((size*2))" ps5_logo.png --out "$icons/icon_${size}x${size}@2x.png" >/dev/null
done
iconutil -c icns "$icons" -o "$resources/PS5Suite.icns"

licenses="$resources/Licenses"
mkdir "$licenses"
cp "$root/LICENSE" "$licenses/PS5-Suite.txt"
cp "$root/THIRD-PARTY-NOTICES.md" "$licenses/"
cp "$cache/FFmpeg/COPYING.LGPLv2.1" "$licenses/FFmpeg-LGPLv2.1.txt"
cp "$cache/chiaki-ng/COPYING" "$licenses/chiaki-ng.txt"
for dep in curl gf-complete jerasure; do
    cp "$cache/chiaki-ng/third-party/$dep/COPYING" "$licenses/$dep.txt"
done
cp "$cache/chiaki-ng/third-party/nanopb/LICENSE.txt" "$licenses/nanopb.txt"
cp "$cache/deps/openssl-3.5.10/LICENSE.txt" "$licenses/OpenSSL.txt"
cp "$cache/deps/opus-1.6.1/COPYING" "$licenses/Opus.txt"
cp "$cache/deps/json-c-0.19/COPYING" "$licenses/json-c.txt"
cp "$cache/deps/libevent-2.1.13-stable/LICENSE" "$licenses/libevent.txt"
cp "$cache/deps/miniupnpc-2.3.5/LICENSE" "$licenses/miniupnpc.txt"

cat > "$app/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleExecutable</key><string>PS5Suite</string>
<key>CFBundleIdentifier</key><string>local.ps5suite.desktop</string>
<key>CFBundleName</key><string>PS5 Suite</string>
<key>CFBundleDisplayName</key><string>PS5 Suite</string>
<key>CFBundleIconFile</key><string>PS5Suite.icns</string>
<key>CFBundleShortVersionString</key><string>$version</string>
<key>CFBundleVersion</key><string>$version</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
<key>LSMinimumSystemVersion</key><string>13.0</string>
<key>LSApplicationCategoryType</key><string>public.app-category.utilities</string>
<key>NSHighResolutionCapable</key><true/>
<key>NSLocalNetworkUsageDescription</key><string>PS5 Suite uses your local network to connect to your console and stream Remote Play.</string>
<key>NSPrincipalClass</key><string>NSApplication</string>
</dict></plist>
PLIST
plutil -lint "$app/Contents/Info.plist"
for lib in "$bin"/lib{ps5chiaki,SuiteMac}.dylib; do
    lipo -verify_arch arm64 "$lib"
    deps=$(otool -L "$lib")
    if echo "$deps" | tail -n +3 | grep -Ev '^[[:space:]]+/(usr/lib|System/Library)/'; then
        echo "Unexpected runtime dependency in $lib" >&2
        exit 1
    fi
done
for lib in "$bin"/*.dylib; do
    codesign --force --sign - "$lib"
done
codesign --force --sign - "$app"
codesign --verify --deep --strict "$app"

cd "$work"
archive="PS5-Suite-$version-macOS-arm64.zip"
ditto -c -k --keepParent 'PS5 Suite.app' "$archive"
shasum -a 256 "$archive" > "$archive.sha256"
if [[ -e "$out/PS5 Suite.app" ]]; then
    if pgrep -x PS5Suite >/dev/null; then
        echo "Quit PS5 Suite before replacing the built app in $out." >&2
        exit 1
    fi
    mv "$out/PS5 Suite.app" "$work/previous.app"
fi
mv "$app" "$archive" "$archive.sha256" "$out/"
echo "Built $out/PS5 Suite.app and $archive"
