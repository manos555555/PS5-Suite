// RemoteControllerView — phone-as-gamepad.
//
// Opens a controller-only Remote Play session (CHIAKI_AUDIO_VIDEO_DISABLED):
// the console still allocates a controller slot, so several phones connected
// with their own pairings act as players 1..4. Buttons/sticks map straight to
// the shared ChiakiControllerState bits; multi-touch works through per-pointer
// tracking.
//
// Shown via OverlayDialogs (single-view lifetime on Android).

using System;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Platform;
using Avalonia.Threading;
using static PS5Suite.ChiakiNative;

namespace PS5Suite
{
    public partial class RemoteControllerView : UserControl, OverlayDialogs.IOverlayClosable
    {
        public event Action? RequestClose;

        private readonly RemotePlayRegistration _reg;
        private string _ip;
        private readonly bool _withVideo;
        private readonly Action<string>? _diag; // optional: surfaces video milestones to the main log
        private readonly Action<string>? _earlyQuit; // session died before Connected — caller may retry
        public event Action? SessionConnected;      // stream actually up (after any retries)

        private ChiakiStreamSession? _sess;
        private bool _connected;
        private bool _closed;   // view gone: no retry may open another session
#if ANDROID
        private AndroidH264Decoder? _decoder;
        private bool _surfaceMode;
        private DispatcherTimer? _pumpTimer;
        private WriteableBitmap? _vbmp;
        private int _samples, _pumpTicks, _decFrameCount, _pumpQueued;
        private string? _decLastErr;
        private readonly PhoneVibration _vibration = new();
#endif

        private uint _buttons, _dpad, _face;
        private short _lx, _ly, _rx, _ry;
        private byte _l2, _r2;

        // stick drag tracking (pointer id -> active)
        private IPointer? _stickLPid, _stickRPid;
        private const double StickRadius = 48.0; // px travel before max deflection

        public RemoteControllerView() : this(null, "") { } // designer

        public RemoteControllerView(RemotePlayRegistration? reg, string ip, bool withVideo = false,
            Action<string>? diag = null, Action<string>? earlyQuit = null)
        {
            InitializeComponent();
            _reg = reg ?? new RemotePlayRegistration();
            _ip = ip;
            _withVideo = withVideo;
            _diag = diag;
            _earlyQuit = earlyQuit;
            StatusText.Text = Loc.T("🎮 Controller — {0}", _reg.ServerNickname);
            VideoImage.IsVisible = _withVideo;
            if (_withVideo) PadArea.Opacity = 0.82; // see the game through the pad

            // the d-pad and the face buttons are each one touch area, so a thumb
            // can slide from button to button without lifting
            WireCluster(DPad, DPadMask, m => _dpad = m,
                (BtnDUp, BTN_DPAD_UP), (BtnDDown, BTN_DPAD_DOWN),
                (BtnDLeft, BTN_DPAD_LEFT), (BtnDRight, BTN_DPAD_RIGHT));
            WireCluster(FacePad, FaceMask, m => _face = m,
                (BtnCross, BTN_CROSS), (BtnCircle, BTN_MOON),
                (BtnSquare, BTN_BOX), (BtnTriangle, BTN_PYRAMID));
            WireButton(BtnL1, BTN_L1);
            WireButton(BtnR1, BTN_R1);
            WireButton(BtnL2, BTN_L2, l2: true);
            WireButton(BtnR2, BTN_R2, r2: true);
            WireButton(BtnL3, BTN_L3);
            WireButton(BtnR3, BTN_R3);
            WireButton(BtnOptions, BTN_OPTIONS);
            WireButton(BtnShare, BTN_SHARE);
            WireButton(BtnPadLeft, BTN_PAD_LEFT);
            WireButton(BtnPadRight, BTN_PAD_RIGHT);
            WireButton(BtnPS, BTN_PS);

            WireStick(StickL, StickLKnob, true);
            WireStick(StickR, StickRKnob, false);
        }

        // "Play together": a friend's screen and controller. No session with a
        // console — the picture comes from the host.
        private readonly PlayGuest? _guest;
        private PlayTalk? _talk;          // our microphone
        private PlayVoices? _voices;      // the others
        private long _noteUntil;          // a note stays readable this long
#if ANDROID
        private PlayPcmPlayer? _sound;
#endif

        internal RemoteControllerView(PlayGuest guest) : this(null, "", withVideo: true)
        {
            _guest = guest;
            AskBtn.IsVisible = true;
            StatusText.Text = Loc.T("🎮 Play together");
        }

        private void OnAskAgain(object? sender, RoutedEventArgs e) => _guest?.AskAgain();

        private async void OnMic(object? sender, RoutedEventArgs e)
        {
            if (_talk == null) return;
            try
            {
                await _talk.PressAsync(s =>
                {
                    _noteUntil = Environment.TickCount64 + 5000;
                    StatusText.Text = s;
                });
            }
            catch (Exception ex) { StatusText.Text = $"❌ {ex.Message}"; }
        }

        private void StartGuest()
        {
            var guest = _guest!;
            var talk = _talk = new PlayTalk(guest.SendVoice);
            talk.Changed += () => talk.Paint(MicBtn);
            var voices = _voices = new PlayVoices();
            guest.Voice += (who, packed) => voices.Play(who, packed);
            MicBtn.IsVisible = PlayMic.Supported;
            guest.Status += s => Ui(() => { if (Environment.TickCount64 > _noteUntil) StatusText.Text = s; });
            guest.Ended += why => Ui(() => StatusText.Text = why);
#if ANDROID
            _sound = new PlayPcmPlayer();
            var sound = _sound;
            guest.Sound += sound.Push;
            guest.Video += (sample, hevc) =>
            {
                _samples++;
                EnsurePictureView(hevc).Push(sample);
            };
#endif
            guest.Start();
        }

#if ANDROID
        private readonly object _decoderGate = new();

        private AndroidH264Decoder EnsurePictureView(bool hevc)
        {
            lock (_decoderGate)
            {
                if (_decoder != null) return _decoder;
                var dec = _decoder = new AndroidH264Decoder(hevc: hevc);
                WirePicture(dec);
                return dec;
            }
        }

        // draws what the decoder produces
        private void WirePicture(AndroidH264Decoder dec)
        {
            // at most one draw waiting, and never ahead of touches
            dec.FrameAvailable += () =>
            {
                if (System.Threading.Interlocked.Exchange(ref _pumpQueued, 1) == 0)
                    Dispatcher.UIThread.Post(() => { _pumpQueued = 0; PumpVideo(); }, DispatcherPriority.Input);
            };
            Dispatcher.UIThread.Post(() =>
            {
                if (_closed || _pumpTimer != null) return;
                _pumpTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(16) };
                _pumpTimer.Tick += (_, _) => PumpVideo();
                _pumpTimer.Start();
            });
        }
#endif

        protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnAttachedToVisualTree(e);
            _closed = false;
            // gamepad ergonomics: rotate to landscape so all the controls fit
#if ANDROID
            try
            {
                var act = PS5Suite.Android.MainActivity.Instance;
                if (act != null)
                {
                    act.RequestedOrientation =
                        global::Android.Content.PM.ScreenOrientation.SensorLandscape;
                    var dv = act.Window?.DecorView;
                    if (dv != null)
#pragma warning disable CS0618 // SystemUiVisibility still works everywhere
                        dv.SystemUiVisibility = (global::Android.Views.StatusBarVisibility)(
                            global::Android.Views.SystemUiFlags.ImmersiveSticky
                            | global::Android.Views.SystemUiFlags.Fullscreen
                            | global::Android.Views.SystemUiFlags.HideNavigation
                            | global::Android.Views.SystemUiFlags.LayoutStable
                            | global::Android.Views.SystemUiFlags.LayoutFullscreen
                            | global::Android.Views.SystemUiFlags.LayoutHideNavigation);
#pragma warning restore CS0618
                }
            }
            catch { }
#endif
            if (_guest != null) StartGuest();
            else StartSession();
        }

        private void StartSession()
        {
            var sess = new ChiakiStreamSession();
            _sess = sess;
            if (!_sess.LibAvailable)
            {
                StatusText.Text = Loc.T("❌ Streaming engine (ps5chiaki) missing");
                return;
            }
            _sess.LogMessage += OnLog;
            _sess.Connected += () => Ui(() =>
            {
                if (sess != _sess) return;
                _connected = true;
                StatusText.Text = Loc.T("🎮 Connected — {0}", _reg.ServerNickname);
                StatusText.IsVisible = !_withVideo; // video mode: keep the screen clean
                App.LogToFile("[rp-ctrl] session CONNECTED");
                SessionConnected?.Invoke();
            });
            _sess.Quit += reason =>
            {
                App.LogToFile($"[rp-ctrl] session QUIT: {reason}");
                if (_closed || sess != _sess) return;   // we ended it ourselves
                if (!_connected && _earlyQuit != null) { _earlyQuit(reason); return; }
                Ui(() =>
                {
                    StatusText.IsVisible = true;
                    StatusText.Text = Loc.T("Disconnected ({0})", reason);
                });
            };
            _sess.PinRequest += incorrect => Ui(() =>
                StatusText.Text = incorrect ? Loc.T("PIN incorrect") : Loc.T("PS5 asks for PIN"));
#if ANDROID
            _sess.Rumble += (low, high) => { if (sess == _sess) _vibration.Set(Math.Max(low, high)); };
#endif
            _sess.KeyboardOpen += text => Ui(() => { if (sess == _sess) ShowKeyboard(text); });
            _sess.KeyboardText += text => Ui(() => { if (sess == _sess && KeyboardPanel.IsVisible) KeyboardBox.Text = text; });
            _sess.KeyboardClosed += () => Ui(() => { if (sess == _sess) KeyboardPanel.IsVisible = false; });

#if ANDROID
            if (_withVideo)
            {
                if (_decoder == null)
                {
                    _surfaceMode = false;
                    bool hevc = ChiakiStreamSession.StreamsHevc;
                    _decoder = new AndroidH264Decoder(hevc: hevc);
                    App.LogToFile($"[rp-video] decoder mode: optimized ByteBuffer, {(hevc ? "H.265" : "H.264")}");
                }
                var dec = _decoder;
                _sess.VideoSample += nal =>
                {
                    _samples++;
                    if (_samples <= 5 || _samples % 60 == 0)
                    {
                        string m = $"📺 video sample #{_samples}: {nal.Length}B" +
                            (nal.Length >= 5 ? $" [{nal[0]:x2} {nal[1]:x2} {nal[2]:x2} {nal[3]:x2} {nal[4]:x2}]" : "");
                        App.LogToFile(m);
                        _diag?.Invoke(m);
                    }
                    dec.Push(nal);
                };
                if (!_surfaceMode)
                {
                    VideoImage.IsVisible = true;
                    WirePicture(dec);
                }
                else
                {
                    VideoImage.IsVisible = false;
                }
            }
#endif

            if (!_sess.Start(_reg, _ip, controllerOnly: !_withVideo))
                StatusText.Text = Loc.T("❌ Could not start session");
        }

        // No more retries: show why the stream never started.
        public void GiveUp(string message)
        {
            StatusText.IsVisible = true;
            StatusText.Text = message;
        }

        // Restart the session against a new host in the same view — used when
        // the direct path proves dead and the caller has a relay ready.
        public void SwitchHost(string ip)
        {
            if (_closed) return;
            var s = _sess;
            _sess = null;
            _ = Task.Run(() => s?.Dispose());
            _ip = ip;
            _connected = false;
            KeyboardPanel.IsVisible = false;
            StatusText.IsVisible = true;
            StatusText.Text = Loc.T("Reconnecting via relay…");
            StartSession();
        }

#if ANDROID
        // Pull latest decoded BGRA frame into the WriteableBitmap — the same
        // pump pattern as the desktop RemotePlayWindow.
        private void PumpVideo()
        {
            var dec = _decoder;
            if (dec == null) return;
            // ~1/sec: surface the video pipeline counters so a screenshot shows
            // exactly which stage is dead (samples in / frames out / errors).
            if (++_pumpTicks >= 60)
            {
                _pumpTicks = 0;
                string st = $"🎮 Connected — {_reg.ServerNickname} " +
                    $"· samples {_samples} · frames {dec.Frames}" +
                    (dec.Errors > 0 ? $" · err {dec.Errors} {dec.LastError}" : "");
                if (StatusText.IsVisible && _guest == null) StatusText.Text = st;
                _diag?.Invoke(st);
                if (_decFrameCount != dec.Frames)
                {
                    _decFrameCount = dec.Frames;
                    _diag?.Invoke($"📺 decoded frame #{dec.Frames}: {dec.LastW}x{dec.LastH}");
                }
                if (dec.Errors > 0 && dec.LastError != _decLastErr)
                {
                    _decLastErr = dec.LastError;
                    _diag?.Invoke($"📺 decode error: {dec.LastError}");
                }
            }
            if (dec.TakeFrame(Draw)) VideoImage.InvalidateVisual();
        }

        private void Draw(byte[] bgra, int w, int h)
        {
            if (w == 0 || h == 0) return;
            if (_vbmp == null || _vbmp.PixelSize.Width != w || _vbmp.PixelSize.Height != h)
            {
                _vbmp = new WriteableBitmap(new PixelSize(w, h), new Vector(96, 96),
                    PixelFormat.Bgra8888, AlphaFormat.Opaque);
                VideoImage.Source = _vbmp;
            }

            using var fb = _vbmp.Lock();
            int srcStride = w * 4, dstStride = fb.RowBytes;
            int rowBytes = Math.Min(srcStride, dstStride);
            for (int y = 0; y < h; y++)
                Marshal.Copy(bgra, y * srcStride,
                    (IntPtr)(fb.Address.ToInt64() + (long)y * dstStride), rowBytes);
        }
#endif

        private void Ui(Action a) => Dispatcher.UIThread.Post(a);

        private void OnLog(int level, string msg)
        {
            App.LogToFile($"[chiaki:{level}] {msg}");
            // INFO/WARNING/ERROR (<=4) — streaminfo, profile switch, failures;
            // verbose/debug stay in the file log so the UI doesn't flood
            if (level <= 4) _diag?.Invoke($"[chiaki] {msg}");
            Ui(() => { if (!_connected) StatusText.Text = msg; });
        }

        // ---------------- buttons ----------------

        private void WireButton(Border b, uint bit, bool l2 = false, bool r2 = false)
        {
            var pressed = new SolidColorBrush(Color.FromRgb(23, 162, 184));

            b.PointerPressed += (_, e) =>
            {
                e.Handled = true;
                _buttons |= bit;
                if (l2) _l2 = 0xff;
                if (r2) _r2 = 0xff;
                b.Background = pressed;
                Push();
            };
            void Release(IPointer _)
            {
                _buttons &= ~bit;
                if (l2) _l2 = 0;
                if (r2) _r2 = 0;
                // back to what the style says: it is not applied yet when wiring
                b.ClearValue(Border.BackgroundProperty);
                Push();
            }
            b.PointerReleased += (_, e) => Release(e.Pointer);
            b.PointerCaptureLost += (_, e) => Release(e.Pointer);
        }

        // ---------------- d-pad and face buttons ----------------

        private void WireCluster(Grid area, Func<Grid, Point, uint> maskAt, Action<uint> set,
            params (Border view, uint bit)[] buttons)
        {
            var touches = new System.Collections.Generic.Dictionary<int, uint>();
            var pressed = new SolidColorBrush(Color.FromRgb(23, 162, 184));

            void Apply()
            {
                uint mask = 0;
                foreach (var m in touches.Values) mask |= m;
                // send first, paint after
                set(mask);
                Push();
                foreach (var (view, bit) in buttons)
                {
                    if ((mask & bit) != 0) view.Background = pressed;
                    else view.ClearValue(Border.BackgroundProperty);
                }
            }

            area.PointerPressed += (_, e) =>
            {
                e.Handled = true;
                e.Pointer.Capture(area);
                touches[e.Pointer.Id] = maskAt(area, e.GetPosition(area));
                Apply();
            };
            area.PointerMoved += (_, e) =>
            {
                if (!touches.TryGetValue(e.Pointer.Id, out var old)) return;
                e.Handled = true;
                uint now = maskAt(area, e.GetPosition(area));
                if (now == old) return;
                touches[e.Pointer.Id] = now;
                Apply();
            };
            void Release(IPointer p)
            {
                if (touches.Remove(p.Id)) Apply();
            }
            area.PointerReleased += (_, e) => Release(e.Pointer);
            area.PointerCaptureLost += (_, e) => Release(e.Pointer);
        }

        // eight directions around the middle, so one thumb can press diagonals
        private static uint DPadMask(Grid area, Point pos)
        {
            double dx = pos.X - area.Bounds.Width / 2, dy = pos.Y - area.Bounds.Height / 2;
            double len = Math.Sqrt(dx * dx + dy * dy);
            if (len < 14) return 0;
            double edge = len * 0.38;   // sin 22.5°
            uint mask = 0;
            if (dy < -edge) mask |= BTN_DPAD_UP;
            if (dy > edge) mask |= BTN_DPAD_DOWN;
            if (dx < -edge) mask |= BTN_DPAD_LEFT;
            if (dx > edge) mask |= BTN_DPAD_RIGHT;
            return mask;
        }

        // the face button nearest to the finger
        private uint FaceMask(Grid area, Point pos)
        {
            uint mask = 0;
            double best = 52;
            foreach (var (view, bit) in new[] { (BtnCross, BTN_CROSS), (BtnCircle, BTN_MOON),
                                                (BtnSquare, BTN_BOX), (BtnTriangle, BTN_PYRAMID) })
            {
                var c = view.Bounds.Center;
                double d = Math.Sqrt(Math.Pow(pos.X - c.X, 2) + Math.Pow(pos.Y - c.Y, 2));
                if (d < best) { best = d; mask = bit; }
            }
            return mask;
        }

        // ---------------- sticks ----------------

        private void WireStick(Border pad, Avalonia.Controls.Shapes.Ellipse knob, bool isLeft)
        {
            pad.PointerPressed += (_, e) =>
            {
                e.Handled = true;
                e.Pointer.Capture(pad);
                if (isLeft) _stickLPid = e.Pointer; else _stickRPid = e.Pointer;
                UpdateStick(pad, knob, isLeft, e.GetPosition(pad));
            };
            pad.PointerMoved += (_, e) =>
            {
                var active = isLeft ? _stickLPid : _stickRPid;
                if (active == null || !Equals(active.Id, e.Pointer.Id)) return;
                e.Handled = true;
                UpdateStick(pad, knob, isLeft, e.GetPosition(pad));
            };
            void Release(IPointer p)
            {
                if (isLeft) _stickLPid = null; else _stickRPid = null;
                if (isLeft) { _lx = _ly = 0; } else { _rx = _ry = 0; }
                knob.RenderTransform = null;
                Push();
            }
            pad.PointerReleased += (_, e) => Release(e.Pointer);
            pad.PointerCaptureLost += (_, e) => Release(e.Pointer);
        }

        private void UpdateStick(Border pad, Avalonia.Controls.Shapes.Ellipse knob,
            bool isLeft, Point pos)
        {
            double cx = pad.Bounds.Width / 2, cy = pad.Bounds.Height / 2;
            double dx = pos.X - cx, dy = pos.Y - cy;
            double len = Math.Sqrt(dx * dx + dy * dy);
            if (len > StickRadius) { dx = dx / len * StickRadius; dy = dy / len * StickRadius; }

            knob.RenderTransform = new TranslateTransform(dx, dy);

            short sx = (short)Math.Clamp((int)(dx / StickRadius * 32767), -32768, 32767);
            short sy = (short)Math.Clamp((int)(dy / StickRadius * 32767), -32768, 32767);
            if (isLeft) { _lx = sx; _ly = sy; } else { _rx = sx; _ry = sy; }
            Push();
        }

        private void Push()
        {
            if (_guest != null)
                _guest.SetInput(new PadState(_buttons | _dpad | _face, _lx, _ly, _rx, _ry, _l2, _r2));
            else
                _sess?.SetController(_buttons | _dpad | _face, _lx, _ly, _rx, _ry, _l2, _r2);
        }

        // ---------------- the PS5's on-screen keyboard ----------------

        private void ShowKeyboard(string text)
        {
            KeyboardBox.Text = text;
            KeyboardPanel.IsVisible = true;
            Dispatcher.UIThread.Post(() => { KeyboardBox.Focus(); KeyboardBox.CaretIndex = text.Length; });
        }

        private void OnKeyboardSend(object? sender, RoutedEventArgs e)
        {
            _sess?.SubmitKeyboard(KeyboardBox.Text ?? "");
            KeyboardPanel.IsVisible = false;
        }

        private void OnKeyboardCancel(object? sender, RoutedEventArgs e)
        {
            _sess?.CancelKeyboard();
            KeyboardPanel.IsVisible = false;
        }

        // the phone keyboard's own Enter sends too
        protected override void OnKeyDown(KeyEventArgs e)
        {
            base.OnKeyDown(e);
            if (e.Key != Key.Enter || !KeyboardPanel.IsVisible) return;
            e.Handled = true;
            OnKeyboardSend(this, e);
        }

        // ---------------- chrome ----------------

        private void OnDisconnect(object? sender, RoutedEventArgs e) { _closed = true; RequestClose?.Invoke(); }

        protected override void OnDetachedFromVisualTree(VisualTreeAttachmentEventArgs e)
        {
#if ANDROID
            try
            {
                var act = PS5Suite.Android.MainActivity.Instance;
                if (act != null)
                {
                    act.RequestedOrientation =
                        global::Android.Content.PM.ScreenOrientation.Unspecified;
                    var dv = act.Window?.DecorView;
                    if (dv != null)
#pragma warning disable CS0618
                        dv.SystemUiVisibility =
                            (global::Android.Views.StatusBarVisibility)(
                                global::Android.Views.SystemUiFlags.LayoutStable);
#pragma warning restore CS0618
                }
            }
            catch { }
#endif
#if ANDROID
            _pumpTimer?.Stop();
            _pumpTimer = null;
            _decoder?.Dispose();
            _decoder = null;
            _vbmp = null;
            _surfaceMode = false;
            _vibration.Set(0);
#endif
            _closed = true;
            _talk?.Dispose();
            _talk = null;
            _guest?.Dispose();
            _voices?.Dispose();
            _voices = null;
#if ANDROID
            _sound?.Dispose();
            _sound = null;
#endif
            var s = _sess;
            _sess = null;
            Task.Run(() => s?.Dispose()); // stop+join blocks; don't hold the UI
            base.OnDetachedFromVisualTree(e);
        }
    }
}
