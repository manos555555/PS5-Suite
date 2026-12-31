using System;
using System.IO;
using System.IO.Compression;
using System.Numerics;
using System.Runtime.InteropServices;
using Avalonia;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Platform;

namespace PS5Suite
{
    /// <summary>
    /// The console of the home screen: a real mesh, drawn by the processor with a
    /// depth buffer into a bitmap, so it is the same on desktop and Android.
    /// Model: "PlayStation 5 - PS5" by alzarac (sketchfab.com/alzarac), CC BY 4.0.
    /// Modified: depth corrected, maker's logo closed, lighter mesh.
    /// </summary>
    internal sealed class Console3D
    {
        public const string Credit = "3D model: alzarac · CC BY 4.0 (modified)";

        // The order the groups have in Assets/ps5.mesh.
        [Flags]
        public enum Piece { None = 0, CoverTop = 1, CoverBottom = 2, Body = 4, Strips = 8, Fins = 16, Stand = 32, Ports = 64 }

        public const Piece Core = Piece.Body | Piece.Strips | Piece.Fins | Piece.Ports;

        /// <summary>The camera and the screen mapping of the view that shows the model.</summary>
        public readonly record struct Eye(double X, double Y, double Z, double Distance, double Pitch, double Yaw,
            double CentreX, double CentreY, double Fit);

        /// <summary>How the console stands: 0 upright … 1 lying, and how far the covers moved.</summary>
        public readonly record struct Pose(double Lay, double TopUp, double TopBack, double BottomDown);

        private sealed class Group
        {
            public required Vector3[] Position, Normal;
            public required float[] Glow;
            public required int[] Index;
        }

        private const double LyingLength = 532;       // world units the lying console spans
        private static Group[]? _groups;
        private static float _height = 52;

        private static void Load()
        {
            if (_groups != null) return;
            using var file = AssetLoader.Open(new Uri("avares://PS5Suite/Assets/ps5.mesh"));
            using var zip = new DeflateStream(file, CompressionMode.Decompress);
            using var r = new BinaryReader(zip);
            if (r.ReadInt32() != 0x314D3550) throw new InvalidDataException("ps5.mesh");
            _height = r.ReadSingle();
            var groups = new Group[r.ReadInt32()];
            for (int g = 0; g < groups.Length; g++)
            {
                int vertices = r.ReadInt32(), indices = r.ReadInt32();
                var group = new Group
                {
                    Position = new Vector3[vertices], Normal = new Vector3[vertices],
                    Glow = new float[vertices], Index = new int[indices],
                };
                for (int i = 0; i < vertices; i++) group.Position[i] = new(r.ReadSingle(), r.ReadSingle(), r.ReadSingle());
                for (int i = 0; i < vertices; i++) group.Normal[i] = new Vector3(r.ReadSByte(), r.ReadSByte(), r.ReadSByte()) / 127f;
                for (int i = 0; i < vertices; i++) group.Glow[i] = r.ReadByte() / 255f;
                for (int i = 0; i < indices; i++) group.Index[i] = r.ReadInt32();
                groups[g] = group;
            }
            _groups = groups;
        }

        // ---------------- one layer of pieces, cached while nothing changes ----------------

        private sealed class Layer
        {
            public (Eye, Pose, Piece, double) Key;
            public bool Sharp, Drawn;
            public readonly WriteableBitmap?[] Bitmaps = new WriteableBitmap?[2];
            public int Front;
            public Rect Source, Target;
        }

        private readonly Layer[] _layers = { new(), new(), new() };
        private float[] _depth = Array.Empty<float>();
        private int[] _pixels = Array.Empty<int>(), _row = Array.Empty<int>();
        private Vector3[] _screen = Array.Empty<Vector3>(), _colour = Array.Empty<Vector3>();

        /// <summary>Draws the chosen pieces. <paramref name="slot"/> keeps a separate cache
        /// for each call of a frame; <paramref name="density"/> is pixels per layout unit.</summary>
        public void Draw(DrawingContext g, int slot, Piece pieces, in Eye eye, in Pose pose, Size view, double density)
        {
            if (pieces == Piece.None || view.Width < 1 || view.Height < 1) return;
            Load();
            var layer = _layers[slot];
            var key = (eye, pose, pieces, density);
            bool same = layer.Drawn && layer.Key.Equals(key);
            // moving: one sample a pixel; once it rests: drawn once more, smooth
            if (!same || !layer.Sharp)
            {
                layer.Key = key;
                layer.Sharp = same;
                layer.Drawn = true;
                Rasterise(layer, pieces, eye, pose, view, density, same ? 2 : 1);
            }
            if (layer.Target.Width > 0 && layer.Bitmaps[layer.Front] is { } bitmap)
                g.DrawImage(bitmap, layer.Source, layer.Target);
        }

        private void Rasterise(Layer layer, Piece pieces, in Eye eye, in Pose pose, Size view, double density, int samples)
        {
            float cy = (float)Math.Cos(eye.Yaw), sy = (float)Math.Sin(eye.Yaw);
            float cp = (float)Math.Cos(eye.Pitch), sp = (float)Math.Sin(eye.Pitch);
            float turn = (float)(pose.Lay * Math.PI / 2), ct = MathF.Cos(turn), st = MathF.Sin(turn);
            float unit = (float)(LyingLength / _height);

            int total = 0;
            for (int n = 0; n < _groups!.Length; n++)
                if (((int)pieces & (1 << n)) != 0) total += _groups[n].Position.Length;
            if (_screen.Length < total) { _screen = new Vector3[total]; _colour = new Vector3[total]; }

            // every vertex to the screen, lit on the way
            float minX = float.MaxValue, minY = float.MaxValue, maxX = float.MinValue, maxY = float.MinValue;
            int at = 0;
            for (int n = 0; n < _groups.Length; n++)
            {
                if (((int)pieces & (1 << n)) == 0) continue;
                var group = _groups[n];
                var piece = (Piece)(1 << n);
                bool stand = piece == Piece.Stand;
                float c = stand ? 1 : ct, s = stand ? 0 : st;      // the stand stays on the floor
                float upright = stand ? 36 : (float)(36 + (5 - 36) * pose.Lay);
                float up = piece == Piece.CoverTop ? (float)pose.TopUp : piece == Piece.CoverBottom ? -(float)pose.BottomDown : 0;
                float back = piece == Piece.CoverTop ? (float)pose.TopBack : 0;
                var material = Materials[n];

                for (int i = 0; i < group.Position.Length; i++, at++)
                {
                    var p = group.Position[i];
                    float wx = (p.X * c + p.Y * s) * unit;
                    float wy = (-p.X * s + p.Y * c) * unit + upright + up;
                    float wz = -p.Z * unit + back;

                    float dx = wx - (float)eye.X, dy = wy - (float)eye.Y, dz = wz - (float)eye.Z;
                    float rx = dx * cy - dz * sy, rz = dx * sy + dz * cy;
                    float ry = dy * cp + rz * sp, depth = (float)eye.Distance + rz * cp - dy * sp;
                    depth = MathF.Max(depth, 60);
                    float scale = 1000 / depth * (float)eye.Fit;
                    float sx = (float)eye.CentreX + rx * scale, syy = (float)eye.CentreY - ry * scale;
                    _screen[at] = new(sx, syy, 1 / depth);
                    if (sx < minX) minX = sx;
                    if (sx > maxX) maxX = sx;
                    if (syy < minY) minY = syy;
                    if (syy > maxY) maxY = syy;

                    var q = group.Normal[i];
                    float nx = q.X * c + q.Y * s, ny = -q.X * s + q.Y * c, nz = -q.Z;
                    float vx = nx * cy - nz * sy, vz = nx * sy + nz * cy;
                    var normal = new Vector3(vx, ny * cp + vz * sp, vz * cp - ny * sp);
                    var toEye = Vector3.Normalize(new(-rx, -ry, -depth));
                    var light = Light(material, normal, toEye);
                    if (group.Glow[i] > 0) light += new Vector3(-.09f, .045f, .9f) * group.Glow[i];
                    _colour[at] = new(Screen(light.X), Screen(light.Y), Screen(light.Z));
                }
            }

            // only the part of the view the console covers
            float left = MathF.Max(0, MathF.Floor(minX) - 1), top = MathF.Max(0, MathF.Floor(minY) - 1);
            float right = MathF.Min((float)view.Width, MathF.Ceiling(maxX) + 1), bottom = MathF.Min((float)view.Height, MathF.Ceiling(maxY) + 1);
            if (right - left < 2 || bottom - top < 2) { layer.Target = default; return; }

            float zoom = (float)density;
            int width = Math.Max(1, (int)((right - left) * zoom)), height = Math.Max(1, (int)((bottom - top) * zoom));
            int w = width * samples, h = height * samples;
            if (_depth.Length < w * h) { _depth = new float[w * h]; _pixels = new int[w * h]; }
            Array.Clear(_depth, 0, w * h);
            Array.Clear(_pixels, 0, w * h);

            float k = zoom * samples;
            for (int i = 0; i < total; i++)
                _screen[i] = new((_screen[i].X - left) * k, (_screen[i].Y - top) * k, _screen[i].Z);

            int first = 0;
            for (int n = 0; n < _groups.Length; n++)
            {
                if (((int)pieces & (1 << n)) == 0) continue;
                var group = _groups[n];
                var index = group.Index;
                for (int t = 0; t < index.Length; t += 3)
                    Fill(first + index[t], first + index[t + 1], first + index[t + 2], w, h);
                first += group.Position.Length;
            }

            Show(layer, width, height, samples);
            layer.Source = new Rect(0, 0, width, height);
            layer.Target = new Rect(left, top, width / zoom, height / zoom);
        }

        // One triangle: colours blended between its corners, the nearest wins.
        private void Fill(int i0, int i1, int i2, int w, int h)
        {
            Vector3 a = _screen[i0], b = _screen[i1], c = _screen[i2];
            float area = (b.X - a.X) * (c.Y - a.Y) - (b.Y - a.Y) * (c.X - a.X);
            if (area > -1e-4f && area < 1e-4f) return;
            int x0 = Math.Max(0, (int)MathF.Floor(MathF.Min(a.X, MathF.Min(b.X, c.X))));
            int x1 = Math.Min(w - 1, (int)MathF.Ceiling(MathF.Max(a.X, MathF.Max(b.X, c.X))));
            int y0 = Math.Max(0, (int)MathF.Floor(MathF.Min(a.Y, MathF.Min(b.Y, c.Y))));
            int y1 = Math.Min(h - 1, (int)MathF.Ceiling(MathF.Max(a.Y, MathF.Max(b.Y, c.Y))));
            if (x0 > x1 || y0 > y1) return;

            float inverse = 1 / area;
            float du = (b.Y - c.Y) * inverse, dv = (c.Y - a.Y) * inverse;
            Vector3 ca = _colour[i0], cb = _colour[i1], cc = _colour[i2];
            for (int y = y0; y <= y1; y++)
            {
                float px = x0 + .5f, py = y + .5f;
                float u = ((b.X - px) * (c.Y - py) - (b.Y - py) * (c.X - px)) * inverse;
                float v = ((c.X - px) * (a.Y - py) - (c.Y - py) * (a.X - px)) * inverse;
                for (int x = x0, o = y * w + x0; x <= x1; x++, o++, u += du, v += dv)
                {
                    float s = 1 - u - v;
                    if (u < -1e-5f || v < -1e-5f || s < -1e-5f) continue;
                    float near = u * a.Z + v * b.Z + s * c.Z;      // 1/depth: larger is nearer
                    if (near <= _depth[o]) continue;
                    _depth[o] = near;
                    var colour = ca * u + cb * v + cc * s;
                    _pixels[o] = unchecked((int)0xFF000000) | ((int)colour.X << 16) | ((int)colour.Y << 8) | (int)colour.Z;
                }
            }
        }

        // Into a bitmap (the other one than is on screen), averaging the samples.
        private void Show(Layer layer, int width, int height, int samples)
        {
            int back = 1 - layer.Front;
            var bitmap = layer.Bitmaps[back];
            if (bitmap == null || bitmap.PixelSize.Width < width || bitmap.PixelSize.Height < height)
            {
                bitmap?.Dispose();
                bitmap = new WriteableBitmap(new PixelSize((width + 127) / 128 * 128, (height + 127) / 128 * 128),
                    new Avalonia.Vector(96, 96), PixelFormat.Bgra8888, AlphaFormat.Premul);
                layer.Bitmaps[back] = bitmap;
            }
            // one empty column and row beyond the picture, so scaling never reads old pixels
            int copy = Math.Min(width + 1, bitmap.PixelSize.Width);
            if (_row.Length < copy) _row = new int[copy];
            using (var frame = bitmap.Lock())
            {
                for (int y = 0; y < Math.Min(height + 1, bitmap.PixelSize.Height); y++)
                {
                    Array.Clear(_row, 0, copy);
                    if (y < height)
                    {
                        if (samples == 1) Array.Copy(_pixels, y * width, _row, 0, width);
                        else
                        {
                            int above = y * 2 * width * 2, below = above + width * 2;
                            for (int x = 0; x < width; x++)
                                _row[x] = Average(_pixels[above + x * 2], _pixels[above + x * 2 + 1],
                                    _pixels[below + x * 2], _pixels[below + x * 2 + 1]);
                        }
                    }
                    Marshal.Copy(_row, 0, frame.Address + y * frame.RowBytes, copy);
                }
            }
            layer.Front = back;
        }

        // premultiplied: an empty sample is transparent black, so plain averaging is right
        private static int Average(int a, int b, int c, int d)
        {
            uint p = (uint)a, q = (uint)b, r = (uint)c, s = (uint)d;
            uint low = ((p & 0x00FF00FF) + (q & 0x00FF00FF) + (r & 0x00FF00FF) + (s & 0x00FF00FF)) >> 2;
            uint high = (((p >> 8) & 0x00FF00FF) + ((q >> 8) & 0x00FF00FF) + ((r >> 8) & 0x00FF00FF) + ((s >> 8) & 0x00FF00FF)) >> 2;
            return unchecked((int)((low & 0x00FF00FF) | ((high & 0x00FF00FF) << 8)));
        }

        // ---------------- light ----------------

        private readonly record struct Material(Vector3 Colour, float Rough, Vector3 Own);

        private static readonly Material[] Materials =
        {
            new(new(.86f, .87f, .90f), .14f, default),              // covers
            new(new(.86f, .87f, .90f), .14f, default),
            new(new(.009f, .009f, .010f), .11f, default),           // body
            new(new(0, .006f, .99f), .05f, new(.004f, .028f, 1.2f)),// light strips
            new(new(.005f, .005f, .005f), .18f, default),           // fins
            new(new(.020f, .020f, .022f), .30f, default),           // stand
            new(new(.32f, .32f, .34f), .37f, default),              // ports
        };

        // A small studio, seen from the camera: x right, y up, z away.
        private static readonly Vector3 Key = Vector3.Normalize(new(-.55f, .75f, -.6f));
        private static readonly Vector3 Side = Vector3.Normalize(new(.9f, .1f, -.35f));
        private static readonly Vector3 RimLeft = Vector3.Normalize(new(-.9f, .2f, .55f));
        private static readonly Vector3 RimRight = Vector3.Normalize(new(.9f, .3f, .55f));

        private static Vector3 Light(in Material m, Vector3 n, Vector3 view)
        {
            if (Vector3.Dot(n, view) < 0) n = -n;
            float ambient = .17f + .12f * (n.Y * .5f + .5f);
            var diffuse = new Vector3(ambient)
                        + new Vector3(1f, .98f, .95f) * (.62f * MathF.Max(0, Vector3.Dot(n, Key)))
                        + new Vector3(.55f, .65f, .85f) * (.26f * MathF.Max(0, Vector3.Dot(n, Side)));

            float gloss = 1 - m.Rough, power = 6 + 160 * gloss * gloss;
            var reflected = Vector3.Reflect(-view, n);
            static float Spot(Vector3 r, Vector3 l, float p)
            {
                float d = Vector3.Dot(r, l);
                return d <= 0 ? 0 : MathF.Pow(d, p);
            }
            var mirror = new Vector3(.55f * Spot(reflected, Key, power))
                       + new Vector3(.35f, .55f, 1f) * (.55f * Spot(reflected, RimLeft, power * .35f + 4))
                       + new Vector3(.55f, .7f, 1f) * (.45f * Spot(reflected, RimRight, power * .35f + 4))
                       + new Vector3(.20f, .27f, .42f) * (.35f * MathF.Max(0, reflected.Y))
                       + new Vector3(.6f, .65f, .75f) * (.35f * Spot(reflected, Side, 14));
            float facing = 1 - MathF.Max(0, Vector3.Dot(n, view));
            float fresnel = .04f + .96f * facing * facing * facing * facing * facing;
            float shine = (.10f + .9f * fresnel) * (.35f + .65f * gloss);
            return m.Colour * diffuse + mirror * shine + m.Own;
        }

        // linear light to a screen value 0…255, with a soft shoulder for the whites
        private static readonly byte[] Curve = BuildCurve();

        private static byte[] BuildCurve()
        {
            var table = new byte[2049];
            for (int i = 0; i < table.Length; i++)
            {
                double v = i / 1024.0;
                if (v > .75) v = .75 + .25 * (1 - Math.Exp(-(v - .75) / .25));
                v = Math.Clamp(v, 0, 1);
                v = v <= .0031308 ? v * 12.92 : 1.055 * Math.Pow(v, 1 / 2.4) - .055;
                table[i] = (byte)(v * 255 + .5);
            }
            return table;
        }

        private static float Screen(float v) => Curve[v <= 0 ? 0 : v >= 2 ? 2048 : (int)(v * 1024)];
    }
}
