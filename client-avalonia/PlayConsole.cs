// "Play together" hosted by the PS5 itself (rphost/): send that program to the
// console, read the two play codes it made, ask how it is doing, stop it.

using System;
using System.Buffers.Binary;
using System.IO;
using System.Net.Sockets;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

namespace PS5Suite
{
    internal static class PlayConsole
    {
        private const string Program = "rphost.elf";       // built into the app
        private const string CodesFile = "/user/data/ps5suite/rphost_codes.txt";
        private const int LoaderPort = 9021, ControlPort = 9161;
        private const byte CmdDownload = 0x13, CmdRemotePlay = 0x84, Data = 3;

        // a build without the program simply does not offer this
        public static bool Available => typeof(PlayConsole).Assembly.GetManifestResourceInfo(Program) != null;

        private static async Task<TcpClient> OpenAsync(string ip, int port)
        {
            var tcp = new TcpClient { NoDelay = true };
            using var limit = new CancellationTokenSource(5000);
            try { await tcp.ConnectAsync(ip, port, limit.Token); return tcp; }
            catch { tcp.Dispose(); throw; }
        }

        // One word to the running program ("status" or "stop") and its answer;
        // null when it is not running.
        public static async Task<string?> AskAsync(string ip, string word)
        {
            try
            {
                using var tcp = await OpenAsync(ip, ControlPort);
                var stream = tcp.GetStream();
                await stream.WriteAsync(Encoding.ASCII.GetBytes(word + "\n"));
                using var reader = new StreamReader(stream, Encoding.ASCII);
                using var limit = new CancellationTokenSource(8000);
                return await reader.ReadLineAsync(limit.Token);
            }
            catch (Exception ex) when (ex is SocketException or IOException or OperationCanceledException) { return null; }
        }

        public static async Task SendAsync(string ip)
        {
            using var elf = typeof(PlayConsole).Assembly.GetManifestResourceStream(Program)
                ?? throw new InvalidOperationException(Program);
            using var tcp = await OpenAsync(ip, LoaderPort);
            await elf.CopyToAsync(tcp.GetStream());
        }

        private static async Task<(byte Code, byte[] Body)> RequestAsync(NetworkStream stream,
            byte command, string text, CancellationToken ct)
        {
            var data = Encoding.ASCII.GetBytes(text);
            var request = new byte[5 + data.Length];
            request[0] = command;
            BinaryPrimitives.WriteInt32LittleEndian(request.AsSpan(1), data.Length);
            data.CopyTo(request, 5);
            await stream.WriteAsync(request, ct);

            var head = new byte[5];
            await stream.ReadExactlyAsync(head, ct);
            int length = BinaryPrimitives.ReadInt32LittleEndian(head.AsSpan(1));
            if (length < 0 || length > 65536) throw new InvalidOperationException("bad reply");
            var body = new byte[length];
            await stream.ReadExactlyAsync(body, ct);
            return (head[0], body);
        }

        // the program uses the pairing the console already has
        public static async Task<bool> PairedAsync(string ip, int port)
        {
            using var limit = new CancellationTokenSource(15000);
            using var tcp = await OpenAsync(ip, port);
            var (_, body) = await RequestAsync(tcp.GetStream(), CmdRemotePlay, "status", limit.Token);
            return Encoding.UTF8.GetString(body).Contains("\"regist_key\"", StringComparison.Ordinal);
        }

        // yours and the friends', or null when the console has none yet
        public static async Task<(string Own, string Friend)?> CodesAsync(string ip, int port)
        {
            using var limit = new CancellationTokenSource(15000);
            using var tcp = await OpenAsync(ip, port);
            var stream = tcp.GetStream();
            var (code, body) = await RequestAsync(stream, CmdDownload, CodesFile, limit.Token);
            if (code != Data || body.Length < 8) return null;
            long size = BinaryPrimitives.ReadInt64LittleEndian(body);
            if (size <= 0 || size > 4096) return null;
            var file = new byte[size];
            await stream.ReadExactlyAsync(file, limit.Token);

            string? own = null, friend = null;
            foreach (var line in Encoding.ASCII.GetString(file).Split('\n'))
            {
                if (line.StartsWith("owner=", StringComparison.Ordinal)) own = Play.Parse(line[6..].Trim());
                if (line.StartsWith("friend=", StringComparison.Ordinal)) friend = Play.Parse(line[7..].Trim());
            }
            return own != null && friend != null ? (own, friend) : null;
        }
    }
}
