// RemotePlayWindow — PS5 Suite's own Remote Play stream window.
//
// The stream runs fully inside this process through ps5chiaki.dll
// (libchiaki's protocol/streaming core + ffmpeg decode + opus audio).
// Decoded frames are pulled as BGRA into a WriteableBitmap and rendered in
// the VideoImage control; input is mapped to DualShock state directly —
// no external streaming application, window docking or reparenting.

using System;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Media.Imaging;
using Avalonia.Platform;
using Avalonia.Threading;
using System.Diagnostics;

namespace PS5Suite
{
    public partial class RemotePlayWindow : Window
    {
        private readonly RemotePlayRegistration _reg;
        private string _ip;
        private readonly Action<string>? _earlyQuit; // session died before Connected — caller may retry
        public event Action? SessionConnected;      // stream actually up (after any retries)

        private ChiakiStreamSession? _sess;
        private WriteableBitmap? _bmp;
        private DispatcherTimer? _pumpTimer;
        private bool _closing;
        private bool _connected;

        // input: keys held down, and the pad plugged into the PC. The pad is read
        // on its own thread, so everything that sends goes through _inputGate.
        private readonly System.Collections.Generic.HashSet<Key> _held = new();
        private readonly object _inputGate = new();
        private PadState _keys, _pad;
        private System.Threading.Thread? _padThread;
        private volatile bool _padRun;
        private volatile int _motors;   // vibration the console asks for, low<<8 | high
        private volatile bool _active = true;

        public RemotePlayWindow() : this(null, "") { } // designer

        public RemotePlayWindow(RemotePlayRegistration? reg, string ip, Action<string>? earlyQuit = null)
        {
            InitializeComponent();
            _reg = reg ?? new RemotePlayRegistration();
            _ip = ip;
            _earlyQuit = earlyQuit;
            TitleText.Text = Loc.T("📺 Remote Play — {0}", _reg.ServerNickname);
            Title = $"PS5 Suite — Remote Play ({_reg.ServerNickname})";
            Focusable = true;
            Activated += (_, _) =>
            {
                _active = true;
                _bindings = RemoteBindings.Load(RemoteBindings.FileName);
                if (!KeyboardPanel.IsVisible) Focus();
            };
            AddHandler(KeyDownEvent, HandleGameKeyDown, RoutingStrategies.Tunnel, true);
            AddHandler(KeyUpEvent, HandleGameKeyUp, RoutingStrategies.Tunnel, true);
            HostGrid.PointerReleased += CaptureMouse;
            UpdateInputHint();
            // the key-up of a held key goes to the other window: let go of all
            Deactivated += (_, _) =>
            {
                _active = false;
                ReleaseMouse();
                _held.Clear();
                _escapeHeld = false;
                lock (_inputGate) { _keys = PadState.Idle; _pad = PadState.Idle; Send(); }
            };
        }

        // "Play together": this window as a friend's screen and controller. No
        // session with a console — the picture comes from the host.
        private readonly PlayGuest? _guest;
        private PlayDecoder? _decoder;
        private WaveOutPlayer? _sound;
        private byte[]? _guestFrame;
        private GCHandle _guestPin;
        private const int GuestW = 1920, GuestH = 1088;

        internal RemotePlayWindow(PlayGuest guest) : this(null, "")
        {
            _guest = guest;
            AskBtn.IsVisible = true;
            TitleText.Text = Loc.T("🎮 Play together");
            Title = "PS5 Suite — " + Loc.T("Play together");
        }

        private void OnAskAgain(object? sender, RoutedEventArgs e) => _guest?.AskAgain();

        private PlayTalk? _talk;          // our microphone
        private PlayVoices? _voices;      // the others
        private long _noteUntil;          // a note stays readable this long

        // Hosting "Play together": this is the window the host looks at, so the
        // microphone is here too. It is the same one the main window shows.
        private void FollowHost()
        {
            var talk = PlayHost.Current?.Talk;
            if (talk != _talk)
            {
                if (_talk != null) _talk.Changed -= PaintMic;
                _talk = talk;
                if (_talk != null) _talk.Changed += PaintMic;
            }
            MicBtn.IsVisible = _talk != null && PlayMic.Supported;
            PaintMic();
        }

        private void PaintMic() => _talk?.Paint(MicBtn);

        private async void OnMic(object? sender, RoutedEventArgs e)
        {
            if (_talk == null) return;
            try
            {
                await _talk.PressAsync(s =>
                {
                    _noteUntil = Environment.TickCount64 + 5000;
                    BarStatusText.Text = s;
                });
            }
            catch (Exception ex) { BarStatusText.Text = $"❌ {ex.Message}"; }
        }

        private void StartGuest()
        {
            var guest = _guest!;
            _decoder = new PlayDecoder();
            if (WaveOutPlayer.Supported) _sound = new WaveOutPlayer();
            _guestFrame = new byte[GuestW * GuestH * 4];
            _guestPin = GCHandle.Alloc(_guestFrame, GCHandleType.Pinned);
            OverlayText.TextWrapping = Avalonia.Media.TextWrapping.Wrap;
            OverlayText.Margin = new Thickness(30, 0, 30, 14);
            guest.Video += (sample, hevc) => _decoder?.Push(sample, hevc);
            guest.Sound += pcm => _sound?.Push(pcm, 48000, 2);
            _talk = new PlayTalk(guest.SendVoice);
            _talk.Changed += PaintMic;
            var voices = _voices = new PlayVoices();
            guest.Voice += (who, packed) => voices.Play(who, packed);
            MicBtn.IsVisible = PlayMic.Supported;
            guest.Status += s => Ui(() =>
            {
                if (Environment.TickCount64 > _noteUntil) BarStatusText.Text = s;
                if (!_connected) OverlayText.Text = s;
            });
            guest.Ended += why => Ui(() => StreamEnded(why));
            _pumpTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(8) };
            _pumpTimer.Tick += (_, _) => PumpGuest();
            _pumpTimer.Start();
            guest.Start();
        }

        private void PumpGuest()
        {
            PollMouse();
            _sound?.Pump();
            var frame = _guestFrame;
            if (_decoder == null || frame == null) return;
            if (!_decoder.Pull(_guestPin.AddrOfPinnedObject(), GuestW * 4, GuestH, out int w, out int h)) return;
            if (!_connected)
            {
                _connected = true;
                Overlay.IsVisible = false;
            }
            Show(frame, GuestW * 4, w, h);
        }

        // Restart the session against a new host in the same window — used
        // when the direct path proves dead and the caller has a relay ready.
        public void SwitchHost(string ip)
        {
            if (_closing) return;
            ResetInput();
            ChiakiStreamSession? s;
            lock (_inputGate) { s = _sess; _sess = null; }
            Task.Run(() => s?.Dispose());
            _ip = ip;
            _connected = false;
            Overlay.IsVisible = true;
            OverlayProgress.IsVisible = true;
            HideKeyboard();
            BarStatusText.Text = Loc.T("Reconnecting…");
            StartSession();
        }

        // No more retries: show why the stream never started.
        public void GiveUp(string message)
        {
            if (!_closing) StreamEnded(message);
        }

        protected override void OnOpened(EventArgs e)
        {
            base.OnOpened(e);
            if (_guest != null) StartGuest();
            else
            {
                PlayHost.CurrentChanged += FollowHost;
                FollowHost();
                StartSession();
            }
            StartPad();
        }

        // ---------------- controller on the PC ----------------

        private void StartPad()
        {
            if (!OperatingSystem.IsWindows() && !OperatingSystem.IsMacOS()) return;
            _padRun = true;
            _padThread = new System.Threading.Thread(PadLoop) { IsBackground = true, Name = "gamepad" };
            _padThread.Start();
        }

        private void PadLoop()
        {
            var pad = new GamepadInput();
            string shown = "";
            int motors = 0;   // what the pad was last told
            // without this Windows stretches a short sleep to about 16 ms
            bool fine = OperatingSystem.IsWindows() && timeBeginPeriod(1) == 0;
            try
            {
                while (_padRun)
                {
                    var now = _active ? pad.Read() : PadState.Idle;
                    lock (_inputGate)
                    {
                        if (!_active) now = PadState.Idle;
                        if (now != _pad) { _pad = now; Send(); }
                    }
                    if (pad.Name != shown)
                    {
                        shown = pad.Name;
                        string text = shown.Length > 0 ? $"🎮 {shown}" : "";
                        App.LogToFile($"[rp] controller: {(shown.Length > 0 ? shown : "none")}");
                        Ui(() =>
                        {
                            _padName = text;
                            if (text.Length != 0) ReleaseMouse();
                            UpdateInputHint();
                        });
                    }
                    int want = _active ? _motors : 0;
                    if (want != motors) { motors = want; pad.Vibrate((byte)(want >> 8), (byte)want); }
                    System.Threading.Thread.Sleep(3);
                }
            }
            catch (Exception ex) { App.LogToFile($"[rp] controller stopped: {ex.Message}"); }
            finally
            {
                if (motors != 0) pad.Vibrate(0, 0);   // do not leave it shaking
                if (fine) timeEndPeriod(1);
            }
        }

        [DllImport("winmm.dll")] private static extern uint timeBeginPeriod(uint ms);
        [DllImport("winmm.dll")] private static extern uint timeEndPeriod(uint ms);

        // ---------------- stream lifecycle ----------------

        private void StartSession()
        {
            OverlayText.Text = Loc.T("Starting stream…");
            var sess = new ChiakiStreamSession();
            _sess = sess;
            if (!_sess.LibAvailable)
            {
                Fail(Loc.T("Streaming engine (ps5chiaki) not found next to PS5 Suite"));
                return;
            }
            _sess.LogMessage += OnLog;
            _sess.Connected += () => Ui(() =>
            {
                if (sess != _sess) return;
                _connected = true;
                Overlay.IsVisible = false;
                BarStatusText.Text = Loc.T("Connected");
                App.LogToFile("[rp] session CONNECTED");
                SessionConnected?.Invoke();
            });
            _sess.Quit += reason =>
            {
                App.LogToFile($"[rp] session QUIT: {reason}");
                if (_closing || sess != _sess) return;   // we ended it ourselves
                if (!_connected && _earlyQuit != null) { _earlyQuit(reason); return; }
                Ui(() => StreamEnded(Loc.T("Stream ended ({0})", reason)));
            };
            _sess.PinRequest += incorrect => Ui(() =>
                OverlayText.Text = incorrect ? Loc.T("PIN incorrect — try again") : Loc.T("PS5 asks for PIN"));
            _sess.Nickname += nick => Ui(() => TitleText.Text = Loc.T("📺 Remote Play — {0}", nick));
            _sess.FrameAvailable += OnFrameAvailable;
            _motors = 0;
            _sess.Rumble += (low, high) => { if (sess == _sess) _motors = (low << 8) | high; };
            _sess.KeyboardOpen += text => Ui(() => { if (sess == _sess) ShowKeyboard(text); });
            _sess.KeyboardText += text => Ui(() => { if (sess == _sess && KeyboardPanel.IsVisible) KeyboardBox.Text = text; });
            _sess.KeyboardClosed += () => Ui(() => { if (sess == _sess) HideKeyboard(); });

            if (!_sess.Start(_reg, _ip))
            {
                Fail(Loc.T("Could not start stream session"));
                return;
            }

            _pumpTimer?.Stop();
            _pumpTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(8) };
            _pumpTimer.Tick += (_, _) => Pump();
            _pumpTimer.Start();
        }

        // Frame availability is signalled from chiaki's decode thread; actual
        // pull + blit happens here at ~120Hz so we never render stale frames.
        private void OnFrameAvailable() { /* flag consumed by Pump() timer */ }

        private void Pump()
        {
            var s = _sess;
            if (s == null) return;
            PollMouse();
            s.PumpAudio();
            var frame = s.PullFrame(out int w, out int h);
            if (frame == null) return;
            Show(frame, s.FrameStride, w, h);
        }

        private void Show(byte[] frame, int srcStride, int w, int h)
        {
            if (_bmp == null || _bmp.PixelSize.Width != w || _bmp.PixelSize.Height != h)
            {
                _bmp = new WriteableBitmap(new PixelSize(w, h), new Vector(96, 96),
                    PixelFormat.Bgra8888, AlphaFormat.Opaque);
                VideoImage.Source = _bmp;
            }

            using (var fb = _bmp.Lock())
            {
                int dstStride = fb.RowBytes;
                int rowBytes = Math.Min(w * 4, Math.Min(srcStride, dstStride));
                for (int y = 0; y < h; y++)
                    Marshal.Copy(frame, y * srcStride, (IntPtr)(fb.Address.ToInt64() + (long)y * dstStride), rowBytes);
            }
            VideoImage.InvalidateVisual();
        }

        private void Ui(Action a) => Dispatcher.UIThread.Post(a);

        private void OnLog(int level, string msg)
        {
            App.LogToFile($"[chiaki:{level}] {msg}");
            // surface fatal errors early; keep the rest on the status bar
            Ui(() => { if (!_connected) BarStatusText.Text = msg; });
        }

        // ---------------- controls ----------------

        private void OnFullscreen(object? sender, RoutedEventArgs e)
        {
            WindowState = WindowState == WindowState.FullScreen ? WindowState.Normal : WindowState.FullScreen;
        }

        private void OnDisconnect(object? sender, RoutedEventArgs e) => Close();

        private void Fail(string msg)
        {
            OverlayText.Text = $"❌ {msg}";
            OverlayProgress.IsVisible = false;
        }

        private void StreamEnded(string msg)
        {
            _pumpTimer?.Stop();
            _connected = false;
            ResetInput();
            _motors = 0;
            if (_closing) return;
            HideKeyboard();
            Overlay.IsVisible = true;
            OverlayProgress.IsVisible = false;
            OverlayText.Text = msg;
            // the last picture stays behind it: give the words their own ground
            OverlayText.Background = new Avalonia.Media.SolidColorBrush(Avalonia.Media.Color.FromArgb(210, 0, 0, 0));
            OverlayText.Foreground = Avalonia.Media.Brushes.White;
            OverlayText.Padding = new Thickness(14, 10);
            BarStatusText.Text = Loc.T("Disconnected");
        }

        protected override void OnClosing(WindowClosingEventArgs e)
        {
            _closing = true;
            ResetInput();
            _pumpTimer?.Stop();
            _padRun = false;
            ChiakiStreamSession? s;
            lock (_inputGate) { s = _sess; _sess = null; }
            Task.Run(() => s?.Dispose()); // stop+join blocks; don't hold the UI
            PlayHost.CurrentChanged -= FollowHost;
            if (_talk != null) _talk.Changed -= PaintMic;
            if (_guest != null)
            {
                _talk?.Dispose();
                _guest.Dispose();
                _voices?.Dispose();
                _decoder?.Dispose();
                _decoder = null;
                _sound?.Dispose();
                _sound = null;
                _guestFrame = null;
                if (_guestPin.IsAllocated) _guestPin.Free();
            }
            base.OnClosing(e);
        }

        // ---------------- the PS5's on-screen keyboard ----------------

        private void ShowKeyboard(string text)
        {
            ResetInput();   // typing must not press buttons
            KeyboardBox.Text = text;
            KeyboardPanel.IsVisible = true;
            Dispatcher.UIThread.Post(() => { KeyboardBox.Focus(); KeyboardBox.CaretIndex = text.Length; });
        }

        private void HideKeyboard()
        {
            if (!KeyboardPanel.IsVisible) return;
            KeyboardPanel.IsVisible = false;
            Focusable = true;
            Focus();   // keys go to the game again
        }

        private void OnKeyboardSend(object? sender, RoutedEventArgs e)
        {
            _sess?.SubmitKeyboard(KeyboardBox.Text ?? "");
            HideKeyboard();
        }

        private void OnKeyboardCancel(object? sender, RoutedEventArgs e)
        {
            _sess?.CancelKeyboard();
            HideKeyboard();
        }

        // ---------------- input ----------------

        private RemoteBindings _bindings = RemoteBindings.Load(RemoteBindings.FileName);
        private string _padName = "";
        private bool _captured, _escapeHeld;
        private readonly MouseLook _look = new();
        private long _lastSample;
        private short _rx, _ry;
        private uint _mouseButtons;

        [StructLayout(LayoutKind.Sequential)]
        private struct MouseSample
        {
            public double Dx, Dy;
            public uint Held, Pressed;
        }
        [DllImport("SuiteMac")] private static extern int sm_mouse_capture();
        [DllImport("SuiteMac")] private static extern void sm_mouse_release();
        [DllImport("SuiteMac")] private static extern int sm_mouse_poll(out MouseSample sample);

        private async void OnControls(object? sender, RoutedEventArgs e)
        {
            ResetInput();
            await new RemoteControlsWindow().ShowDialog(this);
            _bindings = RemoteBindings.Load(RemoteBindings.FileName);
            if (!_closing && !KeyboardPanel.IsVisible) Focus();
        }

        private void UpdateInputHint()
        {
            PadText.Text = _padName.Length > 0 ? _padName : !OperatingSystem.IsMacOS() ? "" :
                _captured ? "Mouse active · Esc to release" : "Click video to aim";
        }

        private void CaptureMouse(object? sender, PointerReleasedEventArgs e)
        {
            if (!OperatingSystem.IsMacOS() || !_active || !_connected || _closing ||
                _padName.Length > 0 || _captured || KeyboardPanel.IsVisible ||
                e.InitialPressMouseButton != MouseButton.Left) return;
            Focus();
            if (sm_mouse_capture() == 0)
            {
                PadText.Text = "Click video to retry";
                return;
            }
            _captured = true;
            _lastSample = Stopwatch.GetTimestamp();
            UpdateInputHint();
            e.Handled = true;
        }

        private void PollMouse()
        {
            if (!_captured) return;
            if (!_active || _closing || sm_mouse_poll(out var sample) == 0)
            {
                ReleaseMouse();
                return;
            }
            long now = Stopwatch.GetTimestamp();
            var ms = Stopwatch.GetElapsedTime(_lastSample, now).TotalMilliseconds;
            _lastSample = now;
            var (x, y) = _look.Sample(sample.Dx, sample.Dy, ms, _bindings);
            var buttons = sample.Held | sample.Pressed;
            if (x == _rx && y == _ry && buttons == _mouseButtons) return;
            (_rx, _ry, _mouseButtons) = (x, y, buttons);
            SendKeys();
        }

        private void ReleaseMouse()
        {
            if (!_captured) return;
            _captured = false;
            sm_mouse_release();
            _look.Reset();
            _mouseButtons = 0;
            _rx = _ry = 0;
            SendKeys();
            UpdateInputHint();
        }

        private void ResetInput()
        {
            _held.Clear();
            _escapeHeld = false;
            ReleaseMouse();
            SendKeys();
        }

        private void HandleGameKeyDown(object? sender, KeyEventArgs e)
        {
            if (!_active || _closing || e.KeyModifiers.HasFlag(KeyModifiers.Meta)) return;
            if (KeyboardPanel.IsVisible)
            {
                if (e.Key == Key.Enter) { e.Handled = true; OnKeyboardSend(this, e); }
                else if (e.Key == Key.Escape) { e.Handled = true; OnKeyboardCancel(this, e); }
                return;
            }
            if (e.Key == Key.Escape && (_captured || _escapeHeld))
            {
                _escapeHeld = true;
                ReleaseMouse();
                e.Handled = true;
                return;
            }
            if (!_connected || !_bindings.Uses(e.Key)) return;
            e.Handled = true;
            if (_held.Add(e.Key)) SendKeys();
        }

        private void HandleGameKeyUp(object? sender, KeyEventArgs e)
        {
            if (e.Key == Key.Escape) _escapeHeld = false;
            if (!_held.Remove(e.Key)) return;
            e.Handled = true;
            SendKeys();
        }

        private void SendKeys()
        {
            var state = _bindings.State(_held, _mouseButtons, _rx, _ry);
            lock (_inputGate)
            {
                if (_keys == state) return;
                _keys = state;
                Send();
            }
        }

        // callers hold _inputGate
        private void Send()
        {
            var s = _keys.Or(_pad);
            _guest?.SetInput(s);
            _sess?.SetController(s.Buttons, s.Lx, s.Ly, s.Rx, s.Ry, s.L2, s.R2);
        }
    }
}
