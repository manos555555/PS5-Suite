# Build PS5 Suite with Remote Play on Apple Silicon

The build produces a self-contained, ad hoc signed app for local use. It targets macOS 13 or later on arm64. It does not create an Intel build or notarize the app.

## Requirements

- An Apple Silicon Mac running a native arm64 terminal. Check with `uname -m`.
- Xcode Command Line Tools and the .NET 10 SDK for Apple Silicon.
- Git, Python 3.10 or newer with `venv`, CMake 3.22 or newer, Ninja, pkg-config and the Protocol Buffers compiler (`protoc`).
- Internet access for the first build and test. Use a checkout path without spaces for the native dependencies.

With Homebrew, you can install the additional build tools using

```sh
brew install cmake ninja pkgconf protobuf python
```

## Build the app

If you already have this branch, start at the repository root. Otherwise, get the fork first.

```sh
git clone --branch macos-remoteplayfix https://github.com/iam-theKid/PS5-Suite.git
cd PS5-Suite
```

Run the following command from the repository root.

```sh
./native/ps5chiaki/macos/build-app.sh
```

If your default Python is too old, set `PYTHON` to an appropriate executable before the first build. For Homebrew, use `export PYTHON="$(brew --prefix)/bin/python3"`.

The app, versioned ZIP and checksum are under `dist/macos-arm64/`. To check the archive and launch the app, run

```sh
cd dist/macos-arm64
shasum -a 256 -c PS5-Suite-*-macOS-arm64.zip.sha256
open "PS5 Suite.app"
```

## Test without a console

From the repository root, after building the app, run

```sh
./native/ps5chiaki/macos/test.sh
```

The tests check the app signature and native functions, create and release local sessions, decode generated H.264 and HEVC frames and an Opus packet, and exercise input mappings and settings in temporary files. The first run installs an FFmpeg test encoder in the build's Python environment. These checks do not connect to a PS5 or test physical devices.

## How the build works

- [build-engine.sh](build-engine.sh) builds just the streaming library at `native/ps5chiaki/build-macos/engine/libps5chiaki.dylib`. It checks the revisions of chiaki-ng v1.10.1 and FFmpeg n8.1.4, fetches the required submodules and applies [mac-control.patch](mac-control.patch) to the downloaded chiaki-ng sources for connection handling and logging.
- [build-deps.sh](build-deps.sh) checks the SHA-256 hashes in [sources.txt](sources.txt) before extracting OpenSSL, Opus, json-c, miniupnpc and libevent. It builds them and the FFmpeg decoders into a local prefix.
- [build-app.sh](build-app.sh) publishes the .NET client, compiles [SuiteMac.m](../../../client-avalonia/macOS/SuiteMac.m) into `libSuiteMac.dylib` and packages both libraries with the app, icon and license files. It checks the architecture, runtime dependencies and signature before packaging.

Repeat the app build after editing the client or native code. Quit the previously built app first. To start over after changing toolchains or dependency versions, move the generated `native/ps5chiaki/build-macos/` directory outside the checkout and rebuild. The similarly named `native/ps5chiaki/macos/` directory contains the source scripts.
