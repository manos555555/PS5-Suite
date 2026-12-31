using System;
using System.Collections.Generic;
using System.Net;
using System.Net.Sockets;
using System.Threading;
using System.Threading.Tasks;

// Punch tunnel — NAT hole-punch remote access, mirror of payload/suite_link.c.
//
// A single UDP channel punched through both NATs carries:
//   chan 0: TCP byte stream -> remoteplayd TCP 9295 (reliable: seq/ack/rexmit)
//   chan 1..3: UDP datagrams -> remoteplayd UDP 9295/9296/9297
//   chan 4: TCP byte stream -> suite protocol port (pairing PIN etc.)
//
// Chiaki/protocol then connects to 127.0.0.1 on the standard ports — no
// engine changes: local listeners relay through the punched channel.
//
// Wire: [00 00 53 4C][type][chan][seq]  (11-byte header, magic "SL")
//   type 0 stream-data (ack'd), 1 ack, 2 datagram, 3 open, 4 close-chan,
//   5 one of the two parts of a big datagram (seq = its number)
// With a link key every one of these packets travels sealed (SecureLink).

public sealed class PunchTunnel : IDisposable
{
    private const int Hdr = 11;
    // Some paths (seen on a mobile network) silently drop packets over ~1050
    // bytes on the wire, so nothing larger than Split is sent in one piece.
    private const int Mtu = 900;              // reliable stream payload
    private const int MaxDatagram = 1400;     // largest carried in one piece
    private const int Split = 900;            // bigger ones go in two
    private const int Window = 64;            // unacked stream packets
    // payload of an open/keepalive packet: "I join two-part datagrams"
    private static readonly byte[] CanSplit = { 1 };
    private volatile bool _peerSplits;
    private uint _splitId;

    private sealed class Parts
    {
        public uint Id;
        public ushort Chan;
        public int Have, Len0, Len1;
        public readonly byte[] Buf = new byte[2 * Split];
    }
    private readonly Parts[] _parts = new Parts[16];
    private const int SuiteLocalPort = 19113;  // local TCP for chan 4

    private readonly UdpClient _udp;
    private IPEndPoint _peer;
    private readonly Action<string>? _log;
    private readonly CancellationTokenSource _cts = new();
    private readonly SecureHandshake? _handshake;
    private SecureSession? _secure;
    private Task<UdpReceiveResult>? _pendingRx;   // never abandoned: it owns the next packet
    private uint _sendSeq;
    private uint _recvExpect;
    private readonly List<(uint seq, ushort chan, byte[] data, long last)> _rtx = new();
    private readonly List<IDisposable> _listeners = new();
    private readonly object _sendLock = new();
    private readonly Dictionary<int, IPEndPoint> _udpClients = new(); // chan -> last chiaki sender
    private readonly Dictionary<int, UdpClient> _chanUdp = new();     // chan -> listener socket
    private TcpClient? _rpTcp;   // active local conn on 9295
    private TcpClient? _suiteTcp; // active local conn on 19113
    private readonly object _tcpLock = new();
    // TCP frames on chans 0/4 carry a [sess:2][conn:1] tag prefix in their
    // payload so stale conns/sessions can never contaminate a fresh conn
    private readonly ushort _sess = (ushort)(1 + Random.Shared.Next(65535));
    private readonly Dictionary<ushort, int> _tcpGen = new();

    public string PublicEndpoint { get; private set; } = "";
    public bool Open { get; private set; }

    /// <summary>Signed greeting the console needs in the punch request
    /// (null without a link key).</summary>
    public byte[]? Hello => _handshake?.Hello;

    public PunchTunnel(Action<string>? log = null, byte[]? psk = null)
    {
        _log = log;
        if (psk != null) _handshake = new SecureHandshake(psk);
        _udp = new UdpClient(new IPEndPoint(IPAddress.Any, 0));
        _udp.Client.ReceiveBufferSize = 4 << 20;   // video arrives in bursts
        _udp.Client.SendBufferSize = 1 << 20;
        _peer = new IPEndPoint(IPAddress.Any, 0);
    }

    // One receive is always outstanding; a timeout leaves it pending so the
    // packet it eventually gets is handled by the next call, not lost.
    private async Task<UdpReceiveResult?> ReceiveWithinAsync(int ms, CancellationToken ct)
    {
        _pendingRx ??= _udp.ReceiveAsync(_cts.Token).AsTask();
        var done = await Task.WhenAny(_pendingRx, Task.Delay(ms, ct));
        if (done != _pendingRx) { ct.ThrowIfCancellationRequested(); return null; }
        var t = _pendingRx;
        _pendingRx = null;
        // a faulted receive (ICMP "port unreachable") is not fatal
        return t.IsCompletedSuccessfully ? t.Result : null;
    }

    // --- STUN (RFC 5389): learn our public endpoint for this UDP socket ---
    public async Task<bool> StunAsync(CancellationToken ct)
    {
        try
        {
            var req = new byte[20];
            req[1] = 0x01;
            req[4] = 0x21; req[5] = 0x12; req[6] = 0xa4; req[7] = 0x42;
            Random.Shared.NextBytes(req.AsSpan(8));
            var srv = new IPEndPoint(IPAddress.Parse("74.125.250.129"), 19302); // stun.l.google.com
            for (int attempt = 0; attempt < 3; attempt++)
            {
                await _udp.SendAsync(req, req.Length, srv);
                var res = await ReceiveWithinAsync(700, ct);
                if (res == null) continue;
                if (ParseStun(res.Value.Buffer)) return true;
            }
        }
        catch (OperationCanceledException) { throw; }
        catch (Exception ex) { _log?.Invoke($"stun: {ex.Message}"); }
        return false;
    }

    private bool ParseStun(byte[] r)
    {
        if (r.Length < 20 || r[0] != 0x01 || r[1] != 0x01) return false;
        int off = 20;
        while (off + 4 <= r.Length)
        {
            int at = (r[off] << 8) | r[off + 1];
            int al = (r[off + 2] << 8) | r[off + 3];
            if (off + 4 + al > r.Length) break;
            if ((at == 0x0020 || at == 0x0001) && al >= 8 && r[off + 5] == 0x01)
            {
                int port = (r[off + 6] << 8) | r[off + 7];
                byte[] ipb = { r[off + 8], r[off + 9], r[off + 10], r[off + 11] };
                if (at == 0x0020)
                {
                    port ^= 0x2112;
                    ipb[0] ^= 0x21; ipb[1] ^= 0x12; ipb[2] ^= 0xa4; ipb[3] ^= 0x42;
                }
                PublicEndpoint = $"{ipb[0]}.{ipb[1]}.{ipb[2]}.{ipb[3]}:{port}";
                _log?.Invoke($"stun: {PublicEndpoint}");
                return true;
            }
            off += 4 + ((al + 3) & ~3);
        }
        return false;
    }

    private static bool IsSl(byte[] b) =>
        b.Length >= Hdr && b[2] == 0x53 && b[3] == 0x4C;

    // --- punch: fire at the peer until it answers ---
    public async Task<bool> PunchAsync(IPEndPoint peer, CancellationToken ct)
    {
        _peer = peer;
        var deadline = DateTime.UtcNow.AddSeconds(12);
        // Fire ONLY at the console's exact port — on symmetric CGNAT each
        // distinct destination burns a fresh external port, so spraying
        // neighbors would push our real mapping further from the STUN one.
        // Accept the console's real source port from any authentic packet.
        while (DateTime.UtcNow < deadline && !ct.IsCancellationRequested)
        {
            try
            {
                if (_handshake != null && _secure == null)
                    await _udp.SendAsync(_handshake.Hello, _handshake.Hello.Length, _peer);
                else
                    Send(3, 0, 0, CanSplit);
            }
            catch (SocketException) { }

            var got = await ReceiveWithinAsync(120, ct);
            if (got == null) continue;
            var rx = got.Value;
            var pkt = rx.Buffer;

            if (_handshake != null)
            {
                if (_secure == null)
                {
                    // the answer is signed, so it may come from any address
                    _secure = _handshake.Accept(rx.Buffer);
                    if (_secure != null) _peer = rx.RemoteEndPoint;
                    continue;
                }
                var plain = _secure.Open(rx.Buffer);
                if (plain == null || !IsSl(plain) || plain[4] != 3) continue;
                pkt = plain;
            }
            else if (!IsSl(rx.Buffer) || rx.Buffer[4] != 3 ||
                     !rx.RemoteEndPoint.Address.Equals(_peer.Address)) continue;

            _peer = rx.RemoteEndPoint;
            Open = true;
            if (pkt.Length > Hdr && pkt[Hdr] == CanSplit[0]) _peerSplits = true;
            TrySend(3, 0, 0, CanSplit);
            _log?.Invoke($"punch open -> {_peer}");
            _ = Task.Run(() => RxLoop(_cts.Token));
            _ = Task.Run(() => RtxLoop(_cts.Token));
            return true;
        }
        return false;
    }

    private static byte[] BuildPkt(byte type, ushort chan, uint seq, byte[]? pl)
    {
        var b = new byte[Hdr + (pl?.Length ?? 0)];
        b[2] = 0x53; b[3] = 0x4C;
        b[4] = type;
        b[5] = (byte)(chan >> 8); b[6] = (byte)chan;
        b[7] = (byte)(seq >> 24); b[8] = (byte)(seq >> 16);
        b[9] = (byte)(seq >> 8); b[10] = (byte)seq;
        if (pl != null) Buffer.BlockCopy(pl, 0, b, Hdr, pl.Length);
        return b;
    }

    private void Send(byte type, ushort chan, uint seq, byte[]? pl)
    {
        var b = BuildPkt(type, chan, seq, pl);
        if (_secure != null) b = _secure.Seal(b);
        lock (_sendLock) _udp.Send(b, b.Length, _peer);
    }

    private void TrySend(byte type, ushort chan, uint seq, byte[]? pl)
    {
        try { Send(type, chan, seq, pl); }
        catch (SocketException) { }
        catch (ObjectDisposedException) { }
    }

    private int Unacked() { lock (_rtx) return _rtx.Count; }

    private void ReliableSend(ushort chan, byte[] data)
    {
        uint seq;
        lock (_rtx)
        {
            seq = _sendSeq++;
            _rtx.Add((seq, chan, data, Environment.TickCount64));
        }
        TrySend(0, chan, seq, data);
    }

    private void RtxLoop(CancellationToken ct)
    {
        long lastKeepalive = Environment.TickCount64;
        while (!ct.IsCancellationRequested)
        {
            List<(uint s, ushort c, byte[] d)>? resend = null;
            var now = Environment.TickCount64;
            lock (_rtx)
            {
                for (int i = 0; i < _rtx.Count; i++)
                {
                    if (now - _rtx[i].last > 500)
                    {
                        var r = _rtx[i]; r.last = now; _rtx[i] = r;
                        resend ??= new();
                        resend.Add((r.seq, r.chan, r.data));
                    }
                }
            }
            if (resend != null)
                foreach (var (s, c, d) in resend) TrySend(0, c, s, d);
            if (now - lastKeepalive > 15000)   // the console closes after 60 s of silence
            {
                lastKeepalive = now;
                TrySend(3, 0, 0, CanSplit);
            }
            Thread.Sleep(100);
        }
    }

    private async Task RxLoop(CancellationToken ct)
    {
        while (!ct.IsCancellationRequested)
        {
            UdpReceiveResult rx;
            try
            {
                var pending = _pendingRx ?? _udp.ReceiveAsync(ct).AsTask();
                _pendingRx = null;
                rx = await pending;
            }
            catch (SocketException) { continue; }
            catch { break; }

            var b = rx.Buffer;
            if (_secure != null)
            {
                var plain = _secure.Open(b);
                if (plain == null) continue;
                b = plain;
                _peer = rx.RemoteEndPoint;      // authentic: follow a NAT rebind
            }
            else if (!rx.RemoteEndPoint.Equals(_peer)) continue;
            if (!IsSl(b)) continue;

            byte type = b[4];
            ushort chan = (ushort)((b[5] << 8) | b[6]);
            uint seq = ((uint)b[7] << 24) | ((uint)b[8] << 16) | ((uint)b[9] << 8) | b[10];
            var pl = b.AsSpan(Hdr).ToArray();

            if (type == 0)            // reliable stream -> local TCP
            {
                // strictly in order: a later packet is left unacked so it
                // comes again after the missing one
                if (seq > _recvExpect) continue;
                TrySend(1, 0, seq, null); // ack (also re-ack a duplicate)
                if (seq < _recvExpect) continue;
                _recvExpect++;

                var pl2 = pl;
                TcpClient? tcp;
                if (chan == 0 || chan == 4)
                {
                    // tagged payload: [sess:2][conn:1][data] — drop anything
                    // not matching the live conn
                    if (pl.Length < 3) continue;
                    ushort ts = (ushort)((pl[0] << 8) | pl[1]);
                    int tc = pl[2];
                    int cur;
                    lock (_tcpLock)
                    {
                        cur = _tcpGen.TryGetValue(chan, out var g) ? g : -1;
                        tcp = chan == 4 ? _suiteTcp : _rpTcp;
                    }
                    if (ts != _sess || tc != cur)
                    {
                        _log?.Invoke($"punch rx c{chan} drop tag {ts:x4}.{tc} (cur {cur})");
                        continue;
                    }
                    pl2 = pl.AsSpan(3).ToArray();
                }
                else tcp = _rpTcp;
                if (tcp?.Connected == true)
                {
                    try { await tcp.GetStream().WriteAsync(pl2, ct); } catch { }
                }
            }
            else if (type == 1)       // ack
            {
                lock (_rtx) _rtx.RemoveAll(r => r.seq == seq);
            }
            else if (type == 2) ToLocalUdp(chan, pl);
            else if (type == 3)
            {
                if (pl.Length >= 1 && pl[0] == CanSplit[0]) _peerSplits = true;
            }
            else if (type == 5)
            {
                if (Join(chan, seq, pl) is { } whole) ToLocalUdp(chan, whole);
            }
            else if (type == 4)       // close chan
            {
                // [sess:2][conn:1] — only a close for the live conn applies
                if (pl.Length >= 3 && (chan == 0 || chan == 4))
                {
                    ushort ts = (ushort)((pl[0] << 8) | pl[1]);
                    int tc = pl[2];
                    bool kill;
                    lock (_tcpLock)
                    {
                        int cur = _tcpGen.TryGetValue(chan, out var g) ? g : -1;
                        kill = ts == _sess && tc == cur;
                        if (!kill)
                            _log?.Invoke($"punch rx c{chan} close drop tag {ts:x4}.{tc} (cur {cur})");
                    }
                    if (kill) (chan == 4 ? _suiteTcp : _rpTcp)?.Close();
                }
            }
        }
    }

    // datagram -> local UDP listener client. The reply must come FROM the
    // channel's bound port (9295-9297) or chiaki's socket won't accept it.
    private void ToLocalUdp(ushort chan, byte[] data)
    {
        if (chan is >= 1 and <= 3 &&
            _udpClients.TryGetValue(chan, out var cli) &&
            _chanUdp.TryGetValue(chan, out var src))
        {
            try { src.Send(data, data.Length, cli); } catch (SocketException) { }
        }
    }

    private void SendDatagram(ushort chan, byte[] data)
    {
        if (!_peerSplits || data.Length <= Split)
        {
            // too big to travel: dropped whole, never cut
            if (data.Length <= MaxDatagram) TrySend(2, chan, 0, data);
            return;
        }
        if (data.Length > 2 * Split) return;
        uint id = Interlocked.Increment(ref _splitId);
        for (int i = 0; i < 2; i++)
        {
            int len = i == 0 ? Split : data.Length - Split;
            var part = new byte[1 + len];
            part[0] = (byte)i;
            Buffer.BlockCopy(data, i * Split, part, 1, len);
            TrySend(5, chan, id, part);
        }
    }

    // one part from the console; returns the datagram once both are here
    private byte[]? Join(ushort chan, uint id, byte[] pl)
    {
        if (pl.Length < 2 || pl[0] > 1 || pl.Length - 1 > Split) return null;
        int i = pl[0], len = pl.Length - 1;
        var s = _parts[id % _parts.Length] ??= new Parts();
        if (s.Have == 0 || s.Id != id || s.Chan != chan) { s.Id = id; s.Chan = chan; s.Have = 0; }
        Buffer.BlockCopy(pl, 1, s.Buf, i * Split, len);
        if (i == 0) s.Len0 = len; else s.Len1 = len;
        s.Have |= 1 << i;
        if (s.Have != 3) return null;
        s.Have = 0;
        return s.Len0 == Split ? s.Buf.AsSpan(0, Split + s.Len1).ToArray() : null;
    }

    // --- local listeners (call once after PunchAsync) ---

    public void StartLocalProxies(bool withSuite = true)
    {
        // TCP 9295 -> chan 0 (reliable), TCP 19113 -> chan 4 (suite)
        foreach (var (port, chan) in new[] { (9295, (ushort)0), (SuiteLocalPort, (ushort)4) })
        {
            if (chan == 4 && !withSuite) continue;   // the suite goes another way
            var l = new TcpListener(IPAddress.Loopback, port);
            l.Start();
            _listeners.Add(l);
            _ = Task.Run(() => TcpAcceptLoop(l, chan, _cts.Token));
        }
        // UDP 9295..9297 -> chans 1..3
        for (ushort i = 1; i <= 3; i++)
        {
            var u = new UdpClient(new IPEndPoint(IPAddress.Loopback, 9294 + i));
            _listeners.Add(u);
            _chanUdp[i] = u;
            ushort chan = i;   // loop var is shared — capture a copy per task
            _ = Task.Run(() => UdpListenLoop(u, chan, _cts.Token));
        }
        _log?.Invoke($"local proxies up: tcp 9295{(withSuite ? $", suite {SuiteLocalPort}" : "")}, udp 9295-9297");
    }

    private async Task TcpAcceptLoop(TcpListener l, ushort chan, CancellationToken ct)
    {
        while (!ct.IsCancellationRequested)
        {
            TcpClient c;
            try { c = await l.AcceptTcpClientAsync(ct); }
            catch { break; }
            c.NoDelay = true;
            var slot = chan == 4 ? 1 : 0;
            int gen;
            lock (_tcpLock)
            {
                gen = _tcpGen.TryGetValue(chan, out var g) ? g + 1 : 1;
                _tcpGen[chan] = gen;
                if (slot == 1) { _suiteTcp?.Close(); _suiteTcp = c; }
                else { _rpTcp?.Close(); _rpTcp = c; }
            }
            var self = c;
            var tag = new[] { (byte)(_sess >> 8), (byte)_sess, (byte)gen };
            _ = Task.Run(async () =>
            {
                var buf = new byte[Mtu - 3];
                try
                {
                    var st = self.GetStream();
                    int n;
                    while ((n = await st.ReadAsync(buf, ct)) > 0)
                    {
                        var tp = new byte[3 + n];
                        Buffer.BlockCopy(tag, 0, tp, 0, 3);
                        Buffer.BlockCopy(buf, 0, tp, 3, n);
                        while (Unacked() >= Window) await Task.Delay(5, ct);
                        ReliableSend(chan, tp);
                    }
                }
                catch { }
                TrySend(4, chan, 0, tag);   // close tagged with conn identity
                lock (_tcpLock)
                {
                    if (slot == 1 && _suiteTcp == self) _suiteTcp = null;
                    if (slot == 0 && _rpTcp == self) _rpTcp = null;
                }
                self.Dispose();
            });
        }
    }

    private async Task UdpListenLoop(UdpClient u, ushort chan, CancellationToken ct)
    {
        while (!ct.IsCancellationRequested)
        {
            try
            {
                var rx = await u.ReceiveAsync(ct);
                _udpClients[chan] = rx.RemoteEndPoint;
                SendDatagram(chan, rx.Buffer);
            }
            catch (SocketException) { }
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
        _udp.Dispose();
        _secure?.Dispose();
    }
}
