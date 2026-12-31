# Changelog - PS5 Suite

## v8.3.4 (December 2026)

### Trophies
- A game may have more than 256 trophies (the limit is now 1024; not yet tested with such a game).
- PS4 collections: the trophy list of the game that is running is used, not the first one in the collection (not yet tested with a collection).
- Games whose program is not called `eboot.bin` are found more reliably.

### Play together (new, little tested)
- **The PS5 can host by itself.** **Start on the PS5** sends a small program to the console, and no computer is needed while you play. It gives one code for you and one for a friend. Tested from an Android phone on Wi-Fi and on mobile data; a friend in another house and a game for two players are not yet tested.
- **Voice chat**: a microphone button for the players on a phone or a Windows PC, and for a PC that is hosting. The microphone starts off. Use headphones. Little tested with real voices.
- The console shows who joined or left, in its own language.

### Languages
- The web page on the console now speaks the same 10 languages as the app. Choose one at the top right.
- Error messages from the console in Play together and Remote Play are translated.
- The new translations have not been checked by native speakers.

## v8.3.3 (December 2026)

### Remote Play
- Fixed: after unpairing and pairing again, the app could keep using the old keys. It now asks the PS5 for the current pairing before it opens the picture.

## v8.3.2 (December 2026)

### Play together (new, little tested)
- Friends anywhere join with a play code and each gets a controller of their own on your console, up to three of them. You host from a PC; a friend needs no PS5 and never sees your account or your link code. Tested with one friend on an Android phone over mobile data. A game for two players is not yet tested.

### Remote Play
- One **Remote Play** button opens the picture, at home or away. It pairs first when needed and turns Remote Play on on the console by itself.
- Fewer buttons on the page: Refresh, Enable service, Allow this user, Read from PS5 and the second Connect now happen by themselves or were doubles.
- Not yet tested: the first pairing with a PIN with this version, and the new button away from home.

### Packages
- Installing a PKG is not yet tested with this version.

## v8.3.1 (December 2026)

### Trophies
- **Unlock All** unlocks every locked trophy of the selected game, one after the other, while the game runs.
- **Unlock dates** can be changed with the game closed, one trophy at a time or all of them spread between two dates, on PS5 and PS4 games. If changed trophies sync with PSN, your account can be banned; you use this at your own risk.
- **PS4 games** are listed with their trophies and dates without starting them. Unlocking needs the game running; the trophy names appear after the game has been run once with the app.
- **Backup** and **Restore** for PS4 trophies. Restoring dates is tested; locking a trophy again this way is not yet tested.
- A filter shows all games, only PS5 games or only PS4 games.

### Remote Play (new, little tested)
- Picture quality and video format: H.265 with H.264 to fall back on.
- A text box appears when the PS5 opens its on-screen keyboard.
- Left and right halves of the touchpad.
- Vibration on the phone and on Xbox-type controllers on a PC.
- A controller plugged into the PC (Xbox type, DualSense or DualShock 4) works directly.
- On a phone you can slide your thumb between buttons and press diagonals.
- Android: the picture is decoded away from the network thread, to keep the delay down.

### Games and mounting
- `.ffpfs` and `.ffpfsc` images are recognised (not yet tested on a console).
- The `etaHEN/games` folder is also scanned on USB and extended drives (not yet tested).
- Image files with very long names should now mount (not yet tested).
- Works next to another auto-mounter on the same console and leaves its games alone.

### Fixed
- After eight game starts the next games were no longer prepared until the console restarted.
- A game that had been closed could still be reported as running.

## v8.3.0 (December 2026)

### Languages
- The app speaks 10 languages: English, Greek, Spanish, Portuguese (Brazil), French, German, Italian, Russian, Simplified Chinese and Japanese. A flag button switches at once, without restarting, and the choice is remembered. English is the default. The web page on the console stays in English.

### Suite Link
- The link code and the link key now have their own boxes. **Set code** changes only the code, **New key** replaces only the key, and **Copy** takes the whole line to give to someone.
- Pasting a whole line into the code box fills in the key by itself.

### New 3D look
- The home screen is now a 3D "X-ray" view of the console: every part of it opens the page it belongs to, and a search box finds any feature.
- All twelve pages (Connection, Files, Games, PKG & Store, System, Memory & Apps, Fan, Remote Play, Trophies, Saves & Screenshots, Power & Devices, Tools & Logs) are built in 3D, on desktop and Android.
- The previous interface is still there: **Classic look** switches to it, **3D console look** switches back, and the choice is remembered.
- The console on the home screen is a real 3D model of the PlayStation 5: it stands, lies down and opens to show its parts. Model: ["PlayStation 5 - PS5"](https://sketchfab.com/3d-models/playstation-5-ps5-862e45a52a414a9586d1849c58c6e8eb) by [alzarac](https://sketchfab.com/alzarac), [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/), modified (proportions, lighter mesh, logo removed).
- UI framework updated to Avalonia 12.2.2.

### Fixed
- System page: NAT type and public IP were always empty. The console now finds them itself (STUN).
- Controllers: the card showed internal values read from the wrong places. It now says whether a controller is connected, how, and where the sticks and triggers are.
- System page: the IP address was empty and the console's IP was shown as the gateway (seen on firmware 13.60).
- Fan page: the temperature next to the slider did not change while dragging.
- Fan control (app, web page and payload): the console's fan command expects 28 bytes and was given 10. The payload now reads the console's settings, changes only the temperature, and checks the result.
- Fan control: **Refresh** shows the temperature the console is really using, not the last one that was sent.
- Fan control: **Balanced** now gives the fan back its factory settings, and a short beep confirms a change. These need the 8.3.0 payload.
- Memory page on phones: the region and result lists were too small to see.
- PKG page on small windows and phones: the page did not scroll, so some buttons could not be reached.

## v8.2.3 (December 2026)

### File transfers
- Downloading a folder with many small files is about twice as fast: connections are now reused instead of opened again for every file.
- Fixed: downloading an empty file never finished, so a folder containing one never completed.
- **Resume for large files** — uploads of files over 100 MB that were cancelled or interrupted now continue where they stopped: upload the same file to the same folder again. Until it is complete the file sits on the console under a temporary name ending in `.ps5part`, so a half-finished file is never mistaken for a finished one.
- Fixed: cancelling an upload could leave a full-size, incomplete file on the console.

### PKG install
- **No etaHEN needed** — the console's installer now runs in a small helper process of its own, started by the payload, so a frozen installer cannot take the rest of the suite down with it. Needs the new payload.
- **Several PKGs** — they install one after another; previously only the first was accepted.
- Fixed: when installing straight from the PC was refused, the app did not fall back to uploading the PKG first.
- Fixed: installing a local PKG did not work on Android, Linux and macOS, where the path was taken for a path on the console.
- Tested on firmware 13.60 with a small homebrew PKG (PS4 format), installed straight from the PC to the console's extended storage.

### Remote access

- **Old copies are cleared on load:** each copy of the payload now names itself `ps5suite.elf`, and a new one ends every earlier copy with that name, not only the last one. A copy frozen inside the console's kernel still needs a reboot.
- **Remote Play over IPv6:** when ports 9295–9297 are still held by a stuck earlier copy of the payload, a spare set (9285, 9275, …) is used and the app finds it by itself. No console reboot needed.
- **Android:** the app no longer closes when a direct (IPv6 / mapped port) connection reaches the console.
- **Connect without Remote Play** — the Suite Link box now has **Connect** (files, games, saves, trophies, everything) and a separate **Remote Play** button that opens the picture over the same link. A **Connect from outside** button in the sidebar does the same in one click.
- **File list after connecting** — the console's files and storage load on their own after a Suite Link connect.
- **Pictures on punch and relay** — game covers, trophy icons, save icons and screenshot thumbnails now load on the single-connection paths.
- **PKG install from outside** — the app uploads the package first instead of giving the console an address on your PC that it cannot reach.
- **Relay transfers** — the public relay drops messages that arrive too fast, so anything over about 18 KB never came through. Both sides now send large messages at a steady pace (about 250 KB/s). Needs the new payload. The relay is a public server with no delivery guarantee: it suits browsing and small files; a large transfer can still fail and need a retry.
- **Direct connection** — loading game covers over a direct (IPv4/IPv6) connection could stop the payload, and an idle direct connection was dropped after 3 seconds.

### Fixed

- **Trophy list limit** — the list stopped at 64 entries, one for every profile that had played a set, so consoles with many games or several profiles lost trophy sets. It now lists up to 500 sets.
- **Downloads over Suite Link** — folder download and save backup no longer fail when connected from outside the home network, and a folder that cannot be read is reported as an error instead of a finished download of 0 files.
- **Uploads over Suite Link** — on the punched and relay paths, which carry a single connection, files are now sent one at a time over it instead of retrying forever.
- **Upload result** — when some files fail, the app says which ones and keeps them in the list to try again, instead of reporting success and clearing the list.
- **Delete result** — a failed file delete is reported as failed.
- **Game sizes** — the Games list showed only the size of `eboot.bin` for game folders, so sorting by size was wrong too. It now shows the size of the whole folder. The console measures in the background: the list opens at once and shows "…" until a size is known.

## v8.2.2 (December 2026)

### Fixed

- **Trophy activity outcome** — the event that closes the unlock activity was sent with a damaged property name; it now carries `outcome: completed`.
- **Custom trophy rules** — events with "Clear" or "Preset" in their name are no longer skipped, text trigger conditions are sent as text, and very long event or property names no longer overwrite neighbouring data.
- **Trophy refresh after unlock** — the app now stops refreshing as soon as the trophy shows as unlocked (the v8.2.0 change did not take effect).
- **Unlock result** — a failed unlock is reported as failed, and a warning appears if the trophy still shows as locked.

### Improved

- **Game image mounting** — waits for the virtual disk to appear, remounts images whose device stopped responding, and refuses to mount a file that is still being copied.
- **Unmount all** — handles up to 512 mounted titles (was 64).
- **Launch permissions** — adds execute permission to `eboot.bin` and modules on writable UFS mounts.
- **Firmware support** — payload startup code rebuilt for firmware up to 14.42.

### Web UI

- **Redesigned** — works on phones as well as on the console and PC browsers: game covers, trophy progress bars, clear notifications and dialogs.
- **Confirmation for destructive actions** — reboot, shutdown, closing apps, unmounting all and deleting now ask first.
- **Trophies** — correct grades and unlock state (same rules as the desktop app), an unlock button on every locked trophy that checks the game is running, and large libraries no longer fail to load. The non-working Lock buttons are gone.
- **Fan control** — presets were inverted; they are now Cool 50°C, Balanced 60°C, Quiet 70°C. The chosen temperature is now the one that reaches the console.
- **Rename** — renaming a file or folder from the web menu works.
- **Stability** — fixes aimed at a hang that lasted until a console reboot: the web menu now answers read requests directly, kernel memory access is serialized, and a closed connection can no longer terminate the payload.
- **Files** — long paths and non-English names are no longer cut short before delete or rename.
- **Protection from other web sites** — a page open elsewhere on your network can no longer send commands to the console.
- **App list** — title IDs show in full (also fixes the App Manager in the desktop and Android app).
- **Other fixes** — save mount status, duplicate screenshots, offline indicator, game list limited to 10 on the dashboard.

### Remote access (Suite Link)

- **Link key and encryption** — connecting from outside your home network now needs a 16-character link key besides the code, and everything sent over the internet is encrypted. The app reads the key from the console the first time you connect at home; to set up another device, type `CODE-KKKK-KKKK-KKKK-KKKK` into the Suite Link box.
- **Update both sides** — apps older than 8.2.2 can no longer connect from outside the home network. At home nothing changes.
- **Faster connection** — the app no longer waits for rendezvous servers that never answer. A ready tunnel is used at once instead of waiting for a direct address to time out, the relay takes over after 2.5 s when the punched path does not open, and the status line shows how long connecting took.
- **Remote Play over IPv6** — the app checks that Remote Play answers on a direct address first; if it does not, the stream goes through the punched path or the relay while files stay direct.
- **Punched path** — the console advertised a wrong public address, and video packets above 1200 bytes were cut short. Both fixed.
- **Reliability** — the console publishes its address even when its usual port is taken, returns to the rendezvous server sooner, and a new payload now closes the previous copy. If a frozen copy still holds port 9113 or 17382, the server or web menu moves to a free port instead of asking for a reboot.
- **Reconnecting** — pressing Resolve & Connect again now starts afresh and follows the chosen transport, the Disconnect button also closes the tunnels, and a closed stream can no longer restart itself and keep the console's Remote Play slot. The relay greeting no longer fails at random, and the app opens far fewer connections to the public broker.
- **Networks that drop large packets** — on the punched path anything over 900 bytes now travels in two parts and is joined at the other end. Such networks (seen on mobile data) made the stream take several seconds longer to start and could stall large folder listings. Needs the new payload and the new app.
- **New code and key** — one button in Suite Link gives the console the code you type and a brand new link key. The device that presses it saves the new line by itself, even from outside; connections made with the old key are closed a few seconds later. Needs the new payload and the new app.
- **The whole link line on the TV** — when the payload loads (and after the code or key changes) the PS5 shows `CODE-XXXX-XXXX-XXXX-XXXX`, ready to type into the app. Anyone who can see the screen or its notification history can connect, so share screenshots with care.
- **Shorter waits when connecting from outside** — the free public server sometimes held back everything meant for the console for half a minute and then delivered it all at once. The console now notices within about 7 seconds and opens a new connection.
- **Web menu** — answers only devices on the home network.

---

## v8.2.0 (December 2026)

### Fixed

- **Trophy false unlock fix** — trophies showing as unlocked after a backup restore without a valid timestamp are no longer counted. The web UI JS parser and the C# client parser now cross-check the row flag against timestamp validity and the group bitmask. The `fullRows`/non-`fullRows` parser paths now use the same authoritative logic: a mask bit alone no longer marks a trophy as unlocked when a state row exists and says otherwise.
- **Trophy UDS daemon throttling** — multi-trophy unlocks now pause 600ms between events with extra NP callback pumps, preventing the daemon from being flooded (observed on Ghost of Yōtei DLC: rapid-fire posts caused false unlocks with no timestamp).
- **Trophy refresh flicker** — the post-unlock poll loop now stops as soon as the target trophy flips to unlocked instead of always running all 4 polls. A polling guard suppresses the tab-switch auto-refresh during the poll cycle, eliminating ghost refreshes.
- **Trophy set limit raised** — the payload now reads up to 128 trophy sets (was 64) with a 48MB response buffer (was 16MB), accommodating consoles with large libraries.
- **kstuff-ng compatibility** — `kill_stale_instances()` now reads `/data/ps5_suite.pid` and only kills the previous PS5 Suite process, instead of matching all `payload*` processes. This prevents killing kstuff-ng, ftpsrv, nanodns, shadowmount and other ELF-loaded payloads.
- **kstuff-ng detection** — new `kstuff_ng_present()` function scans the process list for kstuff-ng; the boot log and status file now report the detected jailbreak environment (etaHEN or kstuff-ng).
- **Missing games in trophy list** — trophy discovery now merges NPWR IDs from both the conf directory and npbind.dat files, so games without conf entries (newer firmware, lazy registration) appear correctly.
- **Cannot delete PS5 Suite tile (issue #21)** — added "Remove Tile" and "Re-add Tile" buttons in the web UI Tools page. Remove Tile unregisters PSUI00001 via ShellCore IPC + direct DB cleanup and sets a suppress flag so the tile does not auto-reinstall on next payload start. Re-add Tile clears the flag and re-creates the shortcut.
- **SDK v0.50** — payload rebuilt against ps5-payload-sdk v0.50 (adds kernel offsets for FW 14.20/14.22).

---

## v8.1.1 (November 2026)

### New — Android Remote Play over the internet

- **Video + audio on the phone** — hardware-decoded H.264 video and Opus audio playback inside the controller view, immersive landscape fullscreen.
- **Suite Link remote connectivity** — connect from mobile data using an 8-character per-console code: direct IPv6, NAT punch, MQTT relay fallback.
- **Credential clone pairing** — the app reuses the regist key/AES/MAC already stored on the console instead of re-running the Sony pairing handshake, which only accepts true remote peers.

- **Transport picker** — the Suite Link panel can force the connection path (Auto / Direct IPv6 / Direct IPv4 / NAT punch / MQTT relay) instead of always racing every transport.
- **Suite Link transport racing** — all transports probe in parallel and the winner is picked on path quality, not arrival order; the status line shows the transport that actually carried the session (`direct ipv6`, `direct ipv4`, `punch`, `relay`), and a last-good endpoint cache short-circuits the race next time.
- **IPv6-first preference** — direct IPv6 is attempted first when the console advertises a global address, with direct IPv4 still racing in parallel so nothing breaks on v4-only networks.
- **Fixed-port networking** — one port per service with takeover + escape binds, so restarts stop colliding with stale listeners.
- **User-settable Suite Link code** — the 8-character code can be changed from the client (CMD 0x88 + Set/Read buttons); not hardcoded.
- **File browser Move/Copy progress** — a live progress strip under the PS5 file list during cross-directory operations.

### Changed — trophies

- **Per-trophy lock (surgical)** — `lock:<npwr>:<id>` now edits the trophy's bits in `TRPTITLE.DAT` in place across all users (`trp_lock_file`: group masks, row flags and timestamps cleared, stats adjusted) instead of deleting the whole set. A snapshot is saved first and ↩ Restore rolls it back.

### Security

- Removed a hardcoded per-console Suite Link code from UI placeholders and test defaults.

### Fixed

- **Android startup crash** — `net.dot.jni` marshal-methods codegen omitted Application JCW registrations (`ApplicationRegistration.registerApplications()` emitted empty while `AndroidEnableMarshalMethods` expected natives in the marshal table), leaving `n_onCreate` unbound → `UnsatisfiedLinkError` on launch. Marshal methods are now disabled for the Android build so JCWs register through the classic `Runtime.register` path.
- **Remote Play pairing hardening** — fixed double-dispatch, PIN origin and unpair/regist edge cases.
- **Session retry** — a failed Remote Play session retries on the same host before falling back to relay.
- Reentry guard on remote connect — repeated taps no longer cancel the in-flight pairing PIN.
- Zero warnings / zero errors across managed and payload builds.

## v7.9.13 (July 2026)

### New — Android Remote Play now shows the PS5 picture

- **Video on the phone** — the Android controller view opens a full AV session (no longer controller-only) and displays the live PS5 stream behind the on-screen pad. Landscape + immersive fullscreen stays on while the view is open.
- **Hardware decode, no ffmpeg** — the `PC_NO_DECODE` engine variant forwards raw annex-b H.264 samples to managed code (`pc_set_video_cb`); a new `AndroidH264Decoder` feeds them to the phone's `MediaCodec` (hardware decoder) and converts YUV420→BGRA into the same `WriteableBitmap` pump used on desktop.
- **Lean session profile for remote links** — Android video sessions negotiate 960×540 @ 30fps / 3 Mbps and request audio-disabled at takion level, so the MQTT-relay/punch path keeps bandwidth for the picture.
- Semi-transparent pad overlay so the stream stays visible under the controls.

## v8.0.0 (November 2026)

### Changed — Remote Play is now truly in-process (Windows x64)

- **libchiaki as a native library, not a bundled app** — the 430 MB `chiaki/` folder (chiaki-ng Qt GUI + runtime) is replaced by `ps5chiaki.dll` (927 KB), a flat-C shim over chiaki-ng's `lib` protocol/streaming core, plus 9 dependency DLLs (ffmpeg avcodec/avutil/swscale/swresample, opus, libcrypto, json-c, miniupnpc, libevent — ~22 MB total). No second executable, no Qt, no window docking/reparenting.
- **Video decoded and rendered inside PS5 Suite** — chiaki's ffmpeg decoder output is converted to BGRA in the shim and blitted into an Avalonia `WriteableBitmap` in the Remote Play window. The stream lives inside the app's own process and window.
- **Audio decoded in-process** — session opus packets go through `ChiakiOpusDecoder`; 48 kHz s16 PCM is pushed to Windows `waveOut` from a C# player with bounded queueing.
- **Input via controller state API** — keyboard maps straight onto `ChiakiControllerState` (d-pad/face/L1/R1/L2/R2/L3/R3/Options/Share/PS/touchpad, analog L2/R2 at full press) through `chiaki_session_set_controller_state`.
- **Registration credentials feed `ChiakiConnectInfo` directly** — the stored 16-byte regist key / morning / 8-byte PSN account id are passed to `chiaki_session_init`; no QSettings sync, no external config.
- **Verified live on console** — pairing, 1080p60 stream, audio, keyboard input, clean disconnect (session quit reason 1, app stays up). Non-Windows builds ship without the engine for now and report it cleanly.

### Fixed — stream stability

- **Audio queue use-after-free** — `WaveOutPlayer` previously unprepared and freed the oldest buffer while the driver could still be playing it (queue overflow → heap corruption → silent process exit). Buffers are now only reclaimed once `WHDR_DONE` is set; a full queue drops incoming packets instead.
- **Session context lifetime** — the native session pointer is volatile so `Stop`/`PullFrame` can't race a stale context during teardown.

### Build system

- `native/ps5chiaki/build-ps5chiaki.ps1` builds the engine: VS2022 + **clang-cl** (MSVC rejects chiaki's C99 VLAs — three sites also malloc'd instead), Ninja, vcpkg x64-windows deps, bundled static nanopb/jerasure/gf-complete and curl(Schannel+WebSocket). Windows-only patches: `<intrin.h>` for `__cpuidex` in gf-complete, static-only nanopb (shared+static emit the same `protobuf-nanopb.lib`), `CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS` for the flat API.

## v7.9.0 (November 2026)

### New — integrated Remote Play (client + payload)

- **One app, no second program** — the Remote Play tab pairs, registers and streams the PS5 entirely inside PS5 Suite: `Pair & Connect` runs PIN → encrypted regist handshake (UDP probe + TCP 9295, ported from chiaki's regist/rpcrypt) → credential save → managed stream window with Disconnect/Fullscreen controls.
- **chiaki-ng bundled** (GPL-3.0 streaming engine) — Windows x64 ships the portable build, Linux x64/ARM64 the AppImage, macOS ARM64 the .app; nothing else to install. The engine path is auto-detected and shown read-only under Advanced.
- **Managed stream window** — on Windows the chiaki video window is chromeless, owned by the suite window and docked over the video area by a tracking watchdog (attached-window mode; a true `SetParent` reparent breaks the GPU swapchain). On other platforms it runs in its own suite-owned window.
- **Automatic credentials sync** — `WriteRegisteredHost` writes `registered_hosts` entries in chiaki's exact QSettings format (REG_BINARY `@ByteArray` on Windows, INI `@ByteArray` elsewhere) before every connect.
- **Payload Remote Play commands** (`remoteplay|…`): `status`, `enable`/`enableuser` (registry service keys), `pin`/`poll`/`cancel` (libSceRemoteplay loaded dynamically — stays optional, never breaks firmware without the module), `diag` (daemon status, account, device registry), `setkey`, and the regist account-id resolver (sign-in id → account id via user service + regmgr).

### Fixed — Remote Play session refused (`RP-Application-Reason: 80108b26`)

- **Root cause via live daemon disassembly** (SceRemotePlay, FW 13.60): the daemon hex-decodes `RP-Registkey`, `strtol`s it, then scans a per-client-type registry table — lookup fails → internal `0x80FC1021` → `0x80108b26`. Two request-side bugs produced it: a missing `User-Agent` (client type 0) and a mangled regist key.
- **16-byte `rp_regist_key`** — chiaki's `LoadFromSettings` memcpys only an exactly-16-byte `QByteArray` (`CHIAKI_SESSION_AUTH_SIZE`): the stored value must be the hex-decoded `PS5-RegistKey` header (for example `1a2b3c4d`) NUL-padded to 16, which chiaki then hex-encodes back to `3161326233633464` on the wire. A 16-byte *text* copy of the header triple-encodes it; an 8-byte copy fails the size check and sends an empty header. Fixed and verified end-to-end (200 OK → 1920x1080 stream + audio + heartbeats).

### Platform support for Remote Play

- Windows x64: bundled engine, docked managed window. Linux x64/ARM64: bundled AppImage, suite-owned window. macOS ARM64: bundled .app. macOS Intel: no upstream chiaki-ng build — external install is picked up automatically. Android: no streaming engine exists — rest of the app unaffected.

## v7.8.1 (November 2026)

### New — verified unlock cascade (payload)

- **Every trophy now goes through a verified 4-layer cascade** instead of stopping at the first failure: (1) UDS event posts (with the FW-signature fallback), (2) the daemon's own state is queried via the borrowed Trophy2 pair (`GetTrophyInfo`) to see what actually unlocked, (3) `sceNpTrophy2SystemDebugUnlockTrophy` (IPMI) runs on everything still locked — not only on posted ids, (4) a direct `TRPTITLE.DAT` edit pins whatever the daemon still refuses. Previously the debug-unlock and file-edit layers only ran for trophies whose UDS post succeeded, so games where posts fail (custom-protocol titles) got nothing at all.
- **Per-trophy layer report** — the unlock response now ends with `post=N du=N file=N already=N stuck=[ids]`, so a field report shows exactly which layer landed each trophy and which ids remain stuck.
- **Daemon-side facts established by disassembly** (FW 13.60 dump): the post validation rejects `options>=2` with `0x80553102` (FW 5.50 rejects `1`), the (ctx,hnd) pair must be state-consistent or the post fails `0x8055b704`, and the daemon auto-schedules its extraction pass after every accepted post.

### New — registration repair for invisible mounted games (payload)

- **`repair:<title_id|all>` command** — suite-mounted games that are mounted but missing from the home screen can now be re-registered in place: the payload re-ensures `/user/app/<TID>/sce_sys/{param.json,icon0.png}` (copying them from the game source when missing) and re-runs the title registration (`sceAppInstUtilAppInstallTitleDir` path — the recipe proven by Payload Manager's app_installer, GPL-3.0). `repair:all` touches only suite-mounted titles (`mount.lnk` marker) — real PSN/disc installs are never affected. Registration previously ran only on the first mount, so titles mounted by older builds never got their registry entry refreshed.

### Fixed — trophies not unlocking on FW 5.50 (issues #16, #17)

- **PostEvent signature fallback** — the v7.8.0 borrowed-context fix kept posting UDS trophy events with `options=1`, which the FW 5.50 trophy daemon rejects with `0x80553102` (invalid argument). Every handle pair (borrowed game ctx, fresh per-post handle, registered handle) is now probed with `options=1` first (the 13.60+ stat-extraction signature) and automatically falls back to `options=0` — the journaled 7.6.0 signature that 5.50 accepts and awards from.
- **Signature marker in diagnostics** — the unlock log now reports which signature fired (`[id37 unlock=0(o0)]` = option 0 worked), so field reports identify the active path at a glance.
- **activityEnd fallback** — the synthetic `activityEnd` post (custom-event games) uses the same dual-signature probe.
- **Verified on FW 5.50** — tester confirmed trophies unlock through the daemon's own award path (no file edits needed: `file:0ed 1alrdy`).

### New — on-console Web UI (payload)

- **Home-screen tile + browser dashboard** — the payload registers a `PSUI00001` tile on the PS5 home screen; opening it launches the embedded dashboard served by the payload itself (default port 17382, no PC needed). Pages: Dashboard, System (live CPU/memory/network charts), Games, Install, Trophy, Saves, Screenshots, Files, Kernel Log, Tools.
- **Saves page rework** — per-save icons (`saveicon` route serves each save's own `icon0.png`, PS4 `savedata` + PS5 `savedata_prospero` formats), friendly game names, PS4/PS5 badges, automatic `sce_bu_*` backup entries filtered out, and per-save actions: Mount, Browse (mount + open in Files), Download, Delete. Mounted-save status with Unmount stays on top.
- **Tools → Lights** — console LED presets and effects (`ledeffect`: white/blue/orange/purple/pink, sunrise, breathe animations, off/auto) plus DualSense lightbar colors through a new `pad` web route (`lightbar|r,g,b`).
- **Real filenames on downloads** — the `/dl` endpoint now sends `Content-Disposition` with the actual basename, so browsers save `sdimg_…`/screenshots under their real names instead of `dl`.
- **Trophy page** — the dangerous one-shot **Unlock ALL** button was removed; per-trophy lock, Lock ALL, per-id unlock and Repair remain.
- **Web UI re-enabled** — it was left commented out during an earlier debugging session.

### Fixed — payload listener port stacking (payload)

- **TCP listener no longer requests `SO_REUSEPORT`** — with reuse-port set, every redeploy bound an *additional* listener instead of triggering the stale-instance takeover, so ports 9113+ accumulated wedged copies that accepted connections but never answered (unkillable until reboot). Now a new payload kills/takes over stale instances and falls back through 9113–9143 cleanly.

### Fixed — client connection & discovery (PC/Android)

- **Discovered port is now actually used** — UDP discovery found the live port but only the IP was kept; every connection path (main connect, shell, icons, trophies, uploads) still dialed hardcoded 9113. The discovered port is stored silently (no UI field) and used everywhere.
- **Full fallback-range scanning** — TCP probe and UDP discovery previously covered only 9113–9118, missing payloads that had fallen back to 9119+. Both now scan the complete 9113–9143 range.

### Fixed — file downloads showed no progress (issue #18)

- The bottom progress panel (`ProgressPanel`) was only ever made visible by the upload path, so PS5→PC downloads transferred invisibly (the reporter saw activity only in Task Manager). Single-file, folder and multi-select downloads now all show the panel with percent/speed/filename, and the STOP button cancels downloads too (`OperationCanceledException` handled gracefully).

---

## v7.8.0 (October 2026)

### Mobile UI — responsive layout (Android)

- Multi-column pages now stack vertically on narrow screens (< 700px): System Monitor cards, Live Sensors, Network/Traffic, Memory Editor panes, Trophies list + detail, search/sort toolbars, FPKG field pairs
- Fan Control slider stretches to available width; preset buttons wrap
- PKG install/browse buttons wrap; Convert-to-FPKG fields stack
- Memory and PKG pages get scroll containers on phones — nothing clips off-screen
- Long game/store names now ellipsize instead of clipping
- Same shared layout code on desktop: window resized below 700px gets the adaptive layout too

### Trophies — custom-event game support (payload)

- **Borrowed game context for UDS posts** — trophy events are now posted under the game's own daemon-bound UDS context (read from the libSceNpUniversalDataSystem singleton table) instead of a fresh context. Games that use custom extraction events (e.g. Onimusha) only award trophies when the daemon extracts from the game's registered context; posts on a foreign context were accepted but silently discarded.
- **activityEnd trigger** — after posting trophy events, a synthetic `activityEnd` event is sent on the game's context to kick the daemon's extraction pass. Custom-event games extract at activity boundaries, not on every `sceNpCheckCallback` pump.
- **Singleton scan timing** — the UDS singleton is scanned before `CreateContext`/`CreateHandle` to avoid picking up our own freshly minted handle instead of the game's real one.
- **Fallback chain preserved** — if the game's context is unavailable the code falls back to the original fresh-context path, so standard-event games (which worked before) are unaffected.

---

All notable changes to **PS5 Suite** (client app + on-console payload).

---

## v7.7.0 (October 2026)

### Bug Fixes
- **Trophy timestamps now show local time** — `TRPTITLE.DAT` stores unlock timestamps in UTC (microseconds since 0001-01-01); the client was displaying them as-is without `.ToLocalTime()`, so every trophy appeared unlocked hours behind the actual local time (e.g. 3 hours off in UTC+3 timezones).
- **Download data corruption fixed** — the payload's `handle_download_file()` used a static shared `g_dl_buf` across all threads; concurrent downloads could interleave buffer contents. Each `client_session_t` now has its own lazy-allocated 16 MB `dl_buf`.
- **Trophy unlock/lock guards** — the client no longer issues an unlock on an already-unlocked trophy or a lock on an already-locked one.
- **Unmount All button state** — the button is now re-enabled based on actual connection state after the operation instead of unconditionally.
- **`CMD_UNMOUNT_GAME` without a title id** now returns a proper error instead of being silently ignored.
- **`.bak` backup integrity (payload)** — `trp_lock_file`/`trp_unlock_file` verify the backup copy completed before rewriting `TRPTITLE.DAT`; a partial/failed backup aborts the edit and cleans up.

### Major Improvements
- **Parallel folder downloads (8 connections)** — `DownloadFolderAsync()` replaced the sequential loop with 8 parallel `Task.Run` workers throttled by `SemaphoreSlim`, each opening its own `PS5Protocol` connection.
- **Double-buffered download I/O** — `DownloadFileAsync()` now alternates two `ArrayPool<byte>` buffers: one reads from the network while the other writes to disk, maximizing throughput on gigabit LANs.

### Trophies (payload)
- **NID-first symbol resolution** — new `krpc_resolve_by_name()` resolves remote symbols by NID first (covers NID-only exports like `libSceNpUniversalDataSystem`) with a dlsym-by-name fallback (covers debug exports that have no NID).
- **Events post as game-generated** — UDS events are now posted with `GENERATED_BY_CODEGEN` on a fresh per-post handle; posts on the registered handle or with option 0 were journaled but never reached the daemon's stat-extraction pass.
- **NP callback pump** — `sceNpCheckCallback` is invoked after every post so the daemon drains the event queue and delivers the notification.
- **Borrowed-context handle binding** — when the game's UDS singleton has no live registered handle, the `udsb:` path mints a fresh one and binds it via `RegisterContext`; the handle scan now sweeps the full handle-id range.
- **New direct-award path (`t2u:`)** — awards/re-locks trophies through `sceNpTrophy2SystemDebugUnlockTrophy`/`sceNpTrophy2SystemDebugLockTrophy`, the daemon's own debug op, on the game's registered ctx/hnd pair.
- **Context destroy = journal flush** — the fresh UDS context/handle created for posting is destroyed afterwards, triggering the daemon's extraction pass that grants the award.
- **Richer diagnostics** — context/handle/register return codes and posted-id tracking are included in the response for easier field debugging.

### Removed
- **Dead `ParallelUploader` class** — the multi-connection upload path was unreachable (always fell back to single connection). Removed entirely.

---

## v7.3.0 (October 2026)

### New Features
- **Unmount All button** — removes every mounted game in one action, with confirmation dialog and per-title progress. Only suite-mounted games are touched (verified by `mount.lnk` marker or active `/system_ex/app` overlay) — real installed titles are never affected.

### Major Improvements
- **Full k-stuff compatibility** — every feature previously gated behind etaHEN now works on k-stuff too: mount/unmount, launch game, controller info + lightbar, PKG installs, suspend/resume/kill.
- **Mount/unmount no longer kills the home screen** — on kstuff firmwares 12.00+, game registration now runs through SceShellCore's own `installTitleDir` via an injected code-cave bridge (offsets verified per-firmware). The daemon writes the registry rows and notifies the UI itself, so icons appear and disappear instantly with zero renderer restarts.
- **Unregister via `sceAppInstUtilAppUnInstall`** — official daemon IPC removes the icon live; direct SQLite writes remain only as a watchdog-guarded fallback.
- **Launch Game works on k-stuff** — removed the etaHEN-only gate. `sceLncUtilLaunchApp` error codes are now handled correctly: the daemon launches asynchronously, so the payload polls for the target's `eboot.bin` process (up to ~8s) and reports real success with the actual app_id. If another game holds the foreground, it is closed via `sceLncUtilKillApp` and the launch is retried — same as the PS5 UI's "close game?" flow.
- **Power actions use official daemon paths** — reboot/shutdown no longer call the raw `reboot()` syscall (which halted the kernel but left the console in a zombie state that needed a power-plug pull). Reboot now goes through `sceSystemServiceRequestReboot`; shutdown through `sceSystemStateMgrTurnOff` with `sceShellCoreUtilRequestShutdown`/`RequestPowerOff` fallbacks. Raw syscall kept only as last resort.
- **Controller info + lightbar on k-stuff** — removed the etaHEN gate; the ShellCore/ShellUI remote pad bridge (ptrace + remote calls inside a process that owns a real pad session) works on both loaders. Verified live with real analog/button data.

### Bug Fixes
- Fixed mounted-game icons landing past the visible edge of the home row (`lastAccessIndex` now uses MAX+1 like real installs; stale index-0 rows are healed automatically).
- Fixed `proc_find_name` ENOMEM race that could fail process lookups.
- Stale ShellCore bridge hooks are detected and recovered instead of failing the registration.
- Fixed launch kill-heuristic matching system daemons with numeric title IDs — a running game is now identified strictly by `comm == "eboot.bin"`; system processes (SceCdlgApp, ShellUI) are never touched.
- Trophy unlock/re-lock fixes from v7.2.x verified under k-stuff (fixes issue #11).

### Removed
- **Capture Screen** — removed from payload and both clients. `sceScreenShotCapture` requires a registered app-thread context the payload cannot satisfy: local calls return `0x80C1B001` and remote calls inside ShellUI/ShellCore/capture daemons/`eboot.bin` all return `0x80BE0001`. Rather than a button that can never work, the feature is gone; browsing/downloading/deleting existing captures in the Screenshots tab is unaffected.

---

## v7.2.4 (October 2026)

### Bug Fixes
- **Fixed Windows startup crash** — the self-contained single-file build failed on some systems with `System.DllNotFoundException` (`SkiaSharp.SKImageInfo` / `libSkiaSharp.dll`). `IncludeNativeLibrariesForSelfExtract` is now set permanently in `client-avalonia/PS5Suite.csproj`, so every future publish extracts the native Skia/HarfBuzz/ANGLE libraries correctly. (Fixes issue #10)

### New Features
- **Automatic update checker on startup** — desktop and Android now query the GitHub releases API once per launch and prompt **only** when a strictly newer release exists. *Yes* opens the release page in the browser; offline/rate-limit failures stay silent; no prompt when already on the latest version.
- Android app now reads its version from the assembly (`<Version>7.2.4</Version>`) so the update checker reports correctly.

---

## v7.2.3 (October 2026)

### New Features
- **Android client — full feature parity with desktop**: Files toolbar (upload/download/delete/rename/new folder), SAF-based local browser, Games, Saves, Screenshots, Trophies, Prospero Store, dialogs, live search & sorting, mount/stop game, cover icons, trophy unlock/re-lock.
- **Trophy re-lock** — per-trophy lock via payload-side `TRPTITLE.DAT` rewriting, verified live.
- **Prospero Store** — browse the `homebrew.page` catalogue by category, download + SHA-256 verify, extract, install to `/data/homebrew/<TITLEID>/`, auto-mount.
- **PKG-Zone Homebrew Store** — integrated catalogue with one-tap install.
- **macOS `.app` packaging** — releases ship `PS5Suite.app` inside a ZIP that preserves the Unix executable bit (`0o755`), so no `chmod +x` needed after download. (Fixes issue #8)
- Live search + sorting in Games and Trophies tabs.
- System Info tab shows real values read from the console, with graceful "unavailable" for unsupported fields.

### Bug Fixes
- Fixed false-positive trophy mask detection (tested on Astro Bot).
- Fixed Windows single-file publish missing macOS/Linux packaging conventions.

### Documentation
- Removed all Blu-ray disc-dump references from README and release notes.
- Added trophy-safety disclaimer: unlocking many trophies with unrealistically short/identical timestamps can look suspicious if the console ever syncs to PSN — use offline, at your own risk.

---

## v7.2.x and earlier

Earlier development history (the project evolved from a simple file uploader into the full management suite). Highlights carried forward:

- Parallel high-speed file transfer engine
- Game mount / unmount / launch / stop with `nullfs` + `sce_sys` handling
- Decrypted save backup/restore and screenshots gallery
- Live hardware monitoring (temps, CPU, RAM), fan control, console LED, DualSense lightbar
- Remote shell, memory read/write tools, kernel log
- PKG streaming install, FPKG conversion, archive upload
- Full filesystem indexing + instant search on console
- Payload self-update from GitHub releases

Full granular history is available in the git log.
