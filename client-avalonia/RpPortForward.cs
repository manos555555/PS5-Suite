using System;
using System.Collections.Generic;
using System.Net;
using System.Net.Sockets;
using System.Threading;
using System.Threading.Tasks;

// Remote Play on a console that had to use spare ports: the stream engine only
// knows 9295-9297, so those are served on loopback and carried to the spare
// ones.
internal sealed class RpPortForward : IDisposable
{
    private readonly CancellationTokenSource _cts = new();
    private readonly List<IDisposable> _open = new();
    private readonly TcpListener _listener = new(IPAddress.Loopback, 9295);

    public RpPortForward(string host, int basePort)
    {
        var far = IPAddress.Parse(host);
        try
        {
            _listener.Start();
            for (int i = 0; i < 3; i++) Udp(9295 + i, new IPEndPoint(far, basePort + i));
        }
        catch { Dispose(); throw; }
        _ = Task.Run(() => AcceptAsync(new IPEndPoint(far, basePort)));
    }

    private void Udp(int localPort, IPEndPoint far)
    {
        var near = new UdpClient(new IPEndPoint(IPAddress.Loopback, localPort));
        _open.Add(near);
        var away = new UdpClient(far.AddressFamily);
        _open.Add(away);
        away.Connect(far);
        near.Client.ReceiveBufferSize = 1 << 20;
        away.Client.ReceiveBufferSize = 1 << 20;
        IPEndPoint? engine = null;   // where the replies go
        _ = Task.Run(() => PumpAsync(async () =>
        {
            var r = await near.ReceiveAsync(_cts.Token);
            engine = r.RemoteEndPoint;
            await away.SendAsync(r.Buffer, _cts.Token);
        }));
        _ = Task.Run(() => PumpAsync(async () =>
        {
            var r = await away.ReceiveAsync(_cts.Token);
            if (engine is { } to) await near.SendAsync(r.Buffer, to, _cts.Token);
        }));
    }

    private async Task PumpAsync(Func<Task> step)
    {
        while (!_cts.IsCancellationRequested)
        {
            try { await step(); }
            catch (SocketException) { }   // one refused datagram is not the end
            catch (Exception) { break; }
        }
    }

    private async Task AcceptAsync(IPEndPoint far)
    {
        while (!_cts.IsCancellationRequested)
        {
            TcpClient near;
            try { near = await _listener.AcceptTcpClientAsync(_cts.Token); }
            catch { break; }
            _ = Task.Run(() => CarryAsync(near, far));
        }
    }

    private async Task CarryAsync(TcpClient near, IPEndPoint far)
    {
        using var a = near;
        using var b = new TcpClient(far.AddressFamily);
        try
        {
            await b.ConnectAsync(far, _cts.Token);
            a.NoDelay = b.NoDelay = true;
            using var stop = CancellationTokenSource.CreateLinkedTokenSource(_cts.Token);
            var up = a.GetStream().CopyToAsync(b.GetStream(), stop.Token);
            var down = b.GetStream().CopyToAsync(a.GetStream(), stop.Token);
            await Task.WhenAny(up, down);
            stop.Cancel();
            try { await Task.WhenAll(up, down); } catch { }
        }
        catch { }
    }

    public void Dispose()
    {
        _cts.Cancel();
        try { _listener.Stop(); } catch { }
        foreach (var d in _open) d.Dispose();
        _open.Clear();
    }
}
