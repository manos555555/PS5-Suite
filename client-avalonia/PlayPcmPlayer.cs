#if ANDROID
// "Play together" on a phone: the host's sound arrives as plain 48 kHz stereo,
// the other players' voices as 16 kHz mono.
using System;
using System.Collections.Concurrent;
using Android.Media;

namespace PS5Suite
{
    internal sealed class PlayPcmPlayer : IDisposable
    {
        // short: sound that is late is better left out
        private readonly BlockingCollection<byte[]> _queue = new(12);
        private readonly System.Threading.Thread _thread;

        private readonly int _rate;
        private readonly ChannelOut _channels;

        public PlayPcmPlayer(int rate = 48000, bool stereo = true)
        {
            _rate = rate;
            _channels = stereo ? ChannelOut.Stereo : ChannelOut.Mono;
            _thread = new System.Threading.Thread(Run) { IsBackground = true, Name = "play-sound" };
            _thread.Start();
        }

        public void Push(byte[] pcm)
        {
            if (!_queue.IsAddingCompleted)
                try { _queue.TryAdd(pcm); } catch (InvalidOperationException) { }
        }

        private void Run()
        {
            AudioTrack? track = null;
            try
            {
                int min = AudioTrack.GetMinBufferSize(_rate, _channels, Encoding.Pcm16bit);
                // about a tenth of a second: more would only add delay
                int size = Math.Max(min * 2, _channels == ChannelOut.Mono ? _rate / 5 : 16384);
                track = new AudioTrack.Builder()
                    .SetAudioAttributes(new AudioAttributes.Builder()
                        .SetUsage(AudioUsageKind.Game)!
                        .SetContentType(AudioContentType.Music)!
                        .Build()!)
                    .SetAudioFormat(new AudioFormat.Builder()
                        .SetEncoding(Encoding.Pcm16bit)!
                        .SetSampleRate(_rate)!
                        .SetChannelMask(_channels)
                        .Build()!)
                    .SetBufferSizeInBytes(size)
                    .SetTransferMode(AudioTrackMode.Stream)
                    .Build();
                track.Play();
                foreach (var pcm in _queue.GetConsumingEnumerable())
                    track.Write(pcm, 0, pcm.Length);
            }
            catch (Exception ex) { App.LogToFile($"[play] sound: {ex.Message}"); }
            finally
            {
                try { track?.Stop(); } catch { }
                track?.Release();
            }
        }

        public void Dispose()
        {
            if (!_queue.IsAddingCompleted) _queue.CompleteAdding();
            _thread.Join(500);
        }
    }
}
#endif
