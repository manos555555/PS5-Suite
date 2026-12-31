using System;
using System.Linq;
using System.Net;
using System.Net.Sockets;
using System.Threading;
using System.Threading.Tasks;

// Chooses the Suite Link path: a direct address, a punched tunnel or the
// broker relay. Kept free of UI so it can be tested on its own.

/// <summary>A direct address whose suite port answered.</summary>
/// <param name="Play">Remote Play answers on the same address too.</param>
/// <param name="PlayPort">First of the three Remote Play ports there.</param>
internal readonly record struct DirectPath(string Host, bool Play, int PlayPort = 9295);

internal static class LinkRace
{
    // A tunnel that is ready waits this long for a direct answer still on its
    // way — longer once the suite port there has already answered and only
    // the Remote Play probe is left.
    private const int DirectWaitMs = 400;
    private const int PlayWaitMs = 1600;

    /// <summary>Does anything answer on the Remote Play port? A TCP connect is
    /// not enough: a wedged listener still accepts.</summary>
    public static async Task<bool> ProbeRemotePlayAsync(string host, int ms,
        CancellationToken ct, int port = 9295)
    {
        try
        {
            using var t = new TcpClient(IPAddress.Parse(host).AddressFamily);
            using var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
            cts.CancelAfter(ms);
            await t.ConnectAsync(IPAddress.Parse(host), port, cts.Token);
            var st = t.GetStream();
            await st.WriteAsync(
                "GET /sie/ps5/rp/sess/init HTTP/1.1\r\nHost: ps5\r\nConnection: close\r\n\r\n"u8.ToArray(),
                cts.Token);
            return await st.ReadAsync(new byte[1], cts.Token) == 1;
        }
        catch { return false; }
    }

    // Over IPv6 the console moves to a spare set when 9295 is held by a wedged
    // earlier copy of the payload (suite_link.c, sl_rp6_bind_set).
    private static readonly int[] PlayPorts = { 9295, 9285, 9275, 9265, 9255, 9245 };

    /// <summary>The port where Remote Play answers on this address, or 0.</summary>
    public static async Task<int> FindPlayPortAsync(string host, int ms, CancellationToken ct)
    {
        var ports = host.Contains(':') ? PlayPorts : PlayPorts[..1];
        var tries = ports.ToDictionary(p => ProbeRemotePlayAsync(host, ms, ct, p), p => p);
        while (tries.Count > 0)
        {
            var done = await Task.WhenAny(tries.Keys);
            if (await done) return tries[done];
            tries.Remove(done);
        }
        return 0;
    }

    /// <summary>Which advertised address to use. IPv6 is preferred, but an
    /// address where Remote Play answers beats one where it does not.</summary>
    public static async Task<DirectPath?> FindDirectAsync(string? h6, string? h4,
        Func<string, Task<bool>> suite, Func<string, Task<bool>> play,
        Action<string>? suiteFound, CancellationToken ct)
    {
        async Task<DirectPath?> Check(string? h)
        {
            if (h == null) return null;
            var playing = play(h);
            if (!await suite(h)) return null;
            suiteFound?.Invoke(h);
            return new DirectPath(h, await playing);
        }

        var p6 = Check(h6);
        var p4 = Check(h4);
        var first = h6 == null ? p4 : h4 == null ? p6 : await Task.WhenAny(p6, p4);
        var a = await first;
        if (a is { Play: true })
        {
            if (first == p4 && h6 != null &&
                await Task.WhenAny(p6, Task.Delay(DirectWaitMs, ct)) == p6 &&
                await p6 is { Play: true } six) return six;
            return a;
        }
        var b = await (first == p6 ? p4 : p6);
        if (b is { Play: true }) return b;
        return a ?? b;
    }

    /// <summary>"direct", "punch", "relay" or "" when nothing came up. Direct
    /// wins when Remote Play answers there, then punch; the relay is taken
    /// once punch has failed or had its head start.</summary>
    public static async Task<string> PickAsync<TPunch, TRelay>(
        Task<DirectPath?> direct, Task<TPunch?> punch, Task<TRelay?> relay,
        Func<bool> suiteSeen, int graceMs, CancellationToken ct)
        where TPunch : class where TRelay : class
    {
        static bool Playable(Task<DirectPath?> t) =>
            t.IsCompletedSuccessfully && t.Result is { Play: true };

        var grace = Task.Delay(graceMs, ct);
        while (true)
        {
            if (Playable(direct)) return "direct";
            if (punch.IsCompletedSuccessfully && punch.Result != null)
            {
                if (!direct.IsCompleted)
                    await Task.WhenAny(direct, Task.Delay(suiteSeen() ? PlayWaitMs : DirectWaitMs, ct));
                return Playable(direct) ? "direct" : "punch";
            }
            if (relay.IsCompletedSuccessfully && relay.Result != null &&
                (grace.IsCompleted || (punch.IsCompleted && direct.IsCompleted)))
                return "relay";

            var waiting = new Task[] { direct, punch, relay, grace }
                .Where(t => !t.IsCompleted).ToList();
            // no tunnel is coming: a direct path without Remote Play still
            // carries files, trophies and the rest
            if (direct.IsCompleted && punch.IsCompleted && relay.IsCompleted) break;
            if (waiting.Count == 0) break;
            await Task.WhenAny(waiting);
            ct.ThrowIfCancellationRequested();
        }
        return direct.IsCompletedSuccessfully && direct.Result != null ? "direct" : "";
    }
}
