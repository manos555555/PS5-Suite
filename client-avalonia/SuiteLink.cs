using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Text.Json;
using System.Threading;
using System.Threading.Channels;
using System.Threading.Tasks;

// Suite Link rendezvous — resolves a 8-char console code to the console's
// currently advertised remote endpoint via a PUBLIC MQTT broker (QoS0).
// The broker only carries the endpoint advertisement; stream bytes never
// touch it. Console side publishes "SL1|<ipv4-or->|<ipv6-or->|<ts>" on
// ps5s/l/<CODE>/info after we ask on ps5s/l/<CODE>/req.

public sealed class SuiteLinkEndpoint
{
    public string Code { get; set; } = "";
    public string? Ipv4 { get; set; }
    public string? Ipv6 { get; set; }
    // Suite protocol port — direct over IPv6, UPnP-mapped over v4.
    public int SuitePort { get; set; }
    // Public v4 punch endpoint "ip:port" (from STUN) — used when neither
    // UPnP nor a working IPv6 path exists.
    public string? PunchEndpoint { get; set; }
    // The broker node that carried the console's rendezvous answer — the
    // console's relay session lives on the same node, so the tunnel must
    // connect there rather than to a random DNS answer.
    public string? BrokerNode { get; set; }
    // The console only talks to holders of its link key.
    public bool Secure { get; set; }
    public string Host => Ipv6 ?? Ipv4 ?? "";
    public string Mode => Ipv6 != null ? "ipv6" : "ipv4";
    public bool Reachable => Host.Length > 0;
}

public static class SuiteLink
{
    private const string BrokerHost = "broker.hivemq.com";
    private const int BrokerPort = 1883;
    // Extra candidates tried when DNS is unavailable. 54.36.178.177 was
    // removed — dead. The remaining IPs are hivemq nodes that may hold the
    // console if its own DNS lookup landed there.
    private static readonly string[] FallbackIps =
        { "44.232.241.40", "13.57.198.118", "5.196.95.208", "34.243.217.54" };

    // broker.hivemq.com is NOT one cluster behind its name — each DNS answer
    // is an independent node that does not share pub/sub with the others,
    // and the console sits on whichever node its own lookup produced.
    // Resolve the name to its IPv4 list (IPv6 blackholes on some networks)
    // and merge the static fallbacks; callers probe every candidate.
    internal static string[] BrokerNodes()
    {
        var list = new List<string>();
        try
        {
            foreach (var a in Dns.GetHostAddresses(BrokerHost))
                if (a.AddressFamily == AddressFamily.InterNetwork)
                    list.Add(a.ToString());
        }
        catch { }
        foreach (var f in FallbackIps)
            if (!list.Contains(f)) list.Add(f);
        return list.ToArray();
    }

    public static string StorePath =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "PS5Suite", "suite_link_consoles.json");

    private sealed class Store
    {
        public string? code { get; set; }
        public Dictionary<string, string> keys { get; set; } = new();
    }

    private static Store LoadStore()
    {
        try
        {
            if (File.Exists(StorePath) &&
                JsonSerializer.Deserialize<Store>(File.ReadAllText(StorePath)) is { } s)
            {
                s.keys ??= new();
                return s;
            }
        }
        catch { }
        return new Store();
    }

    private static void WriteStore(Store s)
    {
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(StorePath)!);
            File.WriteAllText(StorePath, JsonSerializer.Serialize(s));
        }
        catch { }
    }

    public static string? LoadSavedCode() => LoadStore().code;

    public static string? LoadSavedKey(string code) =>
        LoadStore().keys.TryGetValue(code.Trim().ToUpperInvariant(), out var k) &&
        SecureLink.IsValidKey(k) ? k : null;

    public static void SaveCode(string code)
    {
        var s = LoadStore();
        s.code = code;
        WriteStore(s);
    }

    // Keys are kept per console code, so several consoles can be remembered.
    public static void SaveKey(string code, string key)
    {
        if (!SecureLink.IsValidKey(key)) return;
        var s = LoadStore();
        s.keys[code.Trim().ToUpperInvariant()] = key;
        WriteStore(s);
    }

    // ---------------- Last-good endpoint cache ----------------
    // Resolved endpoints rarely change between sessions. Keeping the last
    // host/port per code lets the next connect skip the MQTT rendezvous
    // entirely when the cached endpoint still answers — a connect that used
    // to cost 2-15s of broker round-trips lands in milliseconds. Separate
    // file so SaveCode() never clobbers it.
    private static string CachePath =>
        Path.Combine(Path.GetDirectoryName(StorePath)!, "suite_link_endpoints.json");

    public static SuiteLinkEndpoint? LoadCachedEndpoint(string code)
    {
        try
        {
            if (!File.Exists(CachePath)) return null;
            using var doc = JsonDocument.Parse(File.ReadAllText(CachePath));
            code = code.Trim().ToUpperInvariant();
            if (!doc.RootElement.TryGetProperty(code, out var e)) return null;
            var host = e.TryGetProperty("host", out var h) ? h.GetString() : null;
            var port = e.TryGetProperty("port", out var p) && p.TryGetInt32(out var pi) ? pi : 0;
            if (string.IsNullOrEmpty(host) || port <= 0) return null;
            var ep = new SuiteLinkEndpoint { Code = code, SuitePort = port };
            if (host.Contains(':')) ep.Ipv6 = host; else ep.Ipv4 = host;
            // Dual-address entries remember both families so a healed v6 is
            // retried even after a session that only reached the v4.
            if (e.TryGetProperty("host6", out var h6) && h6.GetString() is { Length: > 0 } v6)
                ep.Ipv6 = v6;
            if (e.TryGetProperty("host4", out var h4) && h4.GetString() is { Length: > 0 } v4)
                ep.Ipv4 = v4;
            if (e.TryGetProperty("punch", out var pu) && pu.GetString() is { Length: > 0 } ps)
                ep.PunchEndpoint = ps;
            if (e.TryGetProperty("broker", out var b) && b.GetString() is { Length: > 0 } bn)
                ep.BrokerNode = bn;
            return ep;
        }
        catch { return null; }
    }

    public static void SaveCachedEndpoint(SuiteLinkEndpoint ep, string via)
    {
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(CachePath)!);
            var eps = new Dictionary<string, JsonElement>();
            if (File.Exists(CachePath))
            {
                using var doc = JsonDocument.Parse(File.ReadAllText(CachePath));
                foreach (var kv in doc.RootElement.EnumerateObject())
                    eps[kv.Name] = kv.Value.Clone();
            }
            using var ms = new MemoryStream();
            using (var w = new Utf8JsonWriter(ms))
            {
                w.WriteStartObject();
                foreach (var kv in eps)
                    if (kv.Key != ep.Code) { w.WritePropertyName(kv.Key); kv.Value.WriteTo(w); }
                w.WritePropertyName(ep.Code);
                w.WriteStartObject();
                w.WriteString("host", ep.Host);
                if (ep.Ipv6 != null) w.WriteString("host6", ep.Ipv6);
                if (ep.Ipv4 != null) w.WriteString("host4", ep.Ipv4);
                w.WriteNumber("port", ep.SuitePort);
                w.WriteString("punch", ep.PunchEndpoint ?? "");
                w.WriteString("broker", ep.BrokerNode ?? "");
                w.WriteString("via", via);
                w.WriteNumber("ts", DateTimeOffset.UtcNow.ToUnixTimeSeconds());
                w.WriteEndObject();
                w.WriteEndObject();
            }
            File.WriteAllText(CachePath, Encoding.UTF8.GetString(ms.ToArray()));
        }
        catch { }
    }

    // A public broker starts dropping messages from a client that opens a
    // connection to every node at each attempt: ask one node first and the
    // rest only when it has not answered.
    private const int SpreadAfterMs = 700;

    // Resolve code -> advertised endpoint. The console may sit on a broker
    // node that does not share messages with the others, so every node is
    // asked in the end; the one that answered last time goes first. The first
    // reply wins and is kept in BrokerNode for the relay tunnel.
    // wantSecure: we hold a link key, so give a console that speaks the
    // encrypted protocol a moment to answer past any older instance.
    public static async Task<SuiteLinkEndpoint?> ResolveAsync(
        string code, Action<string>? log = null,
        int timeoutMs = 15000, CancellationToken ct = default,
        bool wantSecure = false, string? preferredNode = null)
    {
        code = code.Trim().ToUpperInvariant();
        if (code.Length != 8) { log?.Invoke(global::PS5Suite.Loc.T("link code must be 8 chars")); return null; }

        using var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
        cts.CancelAfter(timeoutMs);
        var replies = Channel.CreateUnbounded<SuiteLinkEndpoint>();
        int connected = 0;
        var nodes = BrokerNodes().ToList();
        if (!string.IsNullOrEmpty(preferredNode))
        {
            nodes.Remove(preferredNode);
            nodes.Insert(0, preferredNode);
        }
        var asks = nodes
            .Select((n, i) => AskNodeAsync(n, code, replies.Writer,
                                           () => Interlocked.Increment(ref connected),
                                           i == 0 ? 0 : SpreadAfterMs, cts.Token))
            .ToList();
        _ = Task.WhenAll(asks).ContinueWith(
            _ => replies.Writer.TryComplete(), TaskScheduler.Default);

        SuiteLinkEndpoint? ep = null;
        try
        {
            ep = await replies.Reader.ReadAsync(cts.Token);
            if (wantSecure && !ep.Secure)
            {
                using var more = CancellationTokenSource.CreateLinkedTokenSource(cts.Token);
                more.CancelAfter(1500);
                while (!ep.Secure)
                {
                    var other = await replies.Reader.ReadAsync(more.Token);
                    if (other.Secure) ep = other;
                }
            }
        }
        catch (OperationCanceledException) { }
        catch (ChannelClosedException) { }
        cts.Cancel();

        if (ep == null)
        {
            if (!ct.IsCancellationRequested)
                log?.Invoke(connected == 0 ? global::PS5Suite.Loc.T("broker unreachable")
                    : global::PS5Suite.Loc.T("rendezvous timeout — console not answering (offline or not linked)"));
            return null;
        }
        log?.Invoke(ep.Reachable
            ? $"resolved {code} -> {ep.Host} ({ep.Mode}) via {ep.BrokerNode}"
            : $"console {code} found (no direct address — using punch/relay)");
        return ep;
    }

    private static async Task AskNodeAsync(string node, string code,
        ChannelWriter<SuiteLinkEndpoint> replies, Action onConnected, int afterMs,
        CancellationToken ct)
    {
        var infoTopic = $"ps5s/l/{code}/info";
        using var mq = new MiniMqtt(null);
        try
        {
            await Task.Delay(afterMs, ct);
            if (!await mq.ConnectAsync(node, BrokerPort, Array.Empty<string>(),
                    MiniMqtt.NewClientId("slcli"), ct)) return;
            onConnected();
            await mq.SubscribeAsync(infoTopic, ct);
            long asked = 0;
            while (!ct.IsCancellationRequested && !mq.Broken)
            {
                if (Environment.TickCount64 - asked > 3000)   // QoS0 may lose it
                {
                    asked = Environment.TickCount64;
                    await mq.PublishAsync($"ps5s/l/{code}/req", "HELLO", ct);
                }
                var (topic, payload) = await mq.ReadPublishAsync(1000, ct);
                if (topic != infoTopic || string.IsNullOrEmpty(payload)) continue;
                var ep = ParseInfo(code, payload);
                if (ep == null) continue;
                ep.BrokerNode = node;
                replies.TryWrite(ep);
            }
        }
        catch { }
    }

    // SL1|ip|v6|ts|suiteport|punch|k2
    private static SuiteLinkEndpoint? ParseInfo(string code, string payload)
    {
        var p = payload.Split('|');
        if (p.Length < 3 || p[0] != "SL1") return null;
        var ep = new SuiteLinkEndpoint
        {
            Code = code,
            Ipv4 = p[1] == "-" ? null : p[1],
            Ipv6 = p[2] == "-" ? null : p[2],
        };
        if (p.Length >= 5 && int.TryParse(p[4], out var sp)) ep.SuitePort = sp;
        if (p.Length >= 6 && p[5] != "-") ep.PunchEndpoint = p[5];
        ep.Secure = p.Length >= 7 && p[6] == "k2";
        return ep;
    }

    // Tell the console our public endpoint so it starts punching back at us.
    // brokerNode: the specific broker IP the console's session lives on
    // (from ep.BrokerNode) — HiveMQ nodes are independent and don't share
    // pub/sub, so the message MUST land on the console's own node.
    // hello: signed greeting, required by consoles with link keys.
    public static async Task SendPunchAsync(string code, string myEndpoint,
        Action<string>? log = null, CancellationToken ct = default,
        string? brokerNode = null, byte[]? hello = null)
    {
        try
        {
            code = code.Trim().ToUpperInvariant();
            using var mqtt = new MiniMqtt(log);
            if (!await mqtt.ConnectAsync(brokerNode ?? BrokerHost, BrokerPort,
                    brokerNode != null ? Array.Empty<string>() : FallbackIps,
                    MiniMqtt.NewClientId("slpn"), ct)) return;
            var msg = hello == null
                ? $"PUNCH|{myEndpoint}"
                : $"PUNCH2|{myEndpoint}|{Convert.ToHexString(hello)}";
            await mqtt.PublishAsync($"ps5s/l/{code}/req", msg, ct);
        }
        catch (Exception ex) { log?.Invoke($"punch req: {ex.Message}"); }
    }
}

internal sealed class MiniMqtt : IDisposable
{
    private TcpClient? _tcp;
    private NetworkStream? _ns;
    private ushort _pktid;
    private readonly Action<string>? _log;
    // Concurrent WriteAsyncs on one stream interleave bytes and corrupt the
    // MQTT framing (broker then drops the conn) — serialize every packet.
    private readonly SemaphoreSlim _wr = new(1, 1);
    // One reader at a time — a timed-out read must keep its task alive so
    // the next call completes the SAME packet instead of racing it.
    private Task<(int type, byte[] body)>? _pendingRead;

    public MiniMqtt(Action<string>? log) => _log = log;

    // Unique per connection: the broker drops the older session of a reused id.
    public static string NewClientId(string prefix) =>
        $"{prefix}-{Guid.NewGuid():N}"[..23];

    // Set once a read fails: the connection is gone.
    public bool Broken { get; private set; }

    // A broker counts as connected only once it answers CONNACK — some nodes
    // accept the TCP connection and then stay silent for ever.
    public async Task<bool> ConnectAsync(string host, int port, string[] fallbacks,
        string clientId, CancellationToken ct)
    {
        foreach (var target in new[] { host }.Concat(fallbacks))
        {
            try
            {
                _tcp = new TcpClient();
                // fat windows — the broker->phone hop runs at ~450ms RTT, and
                // window/RTT hard-caps how much video the relay can deliver
                _tcp.ReceiveBufferSize = 1 << 20;
                _tcp.SendBufferSize = 1 << 20;
                using var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
                cts.CancelAfter(4000);
                await _tcp.ConnectAsync(target, port, cts.Token).AsTask();
                _tcp.NoDelay = true;   // Nagle stalls small relay frames ~1 RTT
                _ns = _tcp.GetStream();
                await SendRawAsync(ConnectPacket(clientId), cts.Token);
                var ack = new byte[4];
                if (await ReadExactAsync(ack, 4, cts.Token) == 4 &&
                    ack[0] == 0x20 && ack[3] == 0)
                {
                    _log?.Invoke($"mqtt connected -> {_tcp.Client.RemoteEndPoint}");
                    return true;
                }
            }
            catch { }
            _ns?.Dispose(); _ns = null;
            _tcp?.Close(); _tcp = null;
            if (ct.IsCancellationRequested) break;
        }
        _log?.Invoke(global::PS5Suite.Loc.T("broker unreachable"));
        return false;
    }

    private static byte[] ConnectPacket(string clientId)
    {
        var cid = Encoding.UTF8.GetBytes(clientId);
        using var ms = new MemoryStream();
        ms.WriteByte(0x10);
        WriteVLen(ms, 10 + 2 + cid.Length);
        ms.Write(new byte[] { 0, 4 }); ms.Write(Encoding.ASCII.GetBytes("MQTT"));
        ms.WriteByte(4); ms.WriteByte(0x02);
        ms.Write(new byte[] { 0, 60 });
        ms.WriteByte((byte)(cid.Length >> 8)); ms.WriteByte((byte)cid.Length);
        ms.Write(cid);
        return ms.ToArray();
    }

    public async Task<bool> SubscribeAsync(string topic, CancellationToken ct)
    {
        var t = Encoding.UTF8.GetBytes(topic);
        using var ms = new MemoryStream();
        ms.WriteByte(0x82);
        WriteVLen(ms, 2 + 2 + t.Length + 1);
        _pktid++;
        ms.WriteByte((byte)(_pktid >> 8)); ms.WriteByte((byte)_pktid);
        ms.WriteByte((byte)(t.Length >> 8)); ms.WriteByte((byte)t.Length);
        ms.Write(t);
        ms.WriteByte(0);
        await SendRawAsync(ms.ToArray(), ct);
        return true;
    }

    public async Task PublishAsync(string topic, string msg, CancellationToken ct)
    {
        await PublishBytesAsync(topic, Encoding.UTF8.GetBytes(msg), ct);
    }

    public async Task PublishBytesAsync(string topic, byte[] m, CancellationToken ct)
    {
        var t = Encoding.UTF8.GetBytes(topic);
        using var ms = new MemoryStream();
        ms.WriteByte(0x30);
        WriteVLen(ms, 2 + t.Length + m.Length);
        ms.WriteByte((byte)(t.Length >> 8)); ms.WriteByte((byte)t.Length);
        ms.Write(t); ms.Write(m);
        await SendRawAsync(ms.ToArray(), ct);
    }

    public async Task PingAsync(CancellationToken ct)
    {
        await SendRawAsync(new byte[] { 0xC0, 0x00 }, ct);
    }

    private async Task SendRawAsync(byte[] pk, CancellationToken ct)
    {
        await _wr.WaitAsync(ct);
        try { await _ns!.WriteAsync(pk, ct); }
        finally { _wr.Release(); }
    }

    // Awaits the single in-flight packet read. On timeout the task is KEPT
    // (_pendingRead) so the next call resumes the same packet — spawning a
    // second reader would interleave byte-level reads and desync the stream.
    private async Task<(int type, byte[] body)?> ReadPacketWaitAsync(
        int timeoutMs, CancellationToken ct)
    {
        if (_ns == null) return null;
        _pendingRead ??= ReadPacketAsync(ct);
        var readTask = _pendingRead;
        var done = await Task.WhenAny(readTask, Task.Delay(timeoutMs, ct));
        if (done != readTask)
        {
            if (readTask.IsCompleted) { _pendingRead = null; Broken = true; }
            return null;
        }
        _pendingRead = null;
        if (readTask.IsCompletedSuccessfully) return readTask.Result;
        Broken = true;
        return null;
    }

    // binary variant — returns raw payload bytes (relay frames are binary)
    public async Task<(string? topic, byte[]? payload)> ReadPublishRawAsync(
        int timeoutMs, CancellationToken ct)
    {
        var pkt = await ReadPacketWaitAsync(timeoutMs, ct);
        if (pkt == null) return (null, null);
        var (type, body) = pkt.Value;
        if (type != 3 || body.Length < 2) return (null, null);
        int tl = (body[0] << 8) | body[1];
        if (tl + 2 > body.Length) return (null, null);
        var topic = Encoding.UTF8.GetString(body, 2, tl);
        var payload = body.Skip(2 + tl).ToArray();
        return (topic, payload);
    }

    // returns (topic, payload) on a PUBLISH, (null,null) on timeout/other
    public async Task<(string? topic, string? payload)> ReadPublishAsync(
        int timeoutMs, CancellationToken ct)
    {
        var pkt = await ReadPacketWaitAsync(timeoutMs, ct);
        if (pkt == null) return (null, null);
        var (type, body) = pkt.Value;
        if (type != 3 || body.Length < 2) return (null, null);
        int tl = (body[0] << 8) | body[1];
        if (tl + 2 > body.Length) return (null, null);
        var topic = Encoding.UTF8.GetString(body, 2, tl);
        var payload = Encoding.UTF8.GetString(body, 2 + tl, body.Length - 2 - tl);
        return (topic, payload);
    }

    private async Task<(int type, byte[] body)> ReadPacketAsync(CancellationToken ct)
    {
        var h = new byte[1];
        if (await ReadExactAsync(h, 1, ct) != 1) throw new IOException("closed");
        int rl = 0, sh = 0;
        byte b;
        do
        {
            var one = new byte[1];
            if (await ReadExactAsync(one, 1, ct) != 1) throw new IOException("closed");
            b = one[0]; rl |= (b & 0x7f) << (7 * sh++);
        } while ((b & 0x80) != 0 && sh < 4);
        var body = new byte[rl];
        await ReadExactAsync(body, rl, ct);
        return (h[0] >> 4, body);
    }

    private async Task<int> ReadExactAsync(byte[] buf, int n, CancellationToken ct)
    {
        int off = 0;
        while (off < n)
        {
            int r = await _ns!.ReadAsync(buf, off, n - off, ct);
            if (r == 0) return off;
            off += r;
        }
        return off;
    }

    private static void WriteVLen(MemoryStream ms, int v)
    {
        byte b;
        do { b = (byte)(v % 128); v /= 128; if (v > 0) b |= 0x80; ms.WriteByte(b); } while (v > 0);
    }

    public void Dispose() { _ns?.Dispose(); _tcp?.Close(); }
}
