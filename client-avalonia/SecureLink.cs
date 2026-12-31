using System;
using System.Buffers.Binary;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

// Suite Link security — mirror of payload/sl_secure.c.
//
// The 8-char link code only says WHERE to meet (it is visible on the public
// broker). What proves who is allowed in is the 16-char link key, which never
// leaves the two ends. Every byte that travels outside the home network is
// AES-128-GCM sealed under per-session keys derived from it.
//
//   HELLO  [E1]"SL2"[sid:8][client nonce:16][mac:16]     app -> console
//   ACCEPT [E2]"SL2"[sid:8][console nonce:16][mac:16]    console -> app
//   DATA   [E3][sid:8][counter:8][ciphertext][tag:16]    both ways
public static class SecureLink
{
    public const int CodeLen = 8;
    public const int KeyLen = 16;
    public const byte THello = 0xE1, TAccept = 0xE2, TData = 0xE3;
    public const int HandshakeLen = 44;
    private const string KeyAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

    // Accepts "CODE" or "CODE-KKKK-KKKK-KKKK-KKKK" (dashes/spaces optional).
    public static bool TryParse(string? input, out string code, out string? key)
    {
        code = ""; key = null;
        var sb = new StringBuilder();
        foreach (var c in (input ?? "").ToUpperInvariant())
        {
            if (c == '-' || char.IsWhiteSpace(c)) continue;
            if (!char.IsAsciiLetterOrDigit(c)) return false;
            sb.Append(c);
        }
        var s = sb.ToString();
        if (s.Length != CodeLen && s.Length != CodeLen + KeyLen) return false;
        code = s[..CodeLen];
        if (s.Length == CodeLen) return true;
        key = s[CodeLen..];
        return IsValidKey(key);
    }

    public static bool IsValidKey(string? key)
    {
        if (key == null || key.Length != KeyLen) return false;
        foreach (var c in key)
            if (KeyAlphabet.IndexOf(c) < 0) return false;
        return true;
    }

    public static string NewKey() =>
        RandomNumberGenerator.GetString(KeyAlphabet, KeyLen);

    public static string Format(string code, string? key)
    {
        if (!IsValidKey(key)) return code;
        return $"{code}-{key![..4]}-{key[4..8]}-{key[8..12]}-{key[12..]}";
    }

    public static byte[] Psk(string key) =>
        SHA256.HashData(Encoding.ASCII.GetBytes("PS5SL-key-v2|" + key));
}

/// <summary>One handshake attempt: send Hello, feed the answer to Accept.</summary>
public sealed class SecureHandshake
{
    private readonly byte[] _psk;
    private readonly byte[] _sid = RandomNumberGenerator.GetBytes(8);
    private readonly byte[] _nc = RandomNumberGenerator.GetBytes(16);

    public byte[] Hello { get; }

    public SecureHandshake(byte[] psk)
    {
        _psk = psk;
        Hello = new byte[SecureLink.HandshakeLen];
        Hello[0] = SecureLink.THello;
        Hello[1] = (byte)'S'; Hello[2] = (byte)'L'; Hello[3] = (byte)'2';
        _sid.CopyTo(Hello, 4);
        _nc.CopyTo(Hello, 12);
        Mac("c", _sid, _nc).AsSpan(0, 16).CopyTo(Hello.AsSpan(28));
    }

    private byte[] Mac(string label, params byte[][] parts)
    {
        using var h = IncrementalHash.CreateHMAC(HashAlgorithmName.SHA256, _psk);
        h.AppendData(Encoding.ASCII.GetBytes(label));
        foreach (var p in parts) h.AppendData(p);
        return h.GetHashAndReset();
    }

    /// <summary>Verifies the console's answer. Null = not ours or forged.</summary>
    public SecureSession? Accept(ReadOnlySpan<byte> msg)
    {
        if (msg.Length != SecureLink.HandshakeLen || msg[0] != SecureLink.TAccept ||
            msg[1] != 'S' || msg[2] != 'L' || msg[3] != '2') return null;
        if (!msg.Slice(4, 8).SequenceEqual(_sid)) return null;
        var ns = msg.Slice(12, 16).ToArray();
        var want = Mac("s", _sid, _nc, ns);
        if (!CryptographicOperations.FixedTimeEquals(want.AsSpan(0, 16), msg.Slice(28, 16)))
            return null;
        var master = Mac("k", _sid, _nc, ns);
        var c2s = HMACSHA256.HashData(master, "c2s"u8.ToArray()).AsSpan(0, 16).ToArray();
        var s2c = HMACSHA256.HashData(master, "s2c"u8.ToArray()).AsSpan(0, 16).ToArray();
        return new SecureSession(_sid, c2s, s2c);
    }
}

/// <summary>Established session: seals outgoing frames, opens incoming ones
/// and rejects replays.</summary>
public sealed class SecureSession : IDisposable
{
    private const int Head = 17;        // type + sid + counter
    private const int Tag = 16;
    private const int Window = 1024;    // datagrams may arrive out of order

    private readonly byte[] _sid;
    private readonly AesGcm _tx, _rx;
    private readonly object _txLock = new(), _rxLock = new();
    private ulong _txCtr;
    private ulong _rxMax;
    private bool _rxAny;
    private readonly bool[] _seen = new bool[Window];

    internal SecureSession(byte[] sid, byte[] txKey, byte[] rxKey)
    {
        _sid = sid;
        _tx = new AesGcm(txKey, Tag);
        _rx = new AesGcm(rxKey, Tag);
    }

    public byte[] Seal(ReadOnlySpan<byte> plain)
    {
        // Android's crypto aborts the app on a null input pointer, even for
        // zero bytes; an empty slice of a real array has a valid one.
        if (plain.IsEmpty) plain = new byte[1].AsSpan(0, 0);
        var f = new byte[Head + plain.Length + Tag];
        f[0] = SecureLink.TData;
        _sid.CopyTo(f, 1);
        lock (_txLock)
        {
            ulong ctr = _txCtr++;
            BinaryPrimitives.WriteUInt64BigEndian(f.AsSpan(9), ctr);
            Span<byte> nonce = stackalloc byte[12];
            nonce.Clear();
            BinaryPrimitives.WriteUInt64BigEndian(nonce[4..], ctr);
            _tx.Encrypt(nonce, plain, f.AsSpan(Head, plain.Length),
                        f.AsSpan(Head + plain.Length, Tag), f.AsSpan(0, Head));
        }
        return f;
    }

    /// <summary>Plaintext of a frame from the console, or null when it is
    /// forged, replayed or belongs to another session.</summary>
    public byte[]? Open(ReadOnlySpan<byte> f)
    {
        if (f.Length < Head + Tag || f[0] != SecureLink.TData) return null;
        if (!f.Slice(1, 8).SequenceEqual(_sid)) return null;
        ulong ctr = BinaryPrimitives.ReadUInt64BigEndian(f.Slice(9));
        lock (_rxLock)
        {
            if (_rxAny && ctr <= _rxMax &&
                (_rxMax - ctr >= Window || _seen[ctr % Window])) return null;
            int n = f.Length - Head - Tag;
            var plain = new byte[n];
            Span<byte> nonce = stackalloc byte[12];
            nonce.Clear();
            BinaryPrimitives.WriteUInt64BigEndian(nonce[4..], ctr);
            try
            {
                _rx.Decrypt(nonce, f.Slice(Head, n), f.Slice(Head + n, Tag),
                            plain, f[..Head]);
            }
            catch (CryptographicException) { return null; }

            if (!_rxAny || ctr > _rxMax)
            {
                // forget the slots the window just slid past
                ulong from = _rxAny ? _rxMax + 1 : 0;
                if (ctr - from >= Window) Array.Clear(_seen);
                else for (ulong i = from; i <= ctr; i++) _seen[i % Window] = false;
                _rxMax = ctr;
                _rxAny = true;
            }
            _seen[ctr % Window] = true;
            return plain;
        }
    }

    public void Dispose() { _tx.Dispose(); _rx.Dispose(); }
}

/// <summary>Direct path (IPv6 / mapped port): the suite protocol runs inside a
/// sealed TCP stream. Connections made to 127.0.0.1:19113 are carried to the
/// console, so the rest of the app talks plain protocol to loopback.</summary>
public sealed class SecureSuiteProxy : IDisposable
{
    public const int LocalPort = 19113;
    private const int Chunk = 64 * 1024;
    private static readonly byte[] Magic = { 0xF5, (byte)'S', (byte)'L', (byte)'2' };

    private readonly string _host;
    private readonly int _port;
    private readonly byte[] _psk;
    private readonly Action<string>? _log;
    private readonly CancellationTokenSource _cts = new();
    private TcpListener? _listener;

    public SecureSuiteProxy(string host, int port, byte[] psk, Action<string>? log = null)
    {
        _host = host; _port = port; _psk = psk; _log = log;
    }

    /// <summary>True only when a console holding our key answers there.</summary>
    public static async Task<bool> ProbeAsync(string host, int port, byte[] psk, int ms,
        CancellationToken ct)
    {
        var open = await OpenAsync(host, port, psk, ms, ct);
        if (open == null) return false;
        open.Value.Client.Dispose();
        open.Value.Session.Dispose();
        return true;
    }

    private static async Task<(TcpClient Client, SecureSession Session)?> OpenAsync(
        string host, int port, byte[] psk, int ms, CancellationToken ct)
    {
        var t = new TcpClient();
        try
        {
            using var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
            cts.CancelAfter(ms);
            await t.ConnectAsync(IPAddress.Parse(host), port, cts.Token);
            t.NoDelay = true;
            var st = t.GetStream();
            var hs = new SecureHandshake(psk);
            var first = new byte[Magic.Length + hs.Hello.Length];
            Magic.CopyTo(first, 0);
            hs.Hello.CopyTo(first, Magic.Length);
            await st.WriteAsync(first, cts.Token);
            var answer = new byte[SecureLink.HandshakeLen];
            await st.ReadExactlyAsync(answer, cts.Token);
            var session = hs.Accept(answer);
            if (session == null) { t.Dispose(); return null; }
            // empty record = proof that we hold the key; the console opens its
            // local connection only after it
            await WriteRecordAsync(st, session, ReadOnlyMemory<byte>.Empty, cts.Token);
            return (t, session);
        }
        catch { t.Dispose(); return null; }
    }

    private static async Task WriteRecordAsync(NetworkStream st, SecureSession s,
        ReadOnlyMemory<byte> plain, CancellationToken ct)
    {
        var frame = s.Seal(plain.Span);
        var rec = new byte[4 + frame.Length];
        BinaryPrimitives.WriteInt32BigEndian(rec, frame.Length);
        frame.CopyTo(rec, 4);
        await st.WriteAsync(rec, ct);
    }

    public void Start()
    {
        _listener = new TcpListener(IPAddress.Loopback, LocalPort);
        _listener.Start();
        _ = Task.Run(AcceptLoopAsync);
    }

    private async Task AcceptLoopAsync()
    {
        while (!_cts.IsCancellationRequested)
        {
            TcpClient local;
            try { local = await _listener!.AcceptTcpClientAsync(_cts.Token); }
            catch { break; }
            _ = Task.Run(() => CarryAsync(local));
        }
    }

    private async Task CarryAsync(TcpClient local)
    {
        using var _ = local;
        var open = await OpenAsync(_host, _port, _psk, 8000, _cts.Token);
        if (open == null) { _log?.Invoke(global::PS5Suite.Loc.T("secure connect to the console failed")); return; }
        var (remote, session) = open.Value;
        using var stop = CancellationTokenSource.CreateLinkedTokenSource(_cts.Token);
        try
        {
            local.NoDelay = true;
            var ls = local.GetStream();
            var rs = remote.GetStream();
            var up = Task.Run(async () =>
            {
                var buf = new byte[Chunk];
                int n;
                while ((n = await ls.ReadAsync(buf, stop.Token)) > 0)
                    await WriteRecordAsync(rs, session, buf.AsMemory(0, n), stop.Token);
            });
            var down = Task.Run(async () =>
            {
                var head = new byte[4];
                var rec = new byte[Chunk + 64];
                ulong expected = 0;   // a stream may not skip or reorder
                while (true)
                {
                    await rs.ReadExactlyAsync(head, stop.Token);
                    int len = BinaryPrimitives.ReadInt32BigEndian(head);
                    if (len < 17 || len > rec.Length) break;
                    await rs.ReadExactlyAsync(rec.AsMemory(0, len), stop.Token);
                    if (BinaryPrimitives.ReadUInt64BigEndian(rec.AsSpan(9)) != expected++) break;
                    var plain = session.Open(rec.AsSpan(0, len));
                    if (plain == null) break;
                    await ls.WriteAsync(plain, stop.Token);
                }
            });
            await Task.WhenAny(up, down);
            stop.Cancel();
            try { await Task.WhenAll(up, down); } catch { }
        }
        catch { }
        finally { remote.Dispose(); session.Dispose(); }
    }

    public void Dispose()
    {
        _cts.Cancel();
        try { _listener?.Stop(); } catch { }
    }
}
