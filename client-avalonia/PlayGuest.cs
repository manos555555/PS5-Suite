// "Play together", the friend's end: finds the host by the play code, receives
// picture and sound, and sends what is pressed. No PS5, no account needed.

using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Linq;
using System.Net;
using System.Security.Cryptography;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;

namespace PS5Suite
{
    // Turns the host's coded pictures into pixels on a PC (a phone has its own
    // decoder). Pictures arrive on one thread and are taken on another.
    internal sealed class PlayDecoder : IDisposable
    {
        private readonly object _lock = new();
        private IntPtr _dec;
        private bool _hevc, _closed;

        public void Push(byte[] sample, bool hevc)
        {
            lock (_lock)
            {
                if (_closed) return;
                if (_dec == IntPtr.Zero || hevc != _hevc)
                {
                    if (_dec != IntPtr.Zero) ChiakiNative.pc_dec_free(_dec);
                    ChiakiNative.pc_init();
                    _dec = ChiakiNative.pc_dec_create(hevc ? 1 : 0);
                    _hevc = hevc;
                }
                if (_dec != IntPtr.Zero) ChiakiNative.pc_dec_push(_dec, sample, sample.Length);
            }
        }

        public bool Pull(IntPtr dst, int stride, int height, out int w, out int h)
        {
            w = h = 0;
            lock (_lock)
                return !_closed && _dec != IntPtr.Zero &&
                       ChiakiNative.pc_dec_pull_bgra(_dec, dst, stride, height, out w, out h) == 1;
        }

        public void Dispose()
        {
            lock (_lock)
            {
                _closed = true;
                if (_dec != IntPtr.Zero) ChiakiNative.pc_dec_free(_dec);
                _dec = IntPtr.Zero;
            }
        }
    }

    internal sealed class PlayGuest : IDisposable
    {
        public event Action<byte[], bool>? Video;    // one coded picture, is it H.265
        public event Action<byte[]>? Sound;          // 48 kHz stereo 16-bit
        public event Action<int, byte[]>? Voice;     // who spoke, a packed piece
        public event Action<string>? Status;         // one line for the screen
        public event Action<string>? Ended;          // nothing more will come

        private readonly string _code, _name;
        private readonly CancellationTokenSource _cts = new();
        private PlaySocket? _socket;
        private SecureSession? _secure;
        private IPEndPoint? _peer;
        private long _heard;
        private int _over;

        private readonly object _inputLock = new();
        private PadState _input;
        private bool _inputDirty = true;
        private uint _inputSeq;

        private bool _hevc;
        public bool HasPicture { get; private set; }

        public PlayGuest(string code, string name) { _code = code; _name = name; }

        public void Start() => _ = Task.Run(async () =>
        {
            try { await RunAsync(_cts.Token); }
            catch (OperationCanceledException) { }
            catch (Exception ex) { Finish("❌ " + ex.Message); }
        });

        public void SetInput(PadState p)
        {
            lock (_inputLock)
            {
                if (p == _input) return;
                _input = p;
                _inputDirty = true;
            }
            SendInput();
        }

        public void AskAgain() => Put(new byte[] { Play.AskAgain });

        // what our microphone heard, for the others
        public void SendVoice(byte[] packed)
        {
            var p = new byte[1 + packed.Length];
            p[0] = Play.Voice;
            packed.CopyTo(p, 1);
            Put(p);
        }

        // ---------------- meeting ----------------

        private sealed class Answer
        {
            public string[]? c { get; set; }
            public string? s { get; set; }
            public string? e { get; set; }
        }

        private async Task RunAsync(CancellationToken ct)
        {
            Status?.Invoke(Loc.T("Looking for the host…"));
            _socket = new PlaySocket();
            var mine = await _socket.AddressesAsync(upnp: false, ct);
            var id = Convert.ToHexString(RandomNumberGenerator.GetBytes(8));
            var key = Play.MeetKey(_code);
            var join = JsonSerializer.SerializeToUtf8Bytes(new
            {
                j = id,
                n = _name,
                c = mine,
                t = DateTimeOffset.UtcNow.ToUnixTimeSeconds()
            });

            var found = new TaskCompletionSource<Answer>(TaskCreationOptions.RunContinuationsAsynchronously);
            using var meet = CancellationTokenSource.CreateLinkedTokenSource(ct);
            foreach (var node in SuiteLink.BrokerNodes())
                _ = Task.Run(() => AskAsync(node, id, key, Play.Seal(key, join), found, meet.Token));
            var first = await Task.WhenAny(found.Task, Task.Delay(15000, ct));
            meet.Cancel();
            ct.ThrowIfCancellationRequested();
            if (first != found.Task) { Finish(Loc.T("Nobody answered. Check the play code, and that the host has pressed Start.")); return; }

            var answer = found.Task.Result;
            if (answer.e == "full") { Finish(Loc.T("All the places are taken.")); return; }
            if (answer.s == null || answer.c == null) { Finish(Loc.T("Nobody answered. Check the play code, and that the host has pressed Start.")); return; }
            _secure = Play.Session(id, Convert.FromBase64String(answer.s), host: false);
            var theirs = answer.c.Take(12).Select(a => IPEndPoint.TryParse(a, out var e) ? e : null)
                .Where(e => e is { Port: > 0 }).Select(e => e!).ToList();

            Status?.Invoke(Loc.T("Host found — opening the way…"));
            new Thread(() => ReceiveLoop(theirs, ct)) { IsBackground = true, Name = "play-guest" }.Start();
            _ = Task.Run(() => InputLoop(ct), ct);
        }

        private async Task AskAsync(string node, string id, byte[] key, byte[] join,
            TaskCompletionSource<Answer> found, CancellationToken ct)
        {
            try
            {
                using var mq = new MiniMqtt(null);
                if (!await mq.ConnectAsync(node, 1883, Array.Empty<string>(), MiniMqtt.NewClientId("ptjoin"), ct)) return;
                var mine = $"{Play.Topic(_code)}/{id}";
                await mq.SubscribeAsync(mine, ct);
                long asked = 0;
                while (!ct.IsCancellationRequested && !mq.Broken)
                {
                    if (Environment.TickCount64 - asked > 2500)   // QoS0 may lose it
                    {
                        asked = Environment.TickCount64;
                        await mq.PublishBytesAsync(Play.Topic(_code) + "/j", join, ct);
                    }
                    var (topic, payload) = await mq.ReadPublishRawAsync(500, ct);
                    if (topic != mine || payload == null || Play.Open(key, payload) is not { } plain) continue;
                    if (JsonSerializer.Deserialize<Answer>(plain) is { } a) found.TrySetResult(a);
                    return;
                }
            }
            catch (OperationCanceledException) { }
            catch (Exception ex) { Play.Log($"broker {node}: {ex.Message}"); }
        }

        // ---------------- the stream ----------------

        private sealed class Frame
        {
            public byte[]?[] Parts = Array.Empty<byte[]?>();
            public int Have;
            public byte Flags;
            public bool Complete => Have == Parts.Length;
        }

        private readonly Dictionary<uint, Frame> _frames = new();
        private uint _next, _newest;
        private bool _anyFrame, _waitKey = true;
        private long _gapSince, _nackedAt, _keyAskedAt;

        private void Put(byte[] plain)
        {
            var to = _peer;
            var secure = _secure;
            if (to != null && secure != null) _socket?.Send(secure.Seal(plain), to);
        }

        private void ReceiveLoop(List<IPEndPoint> theirs, CancellationToken ct)
        {
            var buf = new byte[2048];
            long born = Environment.TickCount64, greeted = 0;
            while (!ct.IsCancellationRequested && _over == 0)
            {
                long now = Environment.TickCount64;
                if (_peer == null)
                {
                    if (now - born > 18000)
                    {
                        Finish(Loc.T("The host was found, but no direct way to them opened. Try another network (Wi-Fi instead of mobile data, or the other way round)."));
                        break;
                    }
                    if (now - greeted > 150)
                    {
                        greeted = now;
                        foreach (var c in theirs) _socket!.Send(_secure!.Seal(new byte[] { Play.Hello, 0 }), c);
                    }
                }
                else if (now - _heard > 10000) { Finish(Loc.T("The connection to the host was lost.")); break; }

                if (_socket!.Receive(buf, 5, out int n, out var from))
                {
                    var p = _secure!.Open(buf.AsSpan(0, n));
                    if (p != null && p.Length > 0)
                    {
                        if (_peer == null)
                        {
                            _peer = from;
                            Status?.Invoke(Loc.T("Connected — waiting for the picture…"));
                        }
                        else if (now - _heard > 1500) _peer = from;
                        _heard = now;
                        Handle(p);
                    }
                }
                if (_peer != null) Deliver(now);
            }
        }

        private void Handle(byte[] p)
        {
            switch (p[0])
            {
                case Play.Hello:
                    if (p.Length > 1 && p[1] == 0) Put(new byte[] { Play.Hello, 1 });
                    break;
                case Play.Video when p.Length >= 10:
                {
                    uint id = BinaryPrimitives.ReadUInt32BigEndian(p.AsSpan(1));
                    int i = BinaryPrimitives.ReadUInt16BigEndian(p.AsSpan(5));
                    int count = BinaryPrimitives.ReadUInt16BigEndian(p.AsSpan(7));
                    if (count is 0 or > 2000 || i >= count) break;
                    if (_anyFrame && (int)(id - _next) < 0) break;   // already past it
                    if (!_frames.TryGetValue(id, out var f))
                        _frames[id] = f = new Frame { Parts = new byte[]?[count], Flags = p[9] };
                    if (i >= f.Parts.Length || f.Parts[i] != null) break;
                    f.Parts[i] = p.AsSpan(10).ToArray();
                    f.Have++;
                    if (!_anyFrame) { _anyFrame = true; _next = id; _newest = id; }
                    else if ((int)(id - _newest) > 0) _newest = id;
                    break;
                }
                case Play.Audio when p.Length > 3:
                    Sound?.Invoke(Adpcm.Decode(p.AsSpan(3)));
                    break;
                case Play.Voice when p.Length > 5:
                    Voice?.Invoke(p[1], p.AsSpan(2).ToArray());
                    break;
                case Play.State when p.Length >= 4:
                    _hevc = p[3] == 1;
                    switch (p[1])
                    {
                        case Play.Removed: Finish(Loc.T("The host ended your turn.")); break;
                        case Play.Stopped: Finish(Loc.T("The host stopped playing together.")); break;
                        case Play.NoPicture: Status?.Invoke(Loc.T("Connected — the host has not opened the picture yet.")); break;
                        case Play.NoConsole: Status?.Invoke(Loc.T("Connected — the console did not give you a controller yet.")); break;
                        case Play.Playing: Status?.Invoke(Loc.T("You are player {0}", p[2])); break;
                    }
                    break;
            }
        }

        private void Emit(Frame f)
        {
            var sample = new byte[f.Parts.Sum(x => x!.Length)];
            int at = 0;
            foreach (var part in f.Parts) { part!.CopyTo(sample, at); at += part.Length; }
            HasPicture = true;
            Video?.Invoke(sample, _hevc);
        }

        // Hands pictures over in order. A picture that stays incomplete is asked
        // for again; if it never comes, everything waits for the next key picture.
        private void Deliver(long now)
        {
            if (!_anyFrame) return;
            if (_waitKey)
            {
                foreach (var id in _frames.Keys.Where(k => (int)(k - _next) >= 0).OrderBy(k => (int)(k - _next)).ToList())
                {
                    var f = _frames[id];
                    if (!f.Complete || (f.Flags & (Play.FlagKey | Play.FlagHeader)) == 0) continue;
                    Emit(f);
                    _frames.Remove(id);
                    if ((f.Flags & Play.FlagKey) != 0)
                    {
                        _waitKey = false;
                        _next = id + 1;
                        foreach (var old in _frames.Keys.Where(k => (int)(k - _next) < 0).ToList()) _frames.Remove(old);
                        break;
                    }
                }
                if (_waitKey)
                {
                    foreach (var old in _frames.Keys.Where(k => (int)(_newest - k) > 90).ToList()) _frames.Remove(old);
                    if (now - _keyAskedAt > 700) { _keyAskedAt = now; Put(new byte[] { Play.KeyRequest }); }
                    return;
                }
            }

            while (_frames.TryGetValue(_next, out var ready) && ready.Complete)
            {
                Emit(ready);
                _frames.Remove(_next++);
                _gapSince = 0;
            }
            bool behind = (int)(_newest - _next) > 0 || _frames.ContainsKey(_next);
            if (!behind) { _gapSince = 0; return; }
            if (_gapSince == 0) { _gapSince = now; return; }
            if (now - _gapSince > 400 || (int)(_newest - _next) > 60)
            {
                _waitKey = true;
                _gapSince = 0;
                return;
            }
            // the newest picture may simply still be arriving
            if (now - _gapSince < 25 || now - _nackedAt < 60) return;
            _nackedAt = now;
            var missing = _frames.TryGetValue(_next, out var part)
                ? Enumerable.Range(0, part.Parts.Length).Where(i => part.Parts[i] == null).Take(200).ToList()
                : new List<int>();
            var ask = new byte[6 + missing.Count * 2];
            ask[0] = Play.Nack;
            BinaryPrimitives.WriteUInt32BigEndian(ask.AsSpan(1), _next);
            ask[5] = (byte)missing.Count;
            for (int i = 0; i < missing.Count; i++)
                BinaryPrimitives.WriteUInt16BigEndian(ask.AsSpan(6 + i * 2), (ushort)missing[i]);
            Put(ask);
        }

        // ---------------- what is pressed ----------------

        private void SendInput()
        {
            var p = new byte[19];
            lock (_inputLock)
            {
                p[0] = Play.Input;
                BinaryPrimitives.WriteUInt32BigEndian(p.AsSpan(1), ++_inputSeq);
                BinaryPrimitives.WriteUInt32BigEndian(p.AsSpan(5), _input.Buttons);
                BinaryPrimitives.WriteInt16BigEndian(p.AsSpan(9), _input.Lx);
                BinaryPrimitives.WriteInt16BigEndian(p.AsSpan(11), _input.Ly);
                BinaryPrimitives.WriteInt16BigEndian(p.AsSpan(13), _input.Rx);
                BinaryPrimitives.WriteInt16BigEndian(p.AsSpan(15), _input.Ry);
                p[17] = _input.L2;
                p[18] = _input.R2;
                Put(p);
            }
        }

        // repeated all the time: a lost packet is made good by the next one
        private async Task InputLoop(CancellationToken ct)
        {
            int quiet = 0;
            while (!ct.IsCancellationRequested && _over == 0)
            {
                bool dirty;
                lock (_inputLock) { dirty = _inputDirty; _inputDirty = false; }
                if (dirty) quiet = 0;
                // fast for a moment after a change, then a heartbeat
                if (dirty || ++quiet < 8 || quiet % 4 == 0) SendInput();
                await Task.Delay(20, ct);
            }
        }

        private void Finish(string why)
        {
            if (Interlocked.Exchange(ref _over, 1) != 0) return;
            Ended?.Invoke(why);
        }

        public void Dispose()
        {
            if (Interlocked.Exchange(ref _over, 1) == 0)
                for (int i = 0; i < 3; i++) Put(new byte[] { Play.Bye });
            _cts.Cancel();
            var s = _socket;
            var secure = _secure;
            _ = Task.Delay(300).ContinueWith(_ => { s?.Dispose(); secure?.Dispose(); }, TaskScheduler.Default);
        }
    }
}
