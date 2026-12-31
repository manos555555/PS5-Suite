// ChiakiStreamSession — managed owner of an in-process Remote Play session.
// Wraps ps5chiaki.dll: session lifecycle, event/audio callbacks, BGRA frame
// pull, and DualShock-state injection. Video/audio/input all run inside
// PS5Suite's process — no external streaming app is involved.

using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading.Tasks;
using static PS5Suite.ChiakiNative;

namespace PS5Suite
{
    internal sealed class ChiakiStreamSession : IDisposable
    {
        public event Action<int, string>? LogMessage;       // level, text
        public event Action? Connected;
        public event Action<string>? Quit;                  // reason string
        public event Action<bool>? PinRequest;              // pin_incorrect
        public event Action<string>? Nickname;
        public event Action<string>? KeyboardOpen;   // the console wants text; what its field holds
        public event Action<string>? KeyboardText;   // the field changed on the console
        public event Action? KeyboardClosed;
        public event Action<byte, byte>? Rumble;     // motor strengths: low, high
        public event Action<byte[], int, int>? Pcm;         // pcm, rate, channels
        // Raw annex-b H.264/H.265 samples, with the codec header buffer: what a
        // phone decodes itself, and what "Play together" passes on to friends.
        public event Action<byte[]>? VideoSample;

        // the running session with a picture, if any, and the news of a new one
        public static event Action<ChiakiStreamSession>? VideoStarted;
        public static ChiakiStreamSession? ActiveVideo { get; private set; }
        public bool IsHevc { get; private set; }
        public byte[]? VideoHeader { get; private set; }
        public bool Streaming { get; private set; }   // connected and not yet ended

        // Set while friends are watching: a picture small enough to pass on.
        public static (uint Width, uint Height, uint Fps, uint Kbps)? HostProfile;

        private volatile IntPtr _ctx = IntPtr.Zero;
        private bool _libInit;
        private Task? _joinTask;

        // The log callback is a GLOBAL registration (pc_set_log_cb) — a
        // session instance can be GC'd while the engine still calls it, so
        // the delegate itself must be rooted statically or the thunk dies
        // mid-callback (FailFast 0x80131623 — the 33-min stream crash).
        private static readonly PcLogCb s_logCb = OnStaticLog;
        private static ChiakiStreamSession? s_logSession;
        private static void OnStaticLog(int l, IntPtr m, IntPtr u) => s_logSession?.OnLog(l, m, u);

        // Sessions with a live native ctx must also stay reachable — native
        // threads invoke event/audio/frame/video cbs until pc_free returns.
        private static readonly System.Collections.Generic.List<ChiakiStreamSession> s_live = new();

        // Delegates must stay referenced for the session's lifetime — the
        // s_live list guarantees it while a native ctx exists.
        private readonly PcEventCb _eventCb;
        private readonly PcAudioCb _audioCb;
        private readonly PcFrameCb _frameCb;
        private readonly PcVideoCb _videoCb;

        // waveOut is Windows-only; on other platforms audio frames are still
        // delivered to Pcm subscribers but not played.
        private readonly WaveOutPlayer? _audio = OperatingSystem.IsWindows() ? new WaveOutPlayer() : null;
#if ANDROID
        private readonly AndroidOpusPlayer _opus;
#endif
        private byte[]? _frameBuf;
        private GCHandle _framePin;
        private const int MaxFrameW = 1920, MaxFrameH = 1088;

        public int LastFrameW { get; private set; }
        public int LastFrameH { get; private set; }
        public double LastPts { get; private set; }
        public bool Running => _ctx != IntPtr.Zero;

        public ChiakiStreamSession()
        {
            _eventCb = OnEvent;
            _audioCb = OnAudio;
#if ANDROID
            _opus = new AndroidOpusPlayer { Log = m => LogMessage?.Invoke(1, "[audio] " + m) };
#endif
            _frameCb = OnFrame;
            _videoCb = OnVideoSample;
            s_logSession = this;
            try
            {
                _libInit = pc_init() == 0;
                if (_libInit) pc_set_log_cb(s_logCb, IntPtr.Zero);
            }
            catch (DllNotFoundException) { _libInit = false; }
        }

        public bool LibAvailable => _libInit;

        // True when the native engine can actually be loaded — loose file next
        // to the app or self-extracted from the single-file bundle.
        public static bool EngineAvailable
        {
            get
            {
                try { return pc_init() == 0; }
                catch { return false; }
            }
        }

        public static string EnginePath
        {
            get
            {
                string dir = AppContext.BaseDirectory;
                foreach (var n in new[] { "ps5chiaki.dll", "libps5chiaki.so", "libps5chiaki.dylib" })
                {
                    var p = Path.Combine(dir, n);
                    if (File.Exists(p)) return p;
                }
                return EngineAvailable ? "embedded in PS5Suite (self-extracts to temp)"
                                       : "ps5chiaki (native) — missing";
            }
        }

        // Test hook: request the small (phone) profile on desktop builds too.
        public static bool ForceSmallProfile = false;

        // Picked on the Remote Play page, used when a stream starts.
        public static string Quality = "auto";   // auto | high | medium | low
        public static bool PreferHevc = true;
        public static bool Vibration = true;

        // H.265 when wanted and this device can decode it, else H.264.
        public static bool StreamsHevc => PreferHevc && DeviceDecodesHevc;

#if ANDROID
        private static bool? _deviceHevc;
        private static bool DeviceDecodesHevc => _deviceHevc ??= ProbeHevc();

        private static bool ProbeHevc()
        {
            try
            {
                using var codec = global::Android.Media.MediaCodec.CreateDecoderByType("video/hevc");
                codec.Release();
                return true;
            }
            catch { return false; }
        }
#else
        private static bool DeviceDecodesHevc => true;   // ffmpeg in the engine
#endif

        // controllerOnly: session negotiates with AV streams disabled
        // (CHIAKI_AUDIO_VIDEO_DISABLED) — the PS5 still hands us a controller
        // slot. Used by the phone-as-gamepad mode; no decoder/frame buffer.
        public bool Start(RemotePlayRegistration reg, string? ipOverride = null, bool controllerOnly = false)
        {
            if (!_libInit) { LogMessage?.Invoke(1, "ps5chiaki library not loaded"); return false; }

            // On "auto", sessions over the remote link (relay/punch through the
            // local tunnel) keep the small profile on every platform — a low
            // bitrate survives far better than pixels. A direct path (LAN/IPv6)
            // has real bandwidth: phones step up to 720p60, desktops to 1080p60.
            // Phones never go past 720p: converting more would add delay.
            bool androidVideo = (OperatingSystem.IsAndroid() || ForceSmallProfile) && !controllerOnly;
            string host = ipOverride ?? reg.Ps5Ip;
            bool relayed = !controllerOnly &&
                           (host == "127.0.0.1" || host == "::1" || host == "localhost");
            var (width, height, fps, kbps) = Quality switch
            {
                "high" => androidVideo ? (1280u, 720u, 60u, 10000u) : (1920u, 1080u, 60u, 15000u),
                "medium" => (1280u, 720u, 60u, 6000u),
                "low" => (960u, 540u, 30u, 1500u),
                _ => relayed ? (960u, 540u, 30u, 1500u)
                   : androidVideo ? (1280u, 720u, 60u, 6000u)
                   : (1920u, 1080u, 60u, 15000u)
            };
            bool hevc = StreamsHevc;
            // H.264: every friend's device can decode it
            if (!controllerOnly && HostProfile is { } shared)
            {
                (width, height, fps, kbps) = shared;
                hevc = false;
            }
            IsHevc = hevc;
            VideoHeader = null;
            if (!controllerOnly)
                LogMessage?.Invoke(3, $"stream profile: {width}x{height}@{fps}, {kbps} kbps, {(hevc ? "H.265" : "H.264")}");
            var cfg = new PcConfig
            {
                Host = host,
                RegistKey = Pad(reg.RpRegistKeyChiaki, 16),
                Morning = Pad(reg.RpKey, 16),
                AccountId = Pad(Base64(reg.AccountIdB64), 8),
                Codec = hevc ? 1 : 0, // ChiakiCodec: 0 h264, 1 h265
                Width = width,
                Height = height,
                MaxFps = fps,
                Bitrate = kbps,
                AutoDowngrade = 1,
                DisableAv = controllerOnly ? 1 : 0,
                // raw opus is forwarded to managed on NO_DECODE builds —
                // Android decodes it via MediaCodec (AndroidOpusPlayer)
                DisableAudio = 0
            };

            _ctx = pc_create(ref cfg);
            if (_ctx == IntPtr.Zero) { LogMessage?.Invoke(1, "pc_create failed"); return false; }
            lock (s_live) s_live.Add(this);

            pc_set_cbs(_ctx, _eventCb, IntPtr.Zero, _audioCb, IntPtr.Zero, _frameCb, IntPtr.Zero);
            if (!controllerOnly)
                pc_set_video_cb(_ctx, _videoCb, IntPtr.Zero);

            if (!controllerOnly && !OperatingSystem.IsAndroid())
            {
                _frameBuf = new byte[MaxFrameW * MaxFrameH * 4];
                _framePin = GCHandle.Alloc(_frameBuf, GCHandleType.Pinned);
            }

            int r = pc_start(_ctx);
            if (r != 0) { LogMessage?.Invoke(1, $"pc_start failed: {r}"); Stop(); return false; }
            if (!controllerOnly)
            {
                ActiveVideo = this;
                VideoStarted?.Invoke(this);
            }
            return true;
        }

        public event Action? FrameAvailable;
        private volatile int _pendingFrames;

        // Pull latest decoded frame into the pinned BGRA scratch buffer;
        // returns it (or null when no new frame exists).
        public byte[]? PullFrame(out int w, out int h)
        {
            w = h = 0;
            if (_ctx == IntPtr.Zero || _frameBuf == null) return null;
            if (pc_pull_bgra(_ctx, _framePin.AddrOfPinnedObject(), MaxFrameW * 4,
                    out w, out h, out double pts) != 1)
                return null;
            LastFrameW = w; LastFrameH = h; LastPts = pts;
            return _frameBuf;
        }
        public int FrameStride => MaxFrameW * 4;

        public void PumpAudio() => _audio?.Pump();

        // ---- input ----
        public void SetButtons(uint buttons) => SetController(buttons, 0, 0, 0, 0, 0, 0);
        public void SetController(uint buttons, short lx, short ly, short rx, short ry, byte l2, byte r2)
        {
            // a key pressed before the engine exists, or after it stopped, must
            // not reach the native side
            if (_ctx == IntPtr.Zero) return;
            int side = (buttons & BTN_PAD_LEFT) != 0 ? 1 : (buttons & BTN_PAD_RIGHT) != 0 ? 2 : 0;
            if (side != 0) buttons |= BTN_TOUCHPAD;
            buttons &= ~(BTN_PAD_LEFT | BTN_PAD_RIGHT);
            // the finger lands before the click and lifts after it, so the game
            // sees where the click was
            if (side != 0) Touch(side);
            pc_set_controller(_ctx, buttons, lx, ly, rx, ry, l2, r2);
            if (side == 0) Touch(0);
        }

        private int _touchSide;
        private bool _noTouch;   // an older engine without pc_set_touch

        private void Touch(int side)
        {
            if (side == _touchSide || _noTouch) return;
            _touchSide = side;
            // the pad is 1920 x 942; touch the middle of the asked half
            try { pc_set_touch(_ctx, side == 0 ? 0 : 1, (ushort)(side == 2 ? 1440 : 480), 471); }
            catch (EntryPointNotFoundException) { _noTouch = true; }
        }
        public void SetPin(string pin) { if (_ctx != IntPtr.Zero) pc_set_login_pin(_ctx, pin); }

        // the PS5's on-screen keyboard, filled in from here
        public void SubmitKeyboard(string text)
        {
            if (_ctx == IntPtr.Zero) return;
            pc_keyboard_text(_ctx, text);
            pc_keyboard_accept(_ctx);
        }
        public void CancelKeyboard() { if (_ctx != IntPtr.Zero) pc_keyboard_reject(_ctx); }
        public int GoHome() { if (_ctx != IntPtr.Zero) return pc_go_home(_ctx); return -1; }
        public void GotoBed() { if (_ctx != IntPtr.Zero) pc_goto_bed(_ctx); }
        public void RequestIdr() { if (_ctx != IntPtr.Zero) pc_request_idr(_ctx); }

        public void Stop()
        {
            if (_ctx == IntPtr.Zero) return;
            var ctx = _ctx;
            _ctx = IntPtr.Zero;
            Streaming = false;
            if (ActiveVideo == this) ActiveVideo = null;
            pc_stop(ctx);
            _joinTask = Task.Run(() =>
            {
                pc_join(ctx); pc_free(ctx);
                lock (s_live) s_live.Remove(this);
                if (s_logSession == this) s_logSession = null;
            });
        }

        public void Dispose()
        {
            Stop();
            try { _joinTask?.Wait(3000); } catch { }
            _audio?.Dispose();
#if ANDROID
            _opus?.Dispose();
#endif
            if (_framePin.IsAllocated) _framePin.Free();
            _frameBuf = null;
        }

        // ---- native callbacks (chiaki threads) ----

        private long _spamLastMs;
        private void OnLog(int level, IntPtr msg, IntPtr user)
        {
            try
            {
                var s = Marshal.PtrToStringUTF8(msg) ?? "";
                // frame-loss spam fires 10+/sec during jitter bursts and costs
                // real UI work on the phone — keep one line per 2s of each run
                if (s.Contains("corrupt frame") || s.Contains("Missing reference") ||
                    s.Contains("dropping data") || s.Contains("re-sending packet"))
                {
                    long now = Environment.TickCount64;
                    if (now - _spamLastMs < 2000) return;
                    _spamLastMs = now;
                }
                LogMessage?.Invoke(level, s);
            }
            catch { }
        }

        private void OnEvent(int type, int reason, IntPtr msg, IntPtr user)
        {
            try
            {
                switch (type)
                {
                    case EV_CONNECTED: Streaming = true; Connected?.Invoke(); break;
                    case EV_QUIT:
                        Streaming = false;
                        Quit?.Invoke(Marshal.PtrToStringUTF8(msg) ?? $"reason {reason}");
                        break;
                    case EV_LOGIN_PIN_REQUEST: PinRequest?.Invoke(reason != 0); break;
                    case EV_NICKNAME_RECEIVED: Nickname?.Invoke(Marshal.PtrToStringUTF8(msg) ?? ""); break;
                    case EV_RUMBLE:
                        if (Vibration) Rumble?.Invoke((byte)(reason >> 8), (byte)reason);
                        break;
                    case EV_KEYBOARD_OPEN: KeyboardOpen?.Invoke(Marshal.PtrToStringUTF8(msg) ?? ""); break;
                    case EV_KEYBOARD_TEXT_CHANGE: KeyboardText?.Invoke(Marshal.PtrToStringUTF8(msg) ?? ""); break;
                    case EV_KEYBOARD_REMOTE_CLOSE: KeyboardClosed?.Invoke(); break;
                }
            }
            catch { }
        }

        private void OnAudio(IntPtr pcm, int sizeBytes, int rate, int channels, IntPtr user)
        {
            if (sizeBytes <= 0) return;
            var buf = new byte[sizeBytes];
            Marshal.Copy(pcm, buf, 0, sizeBytes);
            _audio?.Push(buf, rate > 0 ? rate : 48000, channels > 0 ? channels : 2);
#if ANDROID
            _opus?.Push(buf, rate > 0 ? rate : 48000, channels > 0 ? channels : 2);
#endif
            try { Pcm?.Invoke(buf, rate, channels); } catch { }
        }

        private void OnFrame(IntPtr user)
        {
            _pendingFrames++;
            try { FrameAvailable?.Invoke(); } catch { }
        }

        private int OnVideoSample(IntPtr buf, int size, int lost, int recovered, IntPtr user)
        {
            var cb = VideoSample;
            // the header (the picture's shape) is tiny and comes rarely: kept
            // even when nobody listens yet, for whoever joins later
            if (size <= 0 || buf == IntPtr.Zero || (cb == null && size > 512)) return 1;
            var dst = new byte[size];
            Marshal.Copy(buf, dst, 0, size);
            if (size <= 512 && (Play.VideoFlags(dst, IsHevc) & Play.FlagHeader) != 0) VideoHeader = dst;
            try { cb?.Invoke(dst); } catch { }
            return 1;
        }

        // ---- helpers ----

        private static byte[] Pad(byte[] b, int n)
        {
            var r = new byte[n];
            if (b != null) Array.Copy(b, r, Math.Min(b.Length, n));
            return r;
        }

        private static byte[] Base64(string s)
        {
            try { return Convert.FromBase64String(s ?? ""); } catch { return Array.Empty<byte>(); }
        }
    }
}
