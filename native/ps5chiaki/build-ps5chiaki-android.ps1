# build-ps5chiaki-android.ps1 - builds libps5chiaki.so for Android (controller-only shim).
#
# Output: native/ps5chiaki/bin-android/<abi>/libps5chiaki.so
#   (libchiaki + flat C shim, PC_NO_DECODE variant — session/input only,
#    no ffmpeg/opus decode paths; pairs with DisableAv in the managed config)
#
# Requires: Android SDK at %LOCALAPPDATA%\Android\Sdk with
#   ndk;28.2.13676358 and cmake;3.22.1 installed (sdkmanager).
# Crypto is mbedTLS (FetchContent) — the OpenSSL ExternalProject needs
# make/perl which don't exist on a Windows host.

param(
    [string]$Abi = 'arm64-v8a',
    [string]$AndroidPlatform = 'android-24'
)

$ErrorActionPreference = 'Stop'
$repo = Resolve-Path (Join-Path $PSScriptRoot '..\..')
$src  = Join-Path $repo 'third_party\chiaki\chiaki-ng'
$sdk  = Join-Path $env:LOCALAPPDATA 'Android\Sdk'
$ndk  = Join-Path $sdk 'ndk\28.2.13676358'
$cmake = Join-Path $sdk 'cmake\3.22.1\bin\cmake.exe'
$ninja = Join-Path $sdk 'cmake\3.22.1\bin\ninja.exe'
$out  = Join-Path $PSScriptRoot "bin-android\$Abi"
$bld  = Join-Path $PSScriptRoot "build-android-$Abi"

if (-not (Test-Path $src))   { throw "chiaki-ng source missing at $src" }
if (-not (Test-Path $ndk))   { throw "Android NDK 28.2.13676358 missing - install via sdkmanager" }
if (-not (Test-Path $cmake)) { throw "Android cmake 3.22.1 missing - install via sdkmanager" }

if (Test-Path $bld) { Remove-Item -Recurse -Force $bld }

# host tools: protoc + python for protobuf codegen, git for FetchContent
$protocdir = 'C:\tools\protoc\prot\bin'
$gitdir = 'C:\vcpkg\downloads\tools\git-2.56.0.windows.4-windows\cmd'
$env:PATH = "$protocdir;$gitdir;C:\Python313;$env:PATH"

# cmake and the compiler write ordinary notes to stderr, which Windows
# PowerShell would turn into a stop; the exit code is what counts
$ErrorActionPreference = 'Continue'

& $cmake -S $src -B $bld -G Ninja `
    -DCMAKE_MAKE_PROGRAM="$ninja" `
    -DCMAKE_BUILD_TYPE=Release `
    -DCMAKE_TOOLCHAIN_FILE="$ndk\build\cmake\android.toolchain.cmake" `
    "-DANDROID_ABI=$Abi" `
    "-DANDROID_PLATFORM=$AndroidPlatform" `
    -DANDROID_STL=c++_shared `
    -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON `
    -DCMAKE_SHARED_LINKER_FLAGS='-Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384' `
    -DCHIAKI_ENABLE_GUI=OFF `
    -DCHIAKI_ENABLE_CLI=OFF `
    -DCHIAKI_ENABLE_TESTS=OFF `
    -DCHIAKI_ENABLE_SETSU=OFF `
    -DCHIAKI_ENABLE_BOREALIS=OFF `
    -DCHIAKI_ENABLE_STEAMDECK_NATIVE=OFF `
    -DCHIAKI_ENABLE_STEAM_SHORTCUT=OFF `
    -DCHIAKI_ENABLE_FFMPEG_DECODER=OFF `
    -DCHIAKI_ENABLE_PI_DECODER=OFF `
    -DCHIAKI_ENABLE_SPEEX=OFF `
    -DCHIAKI_LIB_ENABLE_OPUS=OFF `
    -DCHIAKI_LIB_ENABLE_MBEDTLS=ON `
    -DCHIAKI_LIB_MBEDTLS_EXTERNAL_PROJECT=ON `
    -DMBEDTLS_FATAL_WARNINGS=OFF `
    -DENABLE_TESTING=OFF `
    -DENABLE_PROGRAMS=OFF `
    -DCHIAKI_LIB_JSONC_EXTERNAL_PROJECT=ON `
    -DCHIAKI_LIB_MINIUPNPC_EXTERNAL_PROJECT=ON `
    -DCURL_ENABLE_SSL=OFF `
    -DCURL_USE_OPENSSL=OFF `
    -DCURL_USE_MBEDTLS=OFF `
    -DCHIAKI_ENABLE_ANDROID=ON `
    -DCHIAKI_ANDROID_LIB_ONLY=ON `
    -DCHIAKI_PS5SUITE_SHIM=ON `
    *> "$bld-configure.log"
if ($LASTEXITCODE -ne 0) {
    Write-Host "CONFIGURE FAILED - last lines:" -ForegroundColor Red
    Get-Content "$bld-configure.log" -Tail 30
    exit 1
}

& $cmake --build $bld --target chiaki-lib *> "$bld-build.log"
if ($LASTEXITCODE -ne 0) {
    Write-Host "BUILD FAILED - last lines:" -ForegroundColor Red
    Get-Content "$bld-build.log" -Tail 30
    exit 1
}
Get-Content "$bld-build.log" -Tail 6

New-Item -ItemType Directory -Force $out | Out-Null
$built = @("$bld\lib\libps5chiaki.so", "$bld\lib\libchiaki.so") | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $built) { throw "libps5chiaki.so not produced" }
Copy-Item $built (Join-Path $out 'libps5chiaki.so') -Force
Get-ChildItem $out | ForEach-Object { Write-Host ('  {0}  {1:N0} B' -f $_.Name, $_.Length) }
Write-Host "Done -> $out" -ForegroundColor Green
