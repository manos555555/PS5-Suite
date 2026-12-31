#if ANDROID
using System;
using Android.Media;

namespace PS5Suite
{
    internal sealed class AndroidH264Decoder : IDisposable
    {
        public event Action? FrameAvailable;

        private readonly object _frameGate = new();
        private readonly global::Android.Views.Surface? _surface;
        private readonly bool _surfaceMode;
        private MediaCodec? _codec;
        private MediaCodec.BufferInfo? _info;
        private long _ptsUs;
        private byte[]? _bgra;
        private byte[]? _yPlane, _uPlane, _vPlane;
        private int _frameW, _frameH;
        private bool _newFrame;   // converted but not yet shown

        // decoding and colour conversion run here: the caller is the network
        // thread of the stream, which must not wait for a picture
        private readonly System.Collections.Concurrent.BlockingCollection<byte[]> _queue = new();
        private System.Threading.Thread? _worker;

        public int Samples, Frames, Errors;
        public string? LastError;
        public int LastW => _frameW;
        public int LastH => _frameH;
        public bool IsSurfaceMode => _surfaceMode;

        private readonly string _mime;

        // H.264 or, with hevc, H.265
        public AndroidH264Decoder(global::Android.Views.Surface? surface = null, bool hevc = false)
        {
            _mime = hevc ? "video/hevc" : "video/avc";
            _surface = surface;
            _surfaceMode = surface != null;
        }

        // Hands over the latest picture (BGRA, width, height) once. False when
        // there is nothing new, so the same picture is never drawn twice.
        public bool TakeFrame(Action<byte[], int, int> draw)
        {
            lock (_frameGate)
            {
                if (!_newFrame || _bgra == null) return false;
                _newFrame = false;
                draw(_bgra, _frameW, _frameH);
                return true;
            }
        }

        private void EnsureCodec()
        {
            if (_codec != null) return;
            _codec = MediaCodec.CreateDecoderByType(_mime);
            var fmt = MediaFormat.CreateVideoFormat(_mime, 1280, 720);
            // a whole key picture has to fit in one input buffer
            fmt.SetInteger(MediaFormat.KeyMaxInputSize, 1024 * 1024);
            fmt.SetInteger(MediaFormat.KeyPriority, 0);
            if ((int)global::Android.OS.Build.VERSION.SdkInt >= 30)
                fmt.SetInteger("low-latency", 1);
            _codec.Configure(fmt, _surface, null, MediaCodecConfigFlags.None);
            _codec.Start();
            _info = new MediaCodec.BufferInfo();
        }

        public void Push(byte[] annexb)
        {
            Samples++;
            if (annexb.Length == 0 || _queue.IsAddingCompleted) return;
            if (_worker == null)
            {
                _worker = new System.Threading.Thread(Work) { IsBackground = true, Name = "h264" };
                _worker.Start();
            }
            try { _queue.Add(annexb); }
            catch (InvalidOperationException) { }   // closing
        }

        private void Work()
        {
            foreach (var annexb in _queue.GetConsumingEnumerable())
            {
                try { Decode(annexb); }
                catch (Exception ex)
                {
                    Errors++;
                    LastError ??= ex.GetType().Name + ": " + ex.Message;
                }
            }
        }

        private void Decode(byte[] annexb)
        {
            EnsureCodec();
            var codec = _codec;
            var info = _info;
            if (codec == null || info == null) return;

            // every sample must reach the decoder: later pictures build on it
            for (int tries = 0; tries < 100; tries++)
            {
                int inIdx = codec.DequeueInputBuffer(1_000);
                if (inIdx < 0) { Drain(codec, info, 0); continue; }
                var ib = codec.GetInputBuffer(inIdx);
                if (ib != null)
                {
                    ib.Clear();
                    ib.Put(annexb);
                    _ptsUs += 16_667;
                    codec.QueueInputBuffer(inIdx, 0, annexb.Length, _ptsUs, MediaCodecBufferFlags.None);
                }
                break;
            }
            // wait a moment for this picture instead of collecting it only when
            // the next one arrives, which would show everything a frame late
            Drain(codec, info, 8_000);
        }

        // Takes what the decoder has ready. Only the newest picture is converted,
        // and none while more samples are waiting: that is how it catches up.
        private void Drain(MediaCodec codec, MediaCodec.BufferInfo info, long waitUs)
        {
            const int TryAgainLater = -1, FormatChanged = -2, BuffersChanged = -3;
            int newest = -1;
            for (;;)
            {
                int outIdx = codec.DequeueOutputBuffer(info, newest < 0 ? waitUs : 0);
                if (outIdx == TryAgainLater) break;
                if (outIdx == FormatChanged || outIdx == BuffersChanged) continue;
                if (outIdx < 0) break;
                if (newest >= 0) codec.ReleaseOutputBuffer(newest, false);
                newest = outIdx;
            }
            if (newest < 0) return;

            if (_surfaceMode)
            {
                codec.ReleaseOutputBuffer(newest, true);
                Frames++;
                FrameAvailable?.Invoke();
                return;
            }
            try { if (_queue.Count == 0) Emit(codec, newest); }
            finally { codec.ReleaseOutputBuffer(newest, false); }
        }

        private void Emit(MediaCodec codec, int outIdx)
        {
            using var img = codec.GetOutputImage(outIdx);
            if (img == null) return;

            var crop = img.CropRect;
            int w = crop?.Width() ?? img.Width;
            int h = crop?.Height() ?? img.Height;
            int cropX = crop?.Left ?? 0, cropY = crop?.Top ?? 0;
            var planes = img.GetPlanes();
            if (planes == null || planes.Length < 3) return;

            CopyPlane(planes[0], ref _yPlane);
            CopyPlane(planes[1], ref _uPlane);
            CopyPlane(planes[2], ref _vPlane);
            var yp = _yPlane; var up = _uPlane; var vp = _vPlane;
            if (yp == null || up == null || vp == null) return;

            int yStride = planes[0].RowStride, yPix = planes[0].PixelStride;
            int uStride = planes[1].RowStride, uPix = planes[1].PixelStride;
            int vStride = planes[2].RowStride, vPix = planes[2].PixelStride;

            int need = w * h * 4;
            lock (_frameGate)
            {
                if (_bgra == null || _bgra.Length < need) _bgra = new byte[need];
                unsafe
                {
                    fixed (byte* yBase = yp, uBase = up, vBase = vp, dBase = _bgra)
                    {
                        byte* dp = dBase;
                        for (int row = 0; row < h; row++)
                        {
                            byte* yRow = yBase + (cropY + row) * yStride + cropX * yPix;
                            int uvRow = (cropY + row) >> 1;
                            byte* uRow = uBase + uvRow * uStride + (cropX >> 1) * uPix;
                            byte* vRow = vBase + uvRow * vStride + (cropX >> 1) * vPix;
                            for (int col = 0; col < w; col++)
                            {
                                int c = yRow[col * yPix] - 16;
                                if (c < 0) c = 0;
                                int d = uRow[(col >> 1) * uPix] - 128;
                                int e = vRow[(col >> 1) * vPix] - 128;
                                int cc = 298 * c;
                                int r = (cc + 409 * e + 128) >> 8;
                                int g = (cc - 100 * d - 208 * e + 128) >> 8;
                                int b = (cc + 516 * d + 128) >> 8;
                                *dp++ = (byte)(b < 0 ? 0 : b > 255 ? 255 : b);
                                *dp++ = (byte)(g < 0 ? 0 : g > 255 ? 255 : g);
                                *dp++ = (byte)(r < 0 ? 0 : r > 255 ? 255 : r);
                                *dp++ = 0xff;
                            }
                        }
                    }
                }
                _frameW = w; _frameH = h; _newFrame = true;
            }
            Frames++;
            FrameAvailable?.Invoke();
        }

        private static void CopyPlane(Image.Plane p, ref byte[]? dst)
        {
            var bb = p.Buffer;
            if (bb == null) return;
            bb.Position(0);
            int len = bb.Remaining();
            if (dst == null || dst.Length < len) dst = new byte[len];
            bb.Get(dst, 0, len);
        }

        public void Dispose()
        {
            if (!_queue.IsAddingCompleted) _queue.CompleteAdding();
            _worker?.Join(500);
            try { _codec?.Stop(); } catch { }
            try { _codec?.Release(); } catch { }
            _codec = null;
        }
    }
}
#endif
