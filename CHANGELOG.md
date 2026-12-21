# Changelog - PS5 Suite

## v8.2.0 (December 2026)

### Fixed

- **Trophy phantom unlock fix** — trophies showing as unlocked after a backup restore without a valid timestamp are no longer counted. The web UI JS parser and the C# client parser now cross-check the row flag against timestamp validity and the group bitmask. The `fullRows`/non-`fullRows` parser paths now use the same authoritative logic: a mask bit alone no longer marks a trophy as unlocked when a state row exists and says otherwise.
- **Trophy UDS daemon throttling** — multi-trophy unlocks now pause 600ms between events with extra NP callback pumps, preventing the daemon from being flooded (observed on Ghost of Yōtei DLC: rapid-fire posts caused phantom unlocks with no timestamp).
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
- **16-byte `rp_regist_key`** — chiaki's `LoadFromSettings` memcpys only an exactly-16-byte `QByteArray` (`CHIAKI_SESSION_AUTH_SIZE`): the stored value must be the hex-decoded `PS5-RegistKey` header (`b81a7050`) NUL-padded to 16, which chiaki then hex-encodes back to `6238316137303530` on the wire. A 16-byte *text* copy of the header triple-encodes it; an 8-byte copy fails the size check and sends an empty header. Fixed and verified end-to-end (200 OK → 1920x1080 stream + audio + heartbeats).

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

Earlier development history (the project evolved from *PS5 Upload Suite* — a file uploader — into the full management suite). Highlights carried forward:

- Parallel high-speed file transfer engine (~280 MB/s aggregate)
- Game mount / unmount / launch / stop with `nullfs` + `sce_sys` handling
- Decrypted save backup/restore and screenshots gallery
- Live hardware monitoring (temps, CPU, RAM), fan control, console LED, DualSense lightbar
- Remote shell, memory read/write tools, kernel log
- PKG streaming install, FPKG conversion, archive upload
- Full filesystem indexing + instant search on console
- Payload self-update from GitHub releases

Full granular history is available in the git log.
