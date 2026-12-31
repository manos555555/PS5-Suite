using System;
using System.Collections.Generic;
using System.Linq;
using System.Net;
using System.Net.Sockets;
using System.Threading;
using System.Threading.Tasks;

// MQTT relay tunnel — guaranteed fallback when NAT hole punching can't work
// (CGNAT / symmetric NAT on either side). Same local-proxy layout as
// PunchTunnel so chiaki/protocol just use 127.0.0.1, but the transport is
// the broker the console already polls:
//   phone -> console: ps5s/l/<code>/up   [chan][op][data]
//   console -> phone: ps5s/l/<code>/dn
//   chan 0 = TCP remoteplayd:9295, 1..3 = UDP 9295..9297, 4 = TCP suite port
//   op 0 = stream, 1 = close, 2 = datagram
// MQTT is one ordered TCP per direction — no seq/ack needed. Latency is
// higher than a punched path, fine for pairing + controller input.
public sealed class MqttTunnel : IDisposable
{
    private const int SuiteLocalPort = 19113;
    private const int Chunk = 1800;
    // The public relay nodes let 10 messages through at once and about 10 a
    // second after that, and drop the rest without a word.
    private const int BigChunk = 32000;     // once the console says it takes them
    private const int PaceMs = 130, PaceBurst = 5;   // well inside the limit
    private volatile bool _bigFrames;
    private readonly object _paceLock = new();
    private double _paceLeft = PaceBurst;
    private long _paceAt = Environment.TickCount64;

    private MiniMqtt? _mq;
    private string _up = "", _dn = "";
    private readonly Action<string>? _log;
    private CancellationTokenSource _cts = new();
    private readonly List<IDisposable> _listeners = new();
    private readonly Dictionary<int, IPEndPoint> _udpClients = new();
    private readonly Dictionary<int, UdpClient> _chanUdp = new();
    private TcpClient? _rpTcp;
    private TcpClient? _suiteTcp;
    private readonly object _tcpLock = new();
    // TCP frames on chans 0/4 carry [sess:2][conn:1] so frames belonging
    // to an older conn — or an entirely older client session still cached
    // on the console bridge — can never contaminate a fresh conn
    private readonly ushort _sess = (ushort)(1 + Random.Shared.Next(65535));
    private readonly Dictionary<byte, int> _tcpGen = new();
    private int _dbgDrops;

    private readonly byte[]? _psk;       // null = console without link keys
    private SecureSession? _secure;
    private const byte KeepaliveChan = 255;

    public bool Open { get; private set; }

    public MqttTunnel(Action<string>? log = null, byte[]? psk = null)
    {
        _log = log;
        _psk = psk;
    }

    // preferredNode: the broker node that carried the rendezvous answer —
    // the console's /up+/dn subscriptions live on the SAME mqtt session that
    // answered, so the tunnel must land on that node or relay frames cross
    // in the void. With a link key every node is greeted at once and the one
    // where the console answers wins.
    public async Task<bool> StartAsync(string code, CancellationToken ct,
        string? preferredNode = null)
    {
        code = code.Trim().ToUpperInvariant();
        _up = $"ps5s/l/{code}/up";
        _dn = $"ps5s/l/{code}/dn";
        var nodes = new List<string>();
        if (preferredNode != null) nodes.Add(preferredNode);
        foreach (var n in SuiteLink.BrokerNodes())
            if (!nodes.Contains(n)) nodes.Add(n);

        if (_psk == null)
        {
            _mq = new MiniMqtt(_log);
            if (!await _mq.ConnectAsync(nodes[0], 1883, nodes.Skip(1).ToArray(),
                    MiniMqtt.NewClientId("sltun"), ct))
                return false;
            if (!await _mq.SubscribeAsync(_dn, ct)) return false;
        }
        else
        {
            if (!await HandshakeAsync(nodes, ct)) return false;
        }

        Open = true;
        _ = Task.Run(() => RxLoop(_cts.Token));
        _ = Task.Run(() => PingLoop(_cts.Token));
        if (_secure != null) Send(KeepaliveChan, 0, null);   // confirms the session
        _log?.Invoke(_secure != null ? "mqtt relay up, encrypted"
                                     : global::PS5Suite.Loc.T("mqtt relay up (slower path, works through CGNAT)"));
        return true;
    }

    private async Task<bool> HandshakeAsync(List<string> nodes, CancellationToken ct)
    {
        using var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
        cts.CancelAfter(10000);
        // ONE greeting for every node: the nodes may share their messages,
        // and the console keeps only a few unconfirmed greetings — a separate
        // one per node would push out the very one that gets answered.
        var hs = new SecureHandshake(_psk!);
        // the first node is the one that just answered the rendezvous; the
        // rest join only if it stays silent
        var tries = nodes.Select((n, i) => GreetNodeAsync(n, hs, i == 0 ? 0 : 1200, cts.Token)).ToList();
        while (tries.Count > 0)
        {
            var done = await Task.WhenAny(tries);
            tries.Remove(done);
            var got = done.IsCompletedSuccessfully ? done.Result : null;
            if (got == null) continue;
            (_mq, _secure) = got.Value;
            cts.Cancel();
            foreach (var late in tries)
                _ = late.ContinueWith(t =>
                {
                    if (t.IsCompletedSuccessfully && t.Result is { } l)
                    { l.Mq.Dispose(); l.Session.Dispose(); }
                }, TaskScheduler.Default);
            return true;
        }
        ct.ThrowIfCancellationRequested();
        _log?.Invoke(global::PS5Suite.Loc.T("relay: the console did not answer (wrong link key, or it is offline)"));
        return false;
    }

    private async Task<(MiniMqtt Mq, SecureSession Session)?> GreetNodeAsync(
        string node, SecureHandshake hs, int afterMs, CancellationToken ct)
    {
        var mq = new MiniMqtt(null);
        try
        {
            await Task.Delay(afterMs, ct);
            if (await mq.ConnectAsync(node, 1883, Array.Empty<string>(),
                    MiniMqtt.NewClientId("sltun"), ct))
            {
                await mq.SubscribeAsync(_dn, ct);
                long sent = 0;
                while (!ct.IsCancellationRequested)
                {
                    if (Environment.TickCount64 - sent > 1500)   // QoS0 may lose it
                    {
                        sent = Environment.TickCount64;
                        await mq.PublishBytesAsync(_up, hs.Hello, ct);
                    }
                    var (topic, payload) = await mq.ReadPublishRawAsync(500, ct);
                    if (topic == _dn && payload != null && hs.Accept(payload) is { } s)
                        return (mq, s);
                    if (mq.Broken) break;
                }
            }
        }
        catch { }
        mq.Dispose();
        return null;
    }

    private Task Publish(byte[] frame) =>
        _mq?.PublishBytesAsync(_up, _secure?.Seal(frame) ?? frame, _cts.Token)
        ?? Task.CompletedTask;

    private void Send(byte chan, byte op, byte[]? data)
    {
        var f = new byte[2 + (data?.Length ?? 0)];
        f[0] = chan; f[1] = op;
        if (data != null) Buffer.BlockCopy(data, 0, f, 2, data.Length);
        try
        {
            _ = Publish(f);
            // uplink takion acks ride QoS0 too — a lost ack keeps lost video
            // units from being retransmitted, so duplicate chan-2 frames;
            // the console's takion dedups by seqnum
            if (chan == 2) _ = Publish(f);
        }
        catch { }
    }

    private async Task PaceAsync(CancellationToken ct)
    {
        while (true)
        {
            int wait;
            lock (_paceLock)
            {
                long now = Environment.TickCount64;
                _paceLeft = Math.Min(PaceBurst, _paceLeft + (now - _paceAt) / (double)PaceMs);
                _paceAt = now;
                if (_paceLeft >= 1) { _paceLeft -= 1; return; }
                wait = (int)((1 - _paceLeft) * PaceMs) + 1;
            }
            await Task.Delay(wait, ct);
        }
    }

    // TCP chans (0,4) tag every frame with [sess:2][conn:1]
    private async Task SendTcpAsync(byte chan, byte op, int conn, byte[]? data)
    {
        var f = new byte[5 + (data?.Length ?? 0)];
        f[0] = chan; f[1] = op;
        f[2] = (byte)(_sess >> 8); f[3] = (byte)_sess;
        f[4] = (byte)conn;
        if (data != null) Buffer.BlockCopy(data, 0, f, 5, data.Length);
        try
        {
            await PaceAsync(_cts.Token);
            await Publish(f);
        }
        catch { }
    }

    private async Task PingLoop(CancellationToken ct)
    {
        while (!ct.IsCancellationRequested)
        {
            try
            {
                await Task.Delay(25000, ct);
                await _mq!.PingAsync(ct);
                // the console drops idle bridges after 120 s
                if (_secure != null) Send(KeepaliveChan, 0, null);
            }
            catch (OperationCanceledException) { break; }
            catch { try { _cts.Cancel(); } catch { } break; }  // conn dead — kill tunnel
        }
        Open = false;
    }

    private async Task RxLoop(CancellationToken ct)
    {
        while (!ct.IsCancellationRequested)
        {
            string? topic; byte[]? f;
            try { (topic, f) = await _mq!.ReadPublishRawAsync(30000, ct); }
            catch { break; }
            if (_mq!.Broken) break;
            if (topic != _dn || f == null) continue;
            if (_secure != null) f = _secure.Open(f);   // forged or foreign -> null
            if (f == null || f.Length < 2) continue;
            byte chan = f[0], op = f[1];
            if (chan == KeepaliveChan) { if (op == 1) _bigFrames = true; continue; }
            if (chan == 0 || chan == 4)
            {
                // tagged TCP frame: [chan][op][sess:2][conn:1][data] —
                // anything not matching the live conn is dropped
                if (f.Length < 5) continue;
                ushort ts = (ushort)((f[2] << 8) | f[3]);
                int tc = f[4];
                TcpClient? tcp; int cur;
                lock (_tcpLock)
                {
                    cur = _tcpGen.TryGetValue(chan, out var g) ? g : -1;
                    tcp = chan == 4 ? _suiteTcp : _rpTcp;
                }
                if (ts != _sess || tc != cur)
                {
                    _log?.Invoke($"mqtt rx c{chan} o{op} drop tag {ts:x4}.{tc} (cur {cur})");
                    continue;
                }
                if (op == 0)
                {
                    if (tcp?.Connected == true)
                    {
                        var pl = f.AsSpan(5).ToArray();
                        try { await tcp.GetStream().WriteAsync(pl, ct); } catch { }
                    }
                }
                else if (op == 1) tcp?.Close();
                continue;
            }
            // op 3 = batched datagrams: [count:1]{[len:2][data]}x — the
            // console packs a whole video-burst into one publish
            if (op == 3 && chan >= 1 && chan <= 3)
            {
                if (!_udpClients.TryGetValue(chan, out var cli3))
                { if (_dbgDrops++ < 10) _log?.Invoke($"mqtt rx c{chan} o3 NO-CLIENT drop"); continue; }
                if (!_chanUdp.TryGetValue(chan, out var src3)) continue;
                int cnt = f[2], o = 3;
                for (int k = 0; k < cnt && o + 2 <= f.Length; k++)
                {
                    int dl = (f[o] << 8) | f[o + 1]; o += 2;
                    if (o + dl > f.Length) break;
                    src3.Send(f.AsSpan(o, dl), cli3);
                    o += dl;
                }
                continue;
            }
            var pl2 = f.AsSpan(2).ToArray();
            if (op == 2 && chan >= 1 && chan <= 3 &&
                     _udpClients.TryGetValue(chan, out var cli) &&
                     _chanUdp.TryGetValue(chan, out var src))
                src.Send(pl2, pl2.Length, cli); // datagram from bound port
        }
    }

    // withSuite: false when something else already serves the suite port.
    public void StartLocalProxies(bool withSuite = true)
    {
        foreach (var (port, chan) in new[] { (9295, (byte)0), (SuiteLocalPort, (byte)4) })
        {
            if (chan == 4 && !withSuite) continue;
            var l = new TcpListener(IPAddress.Loopback, port);
            l.Start();
            _listeners.Add(l);
            _ = Task.Run(() => TcpAcceptLoop(l, chan, _cts.Token));
        }
        for (byte i = 1; i <= 3; i++)
        {
            var u = new UdpClient(new IPEndPoint(IPAddress.Loopback, 9294 + i));
            _listeners.Add(u);
            _chanUdp[i] = u;
            byte chan = i;   // loop var is shared — capture a copy per task
            _ = Task.Run(() => UdpListenLoop(u, chan, _cts.Token));
        }
        _log?.Invoke($"local proxies up: tcp 9295, suite {SuiteLocalPort}, udp 9295-9297");
    }

    private async Task TcpAcceptLoop(TcpListener l, byte chan, CancellationToken ct)
    {
        while (!ct.IsCancellationRequested)
        {
            TcpClient c;
            try { c = await l.AcceptTcpClientAsync(ct); }
            catch { break; }
            c.NoDelay = true;
            c.ReceiveBufferSize = 256 * 1024;   // so the app's progress follows the link
            int gen;
            lock (_tcpLock)
            {
                gen = _tcpGen.TryGetValue(chan, out var g) ? g + 1 : 1;
                _tcpGen[chan] = gen;
                if (chan == 4) { _suiteTcp?.Close(); _suiteTcp = c; }
                else { _rpTcp?.Close(); _rpTcp = c; }
            }
            var self = c;
            _ = Task.Run(async () =>
            {
                var buf = new byte[BigChunk];
                try
                {
                    var st = self.GetStream();
                    while (true)
                    {
                        int max = _bigFrames ? BigChunk : Chunk;
                        int n = await st.ReadAsync(buf.AsMemory(0, max), ct);
                        if (n <= 0) break;
                        // gather what is still arriving: one large message, not many
                        while (n < max)
                        {
                            if (!st.DataAvailable) await Task.Delay(4, ct);
                            if (!st.DataAvailable) break;
                            int k = await st.ReadAsync(buf.AsMemory(n, max - n), ct);
                            if (k <= 0) break;
                            n += k;
                        }
                        await SendTcpAsync(chan, 0, gen, buf.AsSpan(0, n).ToArray());
                    }
                }
                catch { }
                await SendTcpAsync(chan, 1, gen, null);   // close tagged with our conn
                lock (_tcpLock)
                {
                    if (chan == 4 && _suiteTcp == self) _suiteTcp = null;
                    if (chan == 0 && _rpTcp == self) _rpTcp = null;
                }
                self.Dispose();
            });
        }
    }

    private async Task UdpListenLoop(UdpClient u, byte chan, CancellationToken ct)
    {
        while (!ct.IsCancellationRequested)
        {
            try
            {
                var rx = await u.ReceiveAsync(ct);
                _udpClients[chan] = rx.RemoteEndPoint;
                Send(chan, 2, rx.Buffer);
            }
            catch (SocketException) { }   // ICMP reset from a closed local port
            catch { break; }
        }
    }

    public void Dispose()
    {
        Open = false;
        try { _cts.Cancel(); } catch { }
        foreach (var l in _listeners)
        {
            try { (l as TcpListener)?.Stop(); (l as UdpClient)?.Dispose(); } catch { }
        }
        _rpTcp?.Close(); _suiteTcp?.Close();
        _mq?.Dispose();
        _secure?.Dispose();
    }
}
