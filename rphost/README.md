# rphost — Play together, hosted by the PS5

`rphost.elf` is a small program that runs on the PS5 next to the main payload. It opens the console's own Remote Play stream and hands it to the players who join with a play code; each extra player gets a virtual controller. The app carries it and sends it with **Start on the PS5**.

It contains [chiaki-ng](https://github.com/chiaki-ng/chiaki-ng) v1.10.1 and is licensed like it, **AGPL-3.0 (with the OpenSSL exception)**.

## Build

On Windows with WSL, with the [ps5-payload-dev SDK](https://github.com/ps5-payload-dev/sdk) in `/opt/ps5-payload-sdk`.

1. Fetch and patch chiaki-ng, then build the Android library once, as described in [native/ps5chiaki](../native/ps5chiaki/README.md). The same sources, mbedTLS and protocol files are used here.
2. Have the Opus 1.6.1 source archive at `C:\vcpkg\downloads\xiph-opus-v1.6.1.tar.gz`, or point `OPUS_ARCHIVE` at it.
3. In WSL, from the repository root:

```bash
bash rphost/build.sh
```

The result is `rphost/build/rphost.elf`. Build the app after this so that it is included.

`build.sh` compiles a corrected copy of chiaki's `rpcrypt.c`: with mbedTLS, `chiaki_rpcrypt_generate_iv` writes a 32-byte result into 16 bytes.

## By hand

`rphost.ps1 start | stop | status | codes -Ip <console address>` does from PowerShell what the app's buttons do.

## Files

| File | What it does |
|---|---|
| `main.c` | start, pairing, the control port (9161) and the play codes |
| `play.c` | the players: joining, picture, sound, voice and controllers |
| `words.h` | the notifications in the console's language |
| `upnp.h` | asking the router to open a port |
| `holepunch_stub.c`, `compat.h` | what the PS5 build needs in place of parts it does not use |
