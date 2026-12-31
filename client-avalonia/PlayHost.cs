// "Play together", the host's end: waits for friends who hold the play code,
// sends them the picture and sound of this app's Remote Play session, and
// gives each one a controller of their own on the console.

using System;
using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Linq;
using System.Net;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;
using static PS5Suite.ChiakiNative;

namespace PS5Suite
{
    // The extra controllers, over one connection to the payload: they live
    // exactly as long as it does.
    internal sealed class PlayPads : IDisposable
    {
        private const byte CmdVpad = 0x8B;
        private readonly object _lock = new();
        private readonly string _host;
        private readonly int _port;
        private TcpClient? _tcp;
        private int _used;

        public PlayPads(string host, int port) { _host = host; _port = port; }

        private NetworkStream Stream()
        {
            if (_tcp == null)
            {
                var t = new TcpClient { NoDelay = true };
                if (!t.ConnectAsync(_host, _port).Wait(6000)) { t.Dispose(); throw new TimeoutException("console"); }
                t.ReceiveTimeout = 15000;
                t.SendTimeout = 5000;
                _tcp = t;
            }
            return _tcp.GetStream();
        }

        private void Write(string text)
        {
            var data = Encoding.ASCII.GetBytes(text);
            var f = new byte[5 + data.Length];
            f[0] = CmdVpad;
            BinaryPrimitives.WriteInt32LittleEndian(f.AsSpan(1), data.Length);
            data.CopyTo(f, 5);
            Stream().Write(f);
        }

        private (byte Code, string Body) Ask(string text)
        {
            Write(text);
            var head = new byte[5];
            Stream().ReadExactly(head);
            int n = BinaryPrimitives.ReadInt32LittleEndian(head.AsSpan(1));
            if (n < 0 || n > 4096) throw new InvalidOperationException("bad reply");
            var body = new byte[n];
            Stream().ReadExactly(body);
            return (head[0], Encoding.UTF8.GetString(body));
        }

        private void Drop()
        {
            _tcp?.Dispose();
            _tcp = null;
            _used = 0;
        }

        // null when the payload can add controllers, else the reason
        public string? Check()
        {
            lock (_lock)
            {
                try
                {
                    var (code, body) = Ask("list");
                    return code == 3 ? null : ConsoleText.Show(body);
                }
                catch (Exception ex) { Drop(); return ex.Message; }
            }
        }

        // how many users are signed in to the console (four is full), or 0
        public int Users()
        {
            lock (_lock)
            {
                try
                {
                    var (code, body) = Ask("users");
                    return code == 3 && int.TryParse(body, out int n) ? n : 0;
                }
                catch (Exception ex) { Play.Log("users: " + ex.Message); Drop(); return 0; }
            }
        }

        // the slot of the new controller, or -1 with the reason
        public int Add(out string why)
        {
            lock (_lock)
            {
                why = "";
                try
                {
                    var (code, body) = Ask("add");
                    if (code == 3 && int.TryParse(body.Split(' ')[0], out int slot)) { _used++; return slot; }
                    why = ConsoleText.Show(code == 2 ? body : "the console's payload is too old");
                }
                catch (Exception ex) { why = ex.Message; Drop(); }
                return -1;
            }
        }

        public void Remove(int slot)
        {
            lock (_lock)
            {
                if (slot < 0 || _tcp == null) return;
                try { Ask("del " + slot); _used--; }
                catch (Exception ex) { Play.Log($"pad remove: {ex.Message}"); Drop(); }
                if (_used <= 0) Drop();
            }
        }

        // false when the controller is gone and has to be added again
        public bool Send(int slot, PadState p, bool allowPs)
        {
            uint b = 0;
            void Map(uint from, uint to) { if ((p.Buttons & from) != 0) b |= to; }
            Map(BTN_CROSS, 0x4000); Map(BTN_MOON, 0x2000); Map(BTN_BOX, 0x8000); Map(BTN_PYRAMID, 0x1000);
            Map(BTN_DPAD_LEFT, 0x80); Map(BTN_DPAD_RIGHT, 0x20); Map(BTN_DPAD_UP, 0x10); Map(BTN_DPAD_DOWN, 0x40);
            Map(BTN_L1, 0x400); Map(BTN_R1, 0x800); Map(BTN_L2, 0x100); Map(BTN_R2, 0x200);
            Map(BTN_L3, 0x2); Map(BTN_R3, 0x4); Map(BTN_OPTIONS, 0x8); Map(BTN_SHARE, 0x1);
            Map(BTN_TOUCHPAD, 0x100000);
            if (allowPs) Map(BTN_PS, 0x10000);
            int side = (p.Buttons & BTN_PAD_LEFT) != 0 ? 1 : (p.Buttons & BTN_PAD_RIGHT) != 0 ? 2 : 0;
            static int U(short v) => (v + 32768) >> 8;
            lock (_lock)
            {
                if (_tcp == null) return false;
                try { Write($"s {slot} {b:x} {U(p.Lx)} {U(p.Ly)} {U(p.Rx)} {U(p.Ry)} {p.L2} {p.R2} {side}"); return true; }
                catch (Exception ex) { Play.Log($"pad input: {ex.Message}"); Drop(); return false; }
            }
        }

        public void Dispose() { lock (_lock) Drop(); }
    }

    internal sealed class PlayHost : IDisposable
    {
        public const int MaxFriends = 3;

        public static PlayHost? Current { get; private set; }
        public static event Action? CurrentChanged;

        internal PlayTalk Talk { get; }        // the host's own microphone
        public string Code { get; }
        public bool AllowPsButton { get; set; }
        public event Action? Changed;          // who is here
        public event Action<string>? Status;   // one line for the screen

        private readonly PlayPads _pads;
        private readonly CancellationTokenSource _cts = new();
        private readonly ConcurrentDictionary<string, Friend> _friends = new();
        // the greetings we have had, each with what we answered: a caller who asks
        // again did not get it, and is told the same once more
        private readonly Dictionary<string, byte[]?> _seenJoins = new();
        private ChiakiStreamSession? _source;
        private Action<byte[]>? _onVideo;
        private Action<byte[], int, int>? _onPcm;
        private Adpcm.Channel _left, _right;
        private ushort _audioSeq;
        private long _idrAt;
        private bool _hevc;
        private byte[]? _header;
        private readonly PlayVoices _voices = new();   // the friends, heard here
        private int _speaker;                          // 0 is the host itself

        public sealed record Who(string Id, string Name, bool Connected, int Player);

        public IReadOnlyList<Who> Friends => _friends.Values
            .Select(f => new Who(f.Id, f.Name, f.Connected, f.Slot >= 0 ? f.Slot + 2 : 0))
            .OrderBy(w => w.Player).ToList();

        public PlayHost(string consoleHost, int consolePort, string code)
        {
            Code = code;
            _pads = new PlayPads(consoleHost, consolePort);
            Talk = new PlayTalk(SendVoice);
        }

        public void Start()
        {
            Current?.Dispose();
            Current = this;
            CurrentChanged?.Invoke();
            ChiakiStreamSession.VideoStarted += Attach;
            if (ChiakiStreamSession.ActiveVideo is { } running) Attach(running);
            foreach (var node in SuiteLink.BrokerNodes())
                _ = Task.Run(() => ListenAsync(node, _cts.Token));
            _ = Task.Run(() => HouseKeep(_cts.Token));
        }

        // ---------------- the picture and the sound ----------------

        private void Attach(ChiakiStreamSession s)
        {
            Detach();
            _source = s;
            _hevc = s.IsHevc;
            _header = s.VideoHeader;
            _onVideo = OnVideo;
            _onPcm = OnPcm;
            s.VideoSample += _onVideo;
            // phones hand over the sound still packed, so only a PC host has it
            if (!OperatingSystem.IsAndroid()) s.Pcm += _onPcm;
            foreach (var f in _friends.Values) f.NeedKey = true;
            RequestKey();
        }

        private void Detach()
        {
            var s = _source;
            _source = null;
            if (s == null) return;
            if (_onVideo != null) s.VideoSample -= _onVideo;
            if (_onPcm != null) s.Pcm -= _onPcm;
        }

        private bool HasPicture => _source is { Streaming: true };

        private void RequestKey()
        {
            long now = Environment.TickCount64;
            if (now - Interlocked.Read(ref _idrAt) < 800) return;
            Interlocked.Exchange(ref _idrAt, now);
            try { _source?.RequestIdr(); }
            catch (Exception ex) { Play.Log($"key picture: {ex.Message}"); }
        }

        private void OnVideo(byte[] sample)
        {
            byte flags = Play.VideoFlags(sample, _hevc);
            if ((flags & Play.FlagHeader) != 0) _header = sample;
            foreach (var f in _friends.Values)
            {
                if (!f.Connected) continue;
                if (f.NeedKey)
                {
                    if ((flags & Play.FlagKey) == 0)
                    {
                        if ((flags & Play.FlagHeader) != 0) f.QueueVideo(sample, flags);
                        else RequestKey();
                        continue;
                    }
                    // the decoder wants to know the picture's shape first
                    if ((flags & Play.FlagHeader) == 0 && _header != null)
                        f.QueueVideo(_header, Play.FlagHeader);
                    f.NeedKey = false;
                }
                f.QueueVideo(sample, flags);
            }
        }

        private void OnPcm(byte[] pcm, int rate, int channels)
        {
            if (rate != 48000 || channels != 2 || _friends.IsEmpty) return;
            for (int at = 0; at < pcm.Length / 4; at += 480)
            {
                var data = Adpcm.Encode(pcm, at, Math.Min(480, pcm.Length / 4 - at), ref _left, ref _right);
                var p = new byte[3 + data.Length];
                p[0] = Play.Audio;
                BinaryPrimitives.WriteUInt16BigEndian(p.AsSpan(1), _audioSeq++);
                data.CopyTo(p, 3);
                foreach (var f in _friends.Values)
                    if (f.Connected) f.Queue(p);
            }
        }

        // ---------------- talking ----------------

        // what the host's own microphone heard
        public void SendVoice(byte[] packed) => Pass(0, packed, null);

        private void Heard(Friend from, byte[] packed)
        {
            _voices.Play(from.Speaker, packed);
            Pass(from.Speaker, packed, from);
        }

        private void Pass(int who, byte[] packed, Friend? from)
        {
            var p = new byte[2 + packed.Length];
            p[0] = Play.Voice;
            p[1] = (byte)who;
            packed.CopyTo(p, 2);
            foreach (var f in _friends.Values)
                if (f != from && f.Connected) f.Queue(p);
        }

        // ---------------- meeting ----------------

        private async Task ListenAsync(string node, CancellationToken ct)
        {
            var topic = Play.Topic(Code) + "/j";
            var key = Play.MeetKey(Code);
            while (!ct.IsCancellationRequested)
            {
                try
                {
                    using var mq = new MiniMqtt(null);
                    if (await mq.ConnectAsync(node, 1883, Array.Empty<string>(), MiniMqtt.NewClientId("pthost"), ct))
                    {
                        await mq.SubscribeAsync(topic, ct);
                        long pinged = Environment.TickCount64;
                        while (!ct.IsCancellationRequested && !mq.Broken)
                        {
                            var (t, payload) = await mq.ReadPublishRawAsync(1000, ct);
                            if (t == topic && payload != null && Play.Open(key, payload) is { } plain)
                                if (OnJoin(plain, node, key, ct) is { } again)
                                    await mq.PublishBytesAsync(again.Topic, again.Answer, ct);
                            if (Environment.TickCount64 - pinged > 25000)
                            {
                                pinged = Environment.TickCount64;
                                await mq.PingAsync(ct);
                            }
                        }
                    }
                }
                catch (OperationCanceledException) { break; }
                catch (Exception ex) { Play.Log($"broker {node}: {ex.Message}"); }
                try { await Task.Delay(3000, ct); } catch (OperationCanceledException) { break; }
            }
        }

        private sealed class Join
        {
            public string? j { get; set; }
            public string? n { get; set; }
            public string[]? c { get; set; }
            public long t { get; set; }
        }

        private (string Topic, byte[] Answer)? OnJoin(byte[] plain, string node, byte[] key, CancellationToken ct)
        {
            Join? join;
            try { join = JsonSerializer.Deserialize<Join>(plain); }
            catch (JsonException) { return null; }
            if (join?.j is not { Length: 16 } id || join.c == null ||
                !id.All(Uri.IsHexDigit) ||
                Math.Abs(DateTimeOffset.UtcNow.ToUnixTimeSeconds() - join.t) > 600) return null;
            lock (_seenJoins)
            {
                if (_seenJoins.TryGetValue(id, out var told))      // repeated, or by another broker
                    return told == null ? null : ($"{Play.Topic(Code)}/{id}", told);
                _seenJoins[id] = null;
            }
            var name = new string((join.n ?? "").Where(c => !char.IsControl(c)).Take(24).ToArray()).Trim();
            if (name.Length == 0) name = "?";
            _ = Task.Run(async () =>
            {
                try { await WelcomeAsync(id, name, join.c, node, key, ct); }
                catch (OperationCanceledException) { }
                catch (Exception ex) { Play.Log($"join: {ex.Message}"); }
            });
            return null;
        }

        private async Task WelcomeAsync(string id, string name, string[] theirs, string node, byte[] key, CancellationToken ct)
        {
            var full = _friends.Count >= MaxFriends;
            var secret = RandomNumberGenerator.GetBytes(32);
            var socket = full ? null : new PlaySocket();
            var mine = socket == null ? new List<string>() : await socket.AddressesAsync(upnp: true, ct);

            var answer = JsonSerializer.SerializeToUtf8Bytes(new
            {
                c = mine,
                s = Convert.ToBase64String(secret),
                e = full ? "full" : ""
            });
            var sealedAnswer = Play.Seal(key, answer);
            lock (_seenJoins) _seenJoins[id] = sealedAnswer;
            using (var mq = new MiniMqtt(null))
            {
                if (await mq.ConnectAsync(node, 1883, Array.Empty<string>(), MiniMqtt.NewClientId("ptans"), ct))
                    await mq.PublishBytesAsync($"{Play.Topic(Code)}/{id}", sealedAnswer, ct);
                await Task.Delay(300, ct);
            }
            if (socket == null) return;

            var friend = new Friend(this, id, name, socket, Play.Session(id, secret, host: true),
                theirs.Take(12).Select(a => IPEndPoint.TryParse(a, out var e) ? e : null)
                      .Where(e => e is { Port: > 0 }).Select(e => e!).ToList());
            _friends[id] = friend;
            Status?.Invoke(Loc.T("{0} is connecting…", name));
            Changed?.Invoke();
            friend.Start();
        }

        // ---------------- friends ----------------

        public void Remove(string id)
        {
            if (_friends.TryGetValue(id, out var f)) f.End(Play.Removed, Loc.T("{0} was removed", f.Name));
        }

        private async Task HouseKeep(CancellationToken ct)
        {
            while (!ct.IsCancellationRequested)
            {
                foreach (var f in _friends.Values) f.Tick();
                try { await Task.Delay(400, ct); } catch (OperationCanceledException) { break; }
            }
        }

        private sealed class Friend
        {
            private readonly PlayHost _host;
            private readonly PlaySocket _socket;
            private readonly SecureSession _secure;
            private readonly List<IPEndPoint> _candidates;
            private readonly BlockingCollection<byte[]> _out = new(4000);
            private readonly Dictionary<uint, byte[][]> _sent = new();
            private readonly object _videoLock = new();
            private readonly long _born = Environment.TickCount64;
            private IPEndPoint? _peer;
            private long _heard;
            private uint _frame, _inputSeq;
            private bool _inputSeen;
            private PadState _last;
            private int _ended;
            private long _padTried;

            public string Id { get; }
            public string Name { get; }
            public int Speaker { get; }
            public int Slot { get; private set; } = -1;
            public bool Connected => _peer != null && _ended == 0;
            public volatile bool NeedKey = true;

            public Friend(PlayHost host, string id, string name, PlaySocket socket, SecureSession secure,
                List<IPEndPoint> candidates)
            {
                _host = host; Id = id; Name = name; _socket = socket; _secure = secure; _candidates = candidates;
                Speaker = Interlocked.Increment(ref host._speaker) % 255 + 1;
            }

            public void Start()
            {
                new Thread(ReceiveLoop) { IsBackground = true, Name = "play-in" }.Start();
                new Thread(SendLoop) { IsBackground = true, Name = "play-out" }.Start();
            }

            public void Queue(byte[] plain)
            {
                if (_ended == 0) _out.TryAdd(plain);   // a full queue drops: it is live
            }

            public void QueueVideo(byte[] sample, byte flags)
            {
                lock (_videoLock)
                {
                    uint id = _frame++;
                    int count = Math.Max(1, (sample.Length + Play.Chunk - 1) / Play.Chunk);
                    var packets = new byte[count][];
                    for (int i = 0; i < count; i++)
                    {
                        int len = Math.Min(Play.Chunk, sample.Length - i * Play.Chunk);
                        var p = new byte[10 + len];
                        p[0] = Play.Video;
                        BinaryPrimitives.WriteUInt32BigEndian(p.AsSpan(1), id);
                        BinaryPrimitives.WriteUInt16BigEndian(p.AsSpan(5), (ushort)i);
                        BinaryPrimitives.WriteUInt16BigEndian(p.AsSpan(7), (ushort)count);
                        p[9] = flags;
                        Buffer.BlockCopy(sample, i * Play.Chunk, p, 10, len);
                        packets[i] = p;
                        Queue(p);
                    }
                    _sent[id] = packets;          // kept a while, for what gets lost
                    _sent.Remove(id - 180);
                }
            }

            private void Put(byte[] plain, IPEndPoint to) => _socket.Send(_secure.Seal(plain), to);

            private void SendLoop()
            {
                // A key picture is a hundred packets and more: spread out rather
                // than all at once, at most some 4000 a second (about 30 Mbit/s).
                // Counted against the clock, since a short sleep on Windows can
                // last 15 ms.
                const double Gap = 0.25, Burst = 10;
                var clock = System.Diagnostics.Stopwatch.StartNew();
                double due = 0;
                try
                {
                    foreach (var p in _out.GetConsumingEnumerable())
                    {
                        var to = _peer;
                        if (to == null) continue;
                        Put(p, to);
                        double now = clock.Elapsed.TotalMilliseconds;
                        due = Math.Max(due + Gap, now - Burst);
                        if (due - now >= 1) Thread.Sleep((int)(due - now));
                    }
                }
                catch (Exception ex) { Play.Log($"send: {ex.Message}"); }
            }

            private void ReceiveLoop()
            {
                var buf = new byte[2048];
                long greeted = 0;
                while (_ended == 0)
                {
                    long now = Environment.TickCount64;
                    if (_peer == null)
                    {
                        if (now - _born > 20000) { End(Play.Removed, Loc.T("{0} could not be reached", Name)); break; }
                        if (now - greeted > 150)
                        {
                            greeted = now;
                            foreach (var c in _candidates) Put(new byte[] { Play.Hello, 0 }, c);
                        }
                    }
                    if (!_socket.Receive(buf, 50, out int n, out var from)) continue;
                    var p = _secure.Open(buf.AsSpan(0, n));
                    if (p == null || p.Length == 0) continue;

                    if (_peer == null)
                    {
                        _peer = from;
                        _heard = now;
                        NeedKey = true;
                        Play.Log($"friend connected from {(from.AddressFamily == AddressFamily.InterNetworkV6 ? "IPv6" : "IPv4")}");
                        Put(new byte[] { Play.Hello, 1 }, from);
                        // a new controller makes the console ask who holds it, and
                        // while it asks Remote Play does not start: picture first
                        if (_host.HasPicture) AddPad();
                        _host.RequestKey();
                        _host.Status?.Invoke(Loc.T("{0} joined", Name));
                        _host.Changed?.Invoke();
                    }
                    else if (!from.Equals(_peer))
                    {
                        if (now - _heard < 1500) { if (p[0] == Play.Hello) continue; }
                        else _peer = from;   // authentic and the old address is quiet
                    }
                    _heard = now;
                    Handle(p);
                }
            }

            private void Handle(byte[] p)
            {
                switch (p[0])
                {
                    case Play.Hello:
                        if (p.Length > 1 && p[1] == 0 && _peer != null) Put(new byte[] { Play.Hello, 1 }, _peer);
                        break;
                    case Play.Input when p.Length >= 19:
                    {
                        uint seq = BinaryPrimitives.ReadUInt32BigEndian(p.AsSpan(1));
                        if (_inputSeen && (int)(seq - _inputSeq) <= 0) break;   // late
                        _inputSeen = true;
                        _inputSeq = seq;
                        _last = new PadState(
                            BinaryPrimitives.ReadUInt32BigEndian(p.AsSpan(5)),
                            BinaryPrimitives.ReadInt16BigEndian(p.AsSpan(9)),
                            BinaryPrimitives.ReadInt16BigEndian(p.AsSpan(11)),
                            BinaryPrimitives.ReadInt16BigEndian(p.AsSpan(13)),
                            BinaryPrimitives.ReadInt16BigEndian(p.AsSpan(15)),
                            p[17], p[18]);
                        if (Slot >= 0 && !_host._pads.Send(Slot, _last, _host.AllowPsButton)) Slot = -1;
                        break;
                    }
                    case Play.Nack when p.Length >= 6:
                    {
                        uint id = BinaryPrimitives.ReadUInt32BigEndian(p.AsSpan(1));
                        byte[][]? packets;
                        lock (_videoLock) _sent.TryGetValue(id, out packets);
                        if (packets == null) break;
                        int wanted = p[5];
                        if (wanted == 0) foreach (var q in packets) Queue(q);
                        else
                            for (int i = 0; i < wanted && 8 + i * 2 <= p.Length; i++)
                            {
                                int at = BinaryPrimitives.ReadUInt16BigEndian(p.AsSpan(6 + i * 2));
                                if (at < packets.Length) Queue(packets[at]);
                            }
                        break;
                    }
                    case Play.KeyRequest:
                        NeedKey = true;
                        _host.RequestKey();
                        break;
                    case Play.AskAgain:
                        // a new controller makes the console ask who holds it
                        if (Environment.TickCount64 - _padTried < 3000) break;
                        if (Slot >= 0) { _host._pads.Remove(Slot); Slot = -1; }
                        AddPad();
                        break;
                    case Play.Voice when p.Length is > 4 and <= 400:
                        _host.Heard(this, p.AsSpan(1).ToArray());
                        break;
                    case Play.Bye:
                        End(0, Loc.T("{0} left", Name));
                        break;
                }
            }

            private void AddPad()
            {
                _padTried = Environment.TickCount64;
                Slot = _host._pads.Add(out var why);
                if (Slot < 0)
                {
                    Play.Log($"no controller: {why}");
                    _host.Status?.Invoke(Loc.T("No controller for {0}: {1}", Name, why));
                }
                _host.Changed?.Invoke();
            }

            public void Tick()
            {
                if (_ended != 0 || _peer == null) return;
                long now = Environment.TickCount64;
                if (now - _heard > 8000) { End(0, Loc.T("{0} lost the connection", Name)); return; }
                if (Slot < 0 && _host.HasPicture && now - _padTried > 5000) AddPad();
                byte state = !_host.HasPicture ? Play.NoPicture : Slot < 0 ? Play.NoConsole : Play.Playing;
                Queue(new byte[] { Play.State, state, (byte)Math.Max(0, Slot + 2), (byte)(_host._hevc ? 1 : 0) });
            }

            public void End(byte state, string message)
            {
                if (Interlocked.Exchange(ref _ended, 1) != 0) return;
                var to = _peer;
                if (to != null && state != 0)
                    for (int i = 0; i < 3; i++) Put(new byte[] { Play.State, state, 0, 0 }, to);
                if (Slot >= 0) { _host._pads.Remove(Slot); Slot = -1; }
                _out.CompleteAdding();
                _host._friends.TryRemove(Id, out _);
                _host.Status?.Invoke(message);
                _host.Changed?.Invoke();
                // the threads notice _ended within their waits
                _ = Task.Delay(500).ContinueWith(_ => { _socket.Dispose(); _secure.Dispose(); }, TaskScheduler.Default);
            }
        }

        public void Dispose()
        {
            Talk.Dispose();
            if (Current == this)
            {
                Current = null;
                CurrentChanged?.Invoke();
            }
            ChiakiStreamSession.VideoStarted -= Attach;
            _cts.Cancel();
            Detach();
            foreach (var f in _friends.Values) f.End(Play.Stopped, Loc.T("Play together stopped"));
            _pads.Dispose();
            _voices.Dispose();
        }
    }
}
