// "Play together": talking while playing. The microphone is taken as 16 kHz
// mono in 20 ms pieces, packed with IMA ADPCM and sent over the same link as
// the game; the host passes each player's voice on to the others.

using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Media;
using Avalonia.Threading;
#if ANDROID
using Android.Media;
using Android.Media.Audiofx;
#endif

namespace PS5Suite
{
    // The microphone, on or off. Both sides of a game use it the same way.
    internal sealed class PlayTalk : IDisposable
    {
        private readonly Action<byte[]> _send;
        private PlayMic? _mic;
        private bool _busy, _closed;
        private DispatcherTimer? _meter;    // shows that the microphone hears something

        public bool On => _mic != null;

        public PlayTalk(Action<byte[]> send) => _send = send;

        // More than one window may show the same microphone: they all repaint
        // their button when it changes.
        public event Action? Changed;
        private string? _label;

        public void Paint(Button button)
        {
            button.Content = _label ?? Loc.T("🎤 Mic off");
            button.Background = new SolidColorBrush(Color.Parse(On ? "#1F7A36" : "#3E3E42"));
        }

        // Toggles, shows it on the buttons, and says what the player should know.
        public async Task PressAsync(Action<string> note)
        {
            bool was = On;
            var why = await ToggleAsync();
            _label = On ? Loc.T("🎤 Mic on") : Loc.T("🎤 Mic off");
            ShowLevel();
            Changed?.Invoke();
            if (why != null) note("❌ " + why);
            else if (On && !was) note(Loc.T("Use headphones, or the others hear the game through your microphone."));
        }

        // one to three filled dots while the microphone is on: how loud it is
        private void ShowLevel()
        {
            _meter?.Stop();
            _meter = null;
            if (_mic == null) return;
            var text = Loc.T("🎤 Mic on");
            _meter = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(150) };
            _meter.Tick += (_, _) =>
            {
                int peak = _mic?.TakePeak() ?? 0;
                int dots = peak > 8000 ? 3 : peak > 2500 ? 2 : peak > 600 ? 1 : 0;
                _label = text + "  " + new string('●', dots) + new string('○', 3 - dots);
                Changed?.Invoke();
            };
            _meter.Start();
        }

        // null when done, else why the microphone did not open
        public async Task<string?> ToggleAsync()
        {
            if (_busy || _closed) return null;
            if (_mic != null) { _mic.Dispose(); _mic = null; return null; }
            _busy = true;
            try
            {
                var mic = new PlayMic();
                mic.Packet += _send;
                var why = await mic.StartAsync();
                if (why != null || _closed) mic.Dispose();
                else _mic = mic;
                return why;
            }
            finally { _busy = false; }
        }

        public void Dispose()
        {
            _closed = true;
            _meter?.Stop();
            _meter = null;
            _mic?.Dispose();
            _mic = null;
        }
    }

    internal sealed class PlayMic : IDisposable
    {
        public static bool Supported => OperatingSystem.IsAndroid() || OperatingSystem.IsWindows();

        public const int Rate = 16000;
        private const int Bytes = 640;      // 20 ms of 16-bit mono

        public event Action<byte[]>? Packet;    // one packed piece

        private Adpcm.Channel _state;
        private volatile bool _stop;
        private Thread? _thread;

        private int _peak;                      // loudest sample since last asked

        public int TakePeak() => Interlocked.Exchange(ref _peak, 0);

        private void Emit(byte[] pcm)
        {
            int peak = 0;
            for (int i = 0; i + 1 < pcm.Length; i += 2)
                peak = Math.Max(peak, Math.Abs((int)BitConverter.ToInt16(pcm, i)));
            if (peak > _peak) _peak = peak;
            Packet?.Invoke(Adpcm.EncodeMono(pcm, ref _state));
        }

        private void Run(ThreadStart loop)
        {
            _thread = new Thread(loop) { IsBackground = true, Name = "play-mic" };
            _thread.Start();
        }

#if ANDROID
        public async Task<string?> StartAsync()
        {
            var activity = PS5Suite.Android.MainActivity.Instance;
            if (activity == null || !await activity.AskMicrophoneAsync())
                return Loc.T("Microphone permission was not given.");

            int min = AudioRecord.GetMinBufferSize(Rate, ChannelIn.Mono, global::Android.Media.Encoding.Pcm16bit);
            // the "voice call" source: the phone takes out what its own speaker plays
            var rec = new AudioRecord(AudioSource.VoiceCommunication, Rate, ChannelIn.Mono,
                global::Android.Media.Encoding.Pcm16bit, Math.Max(min, Bytes * 4));
            if (rec.State != State.Initialized) { rec.Release(); return Loc.T("No microphone was found."); }
            var echo = AcousticEchoCanceler.IsAvailable ? AcousticEchoCanceler.Create(rec.AudioSessionId) : null;
            var noise = NoiseSuppressor.IsAvailable ? NoiseSuppressor.Create(rec.AudioSessionId) : null;
            echo?.SetEnabled(true);
            noise?.SetEnabled(true);
            rec.StartRecording();
            Run(() =>
            {
                var piece = new byte[Bytes];
                try
                {
                    while (!_stop)
                    {
                        int have = 0;
                        while (have < Bytes && !_stop)
                        {
                            int n = rec.Read(piece, have, Bytes - have);
                            if (n <= 0) return;
                            have += n;
                        }
                        if (!_stop) Emit(piece);
                    }
                }
                catch (Exception ex) { Play.Log($"microphone: {ex.Message}"); }
                finally
                {
                    try { rec.Stop(); } catch (Java.Lang.IllegalStateException) { }
                    echo?.Release();
                    noise?.Release();
                    rec.Release();
                }
            });
            return null;
        }
#else
        [StructLayout(LayoutKind.Sequential)]
        private struct WaveFormatEx
        {
            public ushort wFormatTag, nChannels;
            public uint nSamplesPerSec, nAvgBytesPerSec;
            public ushort nBlockAlign, wBitsPerSample, cbSize;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct WaveHdr
        {
            public IntPtr lpData;
            public uint dwBufferLength, dwBytesRecorded;
            public IntPtr dwUser;
            public uint dwFlags, dwLoops;
            public IntPtr lpNext, reserved;
        }

        private const uint WHDR_DONE = 1;
        private const int Buffers = 8;

        [DllImport("winmm.dll")] private static extern int waveInOpen(out IntPtr hwi, IntPtr dev, ref WaveFormatEx fmt, IntPtr cb, IntPtr inst, uint flags);
        [DllImport("winmm.dll")] private static extern int waveInPrepareHeader(IntPtr hwi, IntPtr hdr, int size);
        [DllImport("winmm.dll")] private static extern int waveInUnprepareHeader(IntPtr hwi, IntPtr hdr, int size);
        [DllImport("winmm.dll")] private static extern int waveInAddBuffer(IntPtr hwi, IntPtr hdr, int size);
        [DllImport("winmm.dll")] private static extern int waveInStart(IntPtr hwi);
        [DllImport("winmm.dll")] private static extern int waveInReset(IntPtr hwi);
        [DllImport("winmm.dll")] private static extern int waveInClose(IntPtr hwi);

        public Task<string?> StartAsync() => Task.FromResult(Start());

        private string? Start()
        {
            if (!OperatingSystem.IsWindows()) return Loc.T("No microphone was found.");
            var fmt = new WaveFormatEx
            {
                wFormatTag = 1, nChannels = 1, nSamplesPerSec = Rate, wBitsPerSample = 16,
                nBlockAlign = 2, nAvgBytesPerSec = Rate * 2
            };
            if (waveInOpen(out var mic, new IntPtr(-1), ref fmt, IntPtr.Zero, IntPtr.Zero, 0) != 0)
                return Loc.T("No microphone was found.");
            int size = Marshal.SizeOf<WaveHdr>();
            var heads = new IntPtr[Buffers];
            for (int i = 0; i < Buffers; i++)
            {
                heads[i] = Marshal.AllocHGlobal(size);
                Marshal.StructureToPtr(new WaveHdr { lpData = Marshal.AllocHGlobal(Bytes), dwBufferLength = Bytes }, heads[i], false);
                waveInPrepareHeader(mic, heads[i], size);
                waveInAddBuffer(mic, heads[i], size);
            }
            waveInStart(mic);
            Run(() =>
            {
                var piece = new byte[Bytes];
                int next = 0;
                try
                {
                    while (!_stop)
                    {
                        // the driver hands the buffers back in the order it got them
                        var h = Marshal.PtrToStructure<WaveHdr>(heads[next]);
                        if ((h.dwFlags & WHDR_DONE) == 0) { Thread.Sleep(5); continue; }
                        if (h.dwBytesRecorded == Bytes)
                        {
                            Marshal.Copy(h.lpData, piece, 0, Bytes);
                            Emit(piece);
                        }
                        waveInAddBuffer(mic, heads[next], size);
                        next = (next + 1) % Buffers;
                    }
                }
                catch (Exception ex) { Play.Log($"microphone: {ex.Message}"); }
                finally
                {
                    waveInReset(mic);
                    foreach (var head in heads)
                    {
                        waveInUnprepareHeader(mic, head, size);
                        Marshal.FreeHGlobal(Marshal.PtrToStructure<WaveHdr>(head).lpData);
                        Marshal.FreeHGlobal(head);
                    }
                    waveInClose(mic);
                }
            });
            return null;
        }
#endif

        public void Dispose()
        {
            _stop = true;
            _thread?.Join(500);
        }
    }

    // What the others say: one output each, mixed by the system.
    internal sealed class PlayVoices : IDisposable
    {
#if ANDROID
        private readonly Dictionary<int, PlayPcmPlayer> _out = new();
#else
        private readonly Dictionary<int, WaveOutPlayer> _out = new();
#endif
        private bool _closed;

        public void Play(int who, ReadOnlySpan<byte> packed)
        {
            var pcm = Adpcm.DecodeMono(packed);
            if (pcm.Length == 0) return;
            lock (_out)
            {
                if (_closed) return;
                if (!_out.TryGetValue(who, out var o))
                {
                    if (_out.Count >= 8) return;
#if ANDROID
                    o = new PlayPcmPlayer(PlayMic.Rate, stereo: false);
#else
                    o = new WaveOutPlayer();
#endif
                    _out[who] = o;
                }
#if ANDROID
                o.Push(pcm);
#else
                o.Push(pcm, PlayMic.Rate, 1);
#endif
            }
        }

        public void Dispose()
        {
            lock (_out)
            {
                _closed = true;
                foreach (var o in _out.Values) o.Dispose();
                _out.Clear();
            }
        }
    }
}
