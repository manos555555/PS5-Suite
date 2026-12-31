#if ANDROID
// AndroidOpusPlayer — raw opus frames arrive from the PC_NO_DECODE shim's
// audio callback, are decoded to PCM16 by Concentus (managed opus decoder)
// and written to an AudioTrack. Push runs on the native takion thread and
// never blocks; a worker owns decoder+track so Write's backpressure paces
// playback.

using System;
using System.Collections.Concurrent;
using System.Threading;
using Android.Media;
using Concentus;

namespace PS5Suite
{
    internal sealed class AndroidOpusPlayer : IDisposable
    {
        private const int MaxQueued = 40;   // ~400ms of 10ms opus frames

        private readonly BlockingCollection<byte[]> _in =
            new(new ConcurrentQueue<byte[]>(), MaxQueued);
        private readonly object _startLock = new();
        private Thread? _worker;
        private volatile bool _stop;
        private volatile bool _disposed;
        private int _pushed;
        public Action<string>? Log;

        public void Push(byte[] opus, int rate, int channels)
        {
            if (_disposed) return;
            int n = Interlocked.Increment(ref _pushed);
            if (n == 1 || n % 2000 == 0)
                Log?.Invoke($"opus in #{n}: {opus.Length}B rate={rate} ch={channels}");
            EnsureStarted();
            while (!_in.TryAdd(opus))
                _in.TryTake(out _);      // saturated — drop oldest, keep latency
        }

        private void EnsureStarted()
        {
            if (_worker != null) return;
            lock (_startLock)
            {
                if (_worker != null) return;
                _worker = new Thread(Worker) { IsBackground = true, Name = "opus-player" };
                _worker.Start();
            }
        }

        private void Worker()
        {
            AudioTrack? track = null;
            try
            {
                var decoder = OpusCodecFactory.CreateDecoder(48000, 2);
                var pcm = new short[5760 * 2];
                var pcmBytes = new byte[pcm.Length * 2];

                int minBuf = AudioTrack.GetMinBufferSize(48000, ChannelOut.Stereo, Encoding.Pcm16bit);
#pragma warning disable CS0618, CA1422
                track = new AudioTrack(global::Android.Media.Stream.Music, 48000,
                    ChannelConfiguration.Stereo, Encoding.Pcm16bit, Math.Max(minBuf, 8192),
                    AudioTrackMode.Stream);
#pragma warning restore CS0618, CA1422
                track.Play();
                Log?.Invoke($"opus decoder + audiotrack ready (buf={Math.Max(minBuf, 8192)})");

                long pcmOut = 0, decErr = 0;
                while (!_stop)
                {
                    if (!_in.TryTake(out var opus, 100)) continue;
                    int n;
                    try { n = decoder.Decode(opus, pcm, 5760, false); }
                    catch (Exception ex)
                    {
                        if (++decErr < 5) Log?.Invoke("opus decode ERR: " + ex.Message);
                        continue;
                    }
                    if (n <= 0) continue;
                    int bytes = n * 2 * 2;
                    System.Buffer.BlockCopy(pcm, 0, pcmBytes, 0, bytes);
                    track.Write(pcmBytes, 0, bytes);
                    if (++pcmOut == 1 || pcmOut % 500 == 0)
                        Log?.Invoke($"pcm out #{pcmOut}: {bytes}B ({n} samples)");
                }
            }
            catch (Exception ex) { Log?.Invoke("opus player ERR: " + ex.Message); }
            finally
            {
                try { track?.Stop(); } catch { }
                track?.Release();
            }
        }

        public void Dispose()
        {
            _disposed = true;
            _stop = true;
            try { _in.CompleteAdding(); } catch { }
            try { _worker?.Join(500); } catch { }
        }
    }
}
#endif
