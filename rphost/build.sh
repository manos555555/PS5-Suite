#!/bin/bash
# Builds rphost.elf: the streaming engine (chiaki-ng) running on the PS5 itself.
# Run inside WSL:  bash rphost/build.sh
set -e

SDK=${PS5_PAYLOAD_SDK:-/opt/ps5-payload-sdk}
CC=$SDK/bin/prospero-clang
AR=$SDK/bin/prospero-ar

HERE=$(cd "$(dirname "$0")" && pwd)
cd "$HERE/.."          # relative paths below: the folder's own path has spaces
HERE=rphost
CHIAKI=third_party/chiaki/chiaki-ng
DEPS=native/ps5chiaki/build-android-arm64-v8a
MBED=$DEPS/_deps/mbedtls-src
OUT=$HERE/build
mkdir -p "$OUT/obj" "$OUT/include/chiaki"

for d in "$CHIAKI/lib/src" "$MBED/library" "$DEPS/lib/protobuf"; do
    [ -d "$d" ] || { echo "missing: $d"; exit 1; }
done

cat > "$OUT/include/chiaki/config.h" <<'EOF'
#ifndef CHIAKI_CONFIG_H
#define CHIAKI_CONFIG_H
#define CHIAKI_LIB_ENABLE_OPUS 0
#define CHIAKI_LIB_ENABLE_PI_DECODER 0
#define CHIAKI_LIB_ENABLE_FFMPEG_DECODER 0
#endif
EOF

INC="-I$OUT/include -I$CHIAKI/lib/include -I$CHIAKI/lib/src -I$DEPS/lib/protobuf \
 -I$CHIAKI/third-party/nanopb -I$MBED/include -I$CHIAKI/third-party/curl/include \
 -I$CHIAKI/third-party/jerasure/include -I$CHIAKI/third-party/gf-complete/include"
CFLAGS="-O2 -w -fno-omit-frame-pointer -include rphost/compat.h -DCHIAKI_LIB_ENABLE_MBEDTLS=1 -DPB_C99_STATIC_ASSERT -DPB_FIELD_32BIT=0"
CFLAGS=${CFLAGS/-DPB_FIELD_32BIT=0/}

objs=()
compile() {   # source file, object name
    local o="$OUT/obj/$2.o"
    if [ ! -f "$o" ] || [ "$1" -nt "$o" ] ||
       { [[ "$1" == "$HERE"/* ]] && [ -n "$(find "$HERE" -maxdepth 1 -name '*.[ch]' -newer "$o")" ]; }; then
        $CC $CFLAGS $INC -c "$1" -o "$o"
    fi
    objs+=("$o")
}

# The sound decoder (libopus, BSD licence), from the source archive on this PC.
OPUS_ARCHIVE=${OPUS_ARCHIVE:-/mnt/c/vcpkg/downloads/xiph-opus-v1.6.1.tar.gz}
OPUS=$OUT/opus-src
if [ ! -f "$OPUS/opus_sources.mk" ]; then
    [ -f "$OPUS_ARCHIVE" ] || { echo "missing: $OPUS_ARCHIVE"; exit 1; }
    mkdir -p "$OPUS"
    tar -xzf "$OPUS_ARCHIVE" -C "$OPUS" --strip-components=1
fi
mk_list() {   # file, variable
    awk -v v="$2" '{ line = $0; more = sub(/\\[ \t\r]*$/, "", line) }
        $1 == v { on = 1; sub(/^[^=]*=/, "", line) }
        on { n = split(line, a, " "); for (i = 1; i <= n; i++) print a[i]; if (!more) on = 0 }' "$1"
}
if [ ! -f "$OUT/libopus.a" ]; then
    opobjs=()
    for f in $(mk_list "$OPUS/opus_sources.mk" OPUS_SOURCES) $(mk_list "$OPUS/opus_sources.mk" OPUS_SOURCES_FLOAT) \
             $(mk_list "$OPUS/celt_sources.mk" CELT_SOURCES) \
             $(mk_list "$OPUS/silk_sources.mk" SILK_SOURCES) $(mk_list "$OPUS/silk_sources.mk" SILK_SOURCES_FLOAT); do
        o="$OUT/obj/opus_$(basename "$f" .c).o"
        $CC -O2 -w -DOPUS_BUILD -DVAR_ARRAYS -DHAVE_LRINT -DHAVE_LRINTF \
            -I"$OPUS/include" -I"$OPUS/celt" -I"$OPUS/silk" -I"$OPUS/silk/float" -I"$OPUS/src" -I"$OPUS" \
            -c "$OPUS/$f" -o "$o"
        opobjs+=("$o")
    done
    $AR rcs "$OUT/libopus.a" "${opobjs[@]}"
fi
INC="$INC -I$OPUS/include"

# The engine's mbedTLS build writes a 32-byte SHA-256 result into 16 bytes of
# stack (chiaki_rpcrypt_generate_iv). A corrected copy is compiled instead.
sed 's/uint8_t hmac\[CHIAKI_RPCRYPT_KEY_SIZE\];/uint8_t hmac[32];/' "$CHIAKI/lib/src/rpcrypt.c" > "$OUT/rpcrypt_fixed.c"
grep -q 'uint8_t hmac\[32\];' "$OUT/rpcrypt_fixed.c" || { echo "rpcrypt fix did not apply"; exit 1; }

for f in common sock session thread base64 http log ctrl takion senkusha \
         streamconnection ecdh launchspec random gkcrypt audio audioreceiver \
         audiosender videoreceiver frameprocessor packetstats congestioncontrol \
         stoppipe reorderqueue feedback feedbacksender controller takionsendbuffer \
         time fec orientation bitstream regist; do
    compile "$CHIAKI/lib/src/$f.c" "chiaki_$f"
done
compile "$OUT/rpcrypt_fixed.c" chiaki_rpcrypt
compile "$CHIAKI/lib/src/remote/rudp.c" chiaki_rudp
compile "$CHIAKI/lib/src/remote/rudpsendbuffer.c" chiaki_rudpsendbuffer
compile "$DEPS/lib/protobuf/takion.pb.c" takion_pb
for f in pb_common pb_decode pb_encode; do
    compile "$CHIAKI/third-party/nanopb/$f.c" "$f"
done
for f in gf gf_wgen gf_w4 gf_w8 gf_w16 gf_w32 gf_w64 gf_w128 gf_rand gf_general gf_cpu; do
    compile "$CHIAKI/third-party/gf-complete/src/$f.c" "$f"
done
for f in galois jerasure reed_sol cauchy liberation; do
    compile "$CHIAKI/third-party/jerasure/src/$f.c" "jer_$f"
done

# crypto goes into an archive: only what is used ends up in the ELF
mbobjs=()
for f in "$MBED"/library/*.c; do
    n=$(basename "$f" .c)
    case $n in net_sockets) continue ;; esac
    o="$OUT/obj/mbed_$n.o"
    [ -f "$o" ] || $CC $CFLAGS $INC -I"$MBED/library" -c "$f" -o "$o"
    mbobjs+=("$o")
done
rm -f "$OUT/libmbed.a"
$AR rcs "$OUT/libmbed.a" "${mbobjs[@]}"

compile "$HERE/main.c" rphost_main
compile "$HERE/play.c" rphost_play

LINK="-Wl,--wrap=connect -lkernel_sys -lSceNetCtl -lSceSystemService"

# whatever only the PSN path needs gets an empty stand-in
: > "$OUT/holepunch_names.h"
if ! $CC -o "$OUT/rphost.elf" "${objs[@]}" "$OUT/libmbed.a" "$OUT/libopus.a" $LINK 2> "$OUT/link.log"; then
    grep -oE 'undefined symbol: (chiaki_(holepunch|get_holepunch|get_regist_info|get_ps_)|holepunch)[A-Za-z0-9_]*' "$OUT/link.log" \
        | awk '{print "STUB(" $3 ")"}' | sort -u > "$OUT/holepunch_names.h"
fi
$CC $CFLAGS -I"$OUT" -c "$HERE/holepunch_stub.c" -o "$OUT/obj/holepunch_stub.o"
$CC -o "$OUT/rphost.elf" "${objs[@]}" "$OUT/obj/holepunch_stub.o" "$OUT/libmbed.a" "$OUT/libopus.a" $LINK
cp "$OUT/rphost.elf" "$OUT/rphost.sym"
$SDK/bin/llvm-strip "$OUT/rphost.elf"
ls -l "$OUT/rphost.elf"
echo "stand-ins: $(grep -c STUB "$OUT/holepunch_names.h")"
