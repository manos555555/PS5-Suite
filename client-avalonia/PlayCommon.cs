// "Play together" — what the two ends share.
//
// The host is the app that runs the Remote Play session. It passes the picture
// and the sound on to friends and turns their button presses into extra
// controllers on the console. A friend never talks to the console: all they
// hold is a play code, which opens nothing but this.
//
// Meeting: both ends use a public MQTT broker to swap addresses, sealed with a
// key made from the code. The stream itself goes straight between the two, over
// UDP holes punched in both routers (and a UPnP mapping when the host's router
// offers one).

using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;

namespace PS5Suite
{
    internal static class Play
    {
        private const string Alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
        public const int CodeLen = 12;
        public const int Chunk = 900;   // some mobile paths drop anything bigger

        // packet types (first byte of every sealed datagram)
        public const byte Hello = 1, Video = 2, Audio = 3, State = 4, Input = 5,
                          Nack = 6, KeyRequest = 7, Bye = 8, AskAgain = 9,
                          Voice = 10;   // to the host: [sound]; from it: [who][sound]

        // host -> friend states
        public const byte NoPicture = 0, Playing = 1, Full = 2, Removed = 3, Stopped = 4, NoConsole = 5;

        public const byte FlagKey = 1, FlagHeader = 2;

        public static string NewCode() => RandomNumberGenerator.GetString(Alphabet, CodeLen);

        public static string Show(string code) =>
            code.Length == CodeLen ? $"{code[..4]}-{code[4..8]}-{code[8..]}" : code;

        public static string? Parse(string? text)
        {
            var code = new string((text ?? "").ToUpperInvariant()
                .Where(c => c != '-' && !char.IsWhiteSpace(c)).ToArray());
            return code.Length == CodeLen && code.All(c => Alphabet.IndexOf(c) >= 0) ? code : null;
        }

        private static byte[] Hash(string label, string code) =>
            SHA256.HashData(Encoding.ASCII.GetBytes(label + "|" + code));

        public static string Topic(string code) =>
            "ps5s/p/" + Convert.ToHexString(Hash("PS5PT-id-v1", code))[..24];

        public static byte[] MeetKey(string code) => Hash("PS5PT-key-v1", code)[..16];

        // ---- sealed messages over the broker: [nonce:12][cipher][tag:16] ----

        public static byte[] Seal(byte[] key, byte[] plain)
        {
            var f = new byte[12 + plain.Length + 16];
            RandomNumberGenerator.Fill(f.AsSpan(0, 12));
            using var gcm = new AesGcm(key, 16);
            gcm.Encrypt(f.AsSpan(0, 12), plain, f.AsSpan(12, plain.Length), f.AsSpan(12 + plain.Length, 16));
            return f;
        }

        public static byte[]? Open(byte[] key, byte[] f)
        {
            if (f.Length < 28) return null;
            var plain = new byte[f.Length - 28];
            try
            {
                using var gcm = new AesGcm(key, 16);
                gcm.Decrypt(f.AsSpan(0, 12), f.AsSpan(12, plain.Length), f.AsSpan(f.Length - 16, 16), plain);
                return plain;
            }
            catch (CryptographicException) { return null; }
        }

        // the keys of one stream, from the secret the host picked for it
        public static SecureSession Session(string joinId, byte[] secret, bool host)
        {
            var toHost = HMACSHA256.HashData(secret, "to-host"u8.ToArray()).AsSpan(0, 16).ToArray();
            var toGuest = HMACSHA256.HashData(secret, "to-guest"u8.ToArray()).AsSpan(0, 16).ToArray();
            return new SecureSession(Convert.FromHexString(joinId),
                                     host ? toGuest : toHost, host ? toHost : toGuest);
        }

        // ---- what a video sample holds ----

        public static byte VideoFlags(byte[] s, bool hevc)
        {
            byte flags = 0;
            for (int i = 0; i + 3 < s.Length; i++)
            {
                if (s[i] != 0 || s[i + 1] != 0 || s[i + 2] != 1) continue;
                if (hevc)
                {
                    int t = (s[i + 3] >> 1) & 0x3F;
                    if (t is >= 16 and <= 21) return (byte)(flags | FlagKey);
                    if (t is 32 or 33) flags |= FlagHeader;
                    else if (t < 32) return flags;   // an ordinary picture
                }
                else
                {
                    int t = s[i + 3] & 0x1F;
                    if (t == 5) return (byte)(flags | FlagKey);
                    if (t == 7) flags |= FlagHeader;
                    else if (t == 1) return flags;
                }
                i += 3;
            }
            return flags;
        }

        // ---- logging ----
        public static void Log(string s) => App.LogToFile("[play] " + s);
    }

    // IMA ADPCM, 4 bits a sample. Every packet carries its own starting state,
    // so a lost one costs its own 10 ms and nothing more.
    internal static class Adpcm
    {
        private static readonly int[] Steps =
        {
            7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
            73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
            494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272,
            2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493,
            10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
        };
        private static readonly int[] Index = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

        public struct Channel { public int Value, Step; }

        private static void Apply(ref Channel c, int code)
        {
            int step = Steps[c.Step];
            int diff = step >> 3;
            if ((code & 4) != 0) diff += step;
            if ((code & 2) != 0) diff += step >> 1;
            if ((code & 1) != 0) diff += step >> 2;
            c.Value = Math.Clamp(c.Value + ((code & 8) != 0 ? -diff : diff), -32768, 32767);
            c.Step = Math.Clamp(c.Step + Index[code], 0, 88);
        }

        private static int Code(ref Channel c, int sample)
        {
            int step = Steps[c.Step], diff = sample - c.Value, code = 0;
            if (diff < 0) { code = 8; diff = -diff; }
            if (diff >= step) { code |= 4; diff -= step; }
            if (diff >= step >> 1) { code |= 2; diff -= step >> 1; }
            if (diff >= step >> 2) code |= 1;
            Apply(ref c, code);
            return code;
        }

        // stereo 16-bit frames [from, from+count) -> [state L:3][state R:3][count bytes]
        public static byte[] Encode(byte[] pcm, int from, int count, ref Channel l, ref Channel r)
        {
            var o = new byte[6 + count];
            BinaryPrimitives.WriteInt16LittleEndian(o, (short)l.Value); o[2] = (byte)l.Step;
            BinaryPrimitives.WriteInt16LittleEndian(o.AsSpan(3), (short)r.Value); o[5] = (byte)r.Step;
            for (int i = 0; i < count; i++)
            {
                int at = (from + i) * 4;
                int a = Code(ref l, BinaryPrimitives.ReadInt16LittleEndian(pcm.AsSpan(at)));
                int b = Code(ref r, BinaryPrimitives.ReadInt16LittleEndian(pcm.AsSpan(at + 2)));
                o[6 + i] = (byte)(a | (b << 4));
            }
            return o;
        }

        // mono 16-bit samples -> [state:3][half as many bytes]
        public static byte[] EncodeMono(byte[] pcm, ref Channel c)
        {
            int pairs = pcm.Length / 4;
            var o = new byte[3 + pairs];
            BinaryPrimitives.WriteInt16LittleEndian(o, (short)c.Value); o[2] = (byte)c.Step;
            for (int i = 0; i < pairs; i++)
            {
                int a = Code(ref c, BinaryPrimitives.ReadInt16LittleEndian(pcm.AsSpan(i * 4)));
                int b = Code(ref c, BinaryPrimitives.ReadInt16LittleEndian(pcm.AsSpan(i * 4 + 2)));
                o[3 + i] = (byte)(a | (b << 4));
            }
            return o;
        }

        public static byte[] DecodeMono(ReadOnlySpan<byte> d)
        {
            if (d.Length < 4) return Array.Empty<byte>();
            var c = new Channel { Value = BinaryPrimitives.ReadInt16LittleEndian(d), Step = Math.Min((int)d[2], 88) };
            var pcm = new byte[(d.Length - 3) * 4];
            for (int i = 0; i < d.Length - 3; i++)
            {
                Apply(ref c, d[3 + i] & 15);
                BinaryPrimitives.WriteInt16LittleEndian(pcm.AsSpan(i * 4), (short)c.Value);
                Apply(ref c, d[3 + i] >> 4);
                BinaryPrimitives.WriteInt16LittleEndian(pcm.AsSpan(i * 4 + 2), (short)c.Value);
            }
            return pcm;
        }

        public static byte[] Decode(ReadOnlySpan<byte> d)
        {
            if (d.Length < 7) return Array.Empty<byte>();
            var l = new Channel { Value = BinaryPrimitives.ReadInt16LittleEndian(d), Step = Math.Min((int)d[2], 88) };
            var r = new Channel { Value = BinaryPrimitives.ReadInt16LittleEndian(d[3..]), Step = Math.Min((int)d[5], 88) };
            var pcm = new byte[(d.Length - 6) * 4];
            for (int i = 0; i < d.Length - 6; i++)
            {
                Apply(ref l, d[6 + i] & 15);
                Apply(ref r, d[6 + i] >> 4);
                BinaryPrimitives.WriteInt16LittleEndian(pcm.AsSpan(i * 4), (short)l.Value);
                BinaryPrimitives.WriteInt16LittleEndian(pcm.AsSpan(i * 4 + 2), (short)r.Value);
            }
            return pcm;
        }
    }

    // One UDP socket and the addresses under which it can be reached.
    internal sealed class PlaySocket : IDisposable
    {
        private readonly Socket _s;
        private readonly bool _dual;
        private UpnpMapping? _upnp;

        public int Port { get; }

        public PlaySocket()
        {
            try
            {
                _s = new Socket(AddressFamily.InterNetworkV6, SocketType.Dgram, ProtocolType.Udp);
                _s.DualMode = true;
                _s.Bind(new IPEndPoint(IPAddress.IPv6Any, 0));
                _dual = true;
            }
            catch (SocketException)
            {
                _s?.Dispose();
                _s = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp);
                _s.Bind(new IPEndPoint(IPAddress.Any, 0));
            }
            _s.ReceiveBufferSize = 4 << 20;
            _s.SendBufferSize = 1 << 20;
            // Windows reports a "port unreachable" from any address as an error
            // on the whole socket: not wanted while several addresses are tried
            if (OperatingSystem.IsWindows())
                try { _s.IOControl(-1744830452, new byte[4], null); } catch (SocketException) { }
            Port = ((IPEndPoint)_s.LocalEndPoint!).Port;
        }

        private IPEndPoint Map(IPEndPoint to) =>
            _dual && to.AddressFamily == AddressFamily.InterNetwork
                ? new IPEndPoint(to.Address.MapToIPv6(), to.Port) : to;

        public void Send(byte[] data, IPEndPoint to)
        {
            try { _s.SendTo(data, Map(to)); }
            catch (SocketException) { }
            catch (ObjectDisposedException) { }
        }

        // false when nothing came within the time, or the socket is gone
        public bool Receive(byte[] buf, int ms, out int length, out IPEndPoint from)
        {
            length = 0;
            from = new IPEndPoint(IPAddress.Any, 0);
            try
            {
                if (!_s.Poll(ms * 1000, SelectMode.SelectRead)) return false;
                EndPoint ep = new IPEndPoint(_dual ? IPAddress.IPv6Any : IPAddress.Any, 0);
                length = _s.ReceiveFrom(buf, ref ep);
                var ip = (IPEndPoint)ep;
                from = ip.Address.IsIPv4MappedToIPv6 ? new IPEndPoint(ip.Address.MapToIPv4(), ip.Port) : ip;
                return true;
            }
            catch (SocketException) { return false; }
            catch (ObjectDisposedException) { return false; }
        }

        // Call before anything else reads the socket.
        public async Task<List<string>> AddressesAsync(bool upnp, CancellationToken ct)
        {
            var list = new List<string>();
            var mapping = upnp ? UpnpMapping.TryAsync(Port, ct) : Task.FromResult<UpnpMapping?>(null);
            var stun = await Task.Run(() => Stun(), ct);
            _upnp = await mapping;
            if (_upnp != null) list.Add(_upnp.External);
            if (stun != null && !list.Contains(stun)) list.Add(stun);
            try
            {
                foreach (var nic in NetworkInterface.GetAllNetworkInterfaces())
                {
                    if (nic.OperationalStatus != OperationalStatus.Up ||
                        nic.NetworkInterfaceType == NetworkInterfaceType.Loopback) continue;
                    foreach (var u in nic.GetIPProperties().UnicastAddresses)
                    {
                        var a = u.Address;
                        if (a.AddressFamily == AddressFamily.InterNetwork)
                        {
                            if (!a.ToString().StartsWith("169.254.")) list.Add($"{a}:{Port}");
                        }
                        else if (_dual && !a.IsIPv6LinkLocal && !a.IsIPv6SiteLocal &&
                                 !IPAddress.IsLoopback(a) && (a.GetAddressBytes()[0] & 0xE0) == 0x20)
                            list.Add($"[{a}]:{Port}");
                    }
                }
            }
            catch (Exception ex) { Play.Log($"addresses: {ex.Message}"); }
            Play.Log($"reachable at {list.Count} address(es), upnp {(_upnp != null ? "yes" : "no")}, stun {(stun != null ? "yes" : "no")}");
            return list.Take(12).ToList();
        }

        private string? Stun()
        {
            var req = new byte[20];
            req[1] = 0x01;
            req[4] = 0x21; req[5] = 0x12; req[6] = 0xA4; req[7] = 0x42;
            RandomNumberGenerator.Fill(req.AsSpan(8));
            var server = new IPEndPoint(IPAddress.Parse("74.125.250.129"), 19302);
            try
            {
                var a = Dns.GetHostAddresses("stun.l.google.com")
                    .FirstOrDefault(x => x.AddressFamily == AddressFamily.InterNetwork);
                if (a != null) server = new IPEndPoint(a, 19302);
            }
            catch (SocketException) { }
            var buf = new byte[1500];
            for (int attempt = 0; attempt < 3; attempt++)
            {
                Send(req, server);
                long until = Environment.TickCount64 + 700;
                while (Environment.TickCount64 < until)
                {
                    if (!Receive(buf, 100, out int n, out _) || n < 20 || buf[0] != 1 || buf[1] != 1) continue;
                    for (int off = 20; off + 4 <= n;)
                    {
                        int type = (buf[off] << 8) | buf[off + 1], len = (buf[off + 2] << 8) | buf[off + 3];
                        if (off + 4 + len > n) break;
                        if (type == 0x0020 && len >= 8 && buf[off + 5] == 1)
                        {
                            int port = ((buf[off + 6] << 8) | buf[off + 7]) ^ 0x2112;
                            return $"{buf[off + 8] ^ 0x21}.{buf[off + 9] ^ 0x12}.{buf[off + 10] ^ 0xA4}.{buf[off + 11] ^ 0x42}:{port}";
                        }
                        off += 4 + ((len + 3) & ~3);
                    }
                }
            }
            return null;
        }

        public void Dispose()
        {
            _upnp?.Remove();
            _upnp = null;
            _s.Dispose();
        }
    }

    // A port forward asked from the home router, removed again when done.
    internal sealed class UpnpMapping
    {
        private readonly string _control, _service;
        private readonly int _port;
        public string External { get; }

        private UpnpMapping(string control, string service, int port, string external)
        {
            _control = control; _service = service; _port = port; External = external;
        }

        private static readonly HttpClient Http = new() { Timeout = TimeSpan.FromSeconds(3) };

        public static async Task<UpnpMapping?> TryAsync(int port, CancellationToken ct)
        {
            try
            {
                var location = await FindRouterAsync(ct);
                if (location == null) return null;
                var xml = await Http.GetStringAsync(location, ct);
                var m = Regex.Match(xml, @"<serviceType>(urn:schemas-upnp-org:service:WAN(?:IP|PPP)Connection:\d)</serviceType>.*?<controlURL>([^<]+)</controlURL>", RegexOptions.Singleline);
                if (!m.Success) return null;
                var service = m.Groups[1].Value;
                var control = new Uri(location, m.Groups[2].Value.Trim()).ToString();

                string local;
                using (var probe = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp))
                {
                    probe.Connect(location.Host, location.Port);
                    local = ((IPEndPoint)probe.LocalEndPoint!).Address.ToString();
                }
                var add = await SoapAsync(control, service, "AddPortMapping",
                    $"<NewRemoteHost></NewRemoteHost><NewExternalPort>{port}</NewExternalPort><NewProtocol>UDP</NewProtocol>" +
                    $"<NewInternalPort>{port}</NewInternalPort><NewInternalClient>{local}</NewInternalClient><NewEnabled>1</NewEnabled>" +
                    "<NewPortMappingDescription>PS5 Suite play together</NewPortMappingDescription><NewLeaseDuration>14400</NewLeaseDuration>", ct);
                if (add == null) return null;
                var ip = await SoapAsync(control, service, "GetExternalIPAddress", "", ct);
                var found = Regex.Match(ip ?? "", @"<NewExternalIPAddress>([\d.]+)</NewExternalIPAddress>");
                if (!found.Success) return null;
                return new UpnpMapping(control, service, port, $"{found.Groups[1].Value}:{port}");
            }
            catch (Exception ex) { Play.Log($"upnp: {ex.Message}"); return null; }
        }

        private static async Task<Uri?> FindRouterAsync(CancellationToken ct)
        {
            using var u = new UdpClient(new IPEndPoint(IPAddress.Any, 0));
            var ask = Encoding.ASCII.GetBytes("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n" +
                "MAN: \"ssdp:discover\"\r\nMX: 1\r\nST: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n\r\n");
            await u.SendAsync(ask, ask.Length, new IPEndPoint(IPAddress.Parse("239.255.255.250"), 1900));
            using var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
            cts.CancelAfter(1800);
            try
            {
                while (true)
                {
                    var r = await u.ReceiveAsync(cts.Token);
                    var m = Regex.Match(Encoding.ASCII.GetString(r.Buffer), @"^LOCATION:\s*(\S+)",
                        RegexOptions.IgnoreCase | RegexOptions.Multiline);
                    if (m.Success && Uri.TryCreate(m.Groups[1].Value, UriKind.Absolute, out var loc)) return loc;
                }
            }
            catch (OperationCanceledException) { return null; }
        }

        private static async Task<string?> SoapAsync(string control, string service, string action,
            string args, CancellationToken ct)
        {
            using var msg = new HttpRequestMessage(HttpMethod.Post, control);
            msg.Content = new StringContent("<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" " +
                "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>" +
                $"<u:{action} xmlns:u=\"{service}\">{args}</u:{action}></s:Body></s:Envelope>", Encoding.UTF8, "text/xml");
            msg.Headers.TryAddWithoutValidation("SOAPAction", $"\"{service}#{action}\"");
            using var reply = await Http.SendAsync(msg, ct);
            return reply.IsSuccessStatusCode ? await reply.Content.ReadAsStringAsync(ct) : null;
        }

        public void Remove()
        {
            _ = Task.Run(async () =>
            {
                try
                {
                    await SoapAsync(_control, _service, "DeletePortMapping",
                        $"<NewRemoteHost></NewRemoteHost><NewExternalPort>{_port}</NewExternalPort><NewProtocol>UDP</NewProtocol>",
                        CancellationToken.None);
                }
                catch (Exception ex) { Play.Log($"upnp remove: {ex.Message}"); }
            });
        }
    }
}
