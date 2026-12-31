using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Media;
using Avalonia.Media.Immutable;
using Avalonia.Threading;

namespace PS5Suite
{
    /// <summary>The home screen: an opened 3D console whose parts lead to the
    /// app's pages. Own perspective projection over a DrawingContext, so it is
    /// the same code on desktop and Android.</summary>
    public sealed class XrayView : Control
    {
        public sealed record Part(string Id, string Name, string Hint, Color Colour, double X, double Y, double Z, double Distance);
        public sealed record Tower(string TitleId, string Name, double Gigabytes);

        public static IReadOnlyList<Part> Parts { get; } = new[]
        {
            new Part("conn",  "Connection",           "IP address, payload, remote",  Color.Parse("#7FD0FF"),  -20, -18, -152, 520),
            new Part("files", "Files",                "transfers, NAS, permissions",  Color.Parse("#5AFFC0"),  130, -18, -146, 540),
            new Part("games", "Games",                "library, details, storage",    Color.Parse("#B990FF"),  138,  70,  -20, 720),
            new Part("pkg",   "PKG & Store",          "install, convert, download",   Color.Parse("#FF8A5A"), -105, -12, -112, 520),
            new Part("sys",   "System",               "sensors, hardware, network",   Color.Parse("#FFB04A"),  -20,  -2,    0, 560),
            new Part("mem",   "Memory & Apps",        "processes, memory editor",     Color.Parse("#C8D8FF"),  -92, -16,    0, 520),
            new Part("fan",   "Fan",                  "temperature threshold",        Color.Parse("#5AD8FF"), -420, 112,   30, 640),
            new Part("net",   "Remote Play",          "Suite Link, pairing, network", Color.Parse("#FF6FA8"), -212,   0, -104, 560),
            new Part("cup",   "Trophies",             "unlock, backup",               Color.Parse("#FFD25A"), -196,  -6,    0, 480),
            new Part("save",  "Saves & Screenshots",  "backup, restore, gallery",     Color.Parse("#44E0AE"), -188,  -4,   98, 480),
            new Part("power", "Power & Devices",      "reboot, LED, controllers",     Color.Parse("#FF5F78"),  140,  -6,  122, 540),
            new Part("tools", "Tools & Logs",         "shell, search, logs",          Color.Parse("#9DFF6A"),  -70, -14,  112, 520),
        };

        private static readonly Dictionary<string, (double X, double Z)[]> Traces = new()
        {
            ["conn"]  = new[] { (-20d, 0d), (-20d, -152d) },
            ["files"] = new[] { (-20d, 0d), (30d, 0d), (30d, -146d), (130d, -146d) },
            ["games"] = new[] { (-20d, 0d), (40d, 0d), (40d, 40d), (88d, 40d) },
            ["pkg"]   = new[] { (-20d, 0d), (-105d, -60d), (-105d, -112d) },
            ["net"]   = new[] { (-20d, 0d), (-60d, -60d), (-212d, -60d), (-212d, -104d) },
            ["cup"]   = new[] { (-20d, 0d), (-196d, 0d) },
            ["save"]  = new[] { (-20d, 0d), (-70d, 50d), (-70d, 98d), (-188d, 98d) },
            ["power"] = new[] { (-20d, 0d), (20d, 60d), (20d, 122d), (140d, 122d) },
            ["tools"] = new[] { (-20d, 0d), (-20d, 112d), (-70d, 112d) },
        };

        private struct Camera
        {
            public double X, Y, Z, D, Pitch, Yaw;
        }

        private static readonly Camera Home = new() { X = -90, Y = 45, Z = 0, D = 1080, Pitch = .66, Yaw = -.45 };

        private readonly record struct Spot(Point P, double Scale, double Depth);
        private sealed record Hit(Point[] Poly, string Part, Tower? Tower);
        private sealed class Particle
        {
            public double K, Speed, Radius;
            public (double X, double Y, double Z) From, Mid, To;
            public Color Colour;
        }

        private readonly DispatcherTimer _timer;
        private readonly Random _random = new();
        private readonly List<Hit> _hits = new();
        private readonly List<Particle> _particles = new();
        // First the console stands, turning to face us; then it lies down and opens.
        private static readonly Camera Upright = new() { X = 0, Y = 40, Z = 0, D = 1250, Pitch = .14, Yaw = -.5 };
        private const double LayAt = 1.2, LayTime = .8, OpenAt = 2.8;
        private readonly Console3D _model = new();
        private readonly Stopwatch _clock = new();
        private double _lay, _ease = .13;
        private Camera _camera = new() { X = 0, Y = 40, Z = 0, D = 1500, Pitch = .14, Yaw = -2.2 };
        private Camera _goal = Home;
        private double _time, _open, _fanAngle;
        private string? _hoverPart, _focusPart;
        private Tower? _hoverTower;
        private (string Part, Tower? Tower, double At)? _pending;
        private Point _pressed, _last;
        private bool _down, _dragged;
        private IReadOnlyList<Tower> _towers = Array.Empty<Tower>();

        public XrayView()
        {
            _timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(33) };
            _timer.Tick += (_, _) => Step();
            DetachedFromVisualTree += (_, _) => _timer.Stop();
        }

        /// <summary>A part (and possibly one game tower) was chosen.</summary>
        public event Action<string, Tower?>? PartSelected;

        public IReadOnlyList<Tower> Towers
        {
            get => _towers;
            set => _towers = value;
        }

        /// <summary>SoC temperature in °C, or null when unknown.</summary>
        public int? Temperature { get; set; }

        /// <summary>A transfer is running: show data flowing into the console.</summary>
        public bool Transferring { get; set; }

        /// <summary>Where the subject should sit: the part of the view a page does not cover.
        /// Null means the whole view.</summary>
        public Rect? Frame { get; set; }

        /// <summary>Space at the bottom covered by the phone's part buttons.</summary>
        public double BottomCover { get; set; }

        public void Start()
        {
            _timer.Interval = TimeSpan.FromMilliseconds(Frame == null ? 33 : 50);
            _clock.Restart();
            _timer.Start();
            InvalidateVisual();
        }

        public void LookHome()
        {
            _focusPart = null;
            _pending = null;
            _goal = Home;
        }

        /// <summary>Turn towards a part without reporting it (its page is already open).</summary>
        public void LookAt(string part)
        {
            SkipOpening();
            var p = Parts.First(x => x.Id == part);
            if (part == "fan") p = p with { X = -20 - CoolerSlide, Y = 26 + CoolerLift };
            _focusPart = part;
            _goal = new Camera
            {
                X = p.X, Y = Math.Max(0, p.Y * .5), Z = p.Z,
                D = p.Distance * (Frame != null ? .9 : 1), Pitch = .82, Yaw = p.X > 0 ? -.55 : -.2,
            };
        }

        public void Stop() => _timer.Stop();

        private void SkipOpening()
        {
            if (_time >= OpenAt) return;
            _time = OpenAt;
            _lay = 1;
        }

        private void Step()
        {
            double passed = Math.Min(.1, _clock.Elapsed.TotalSeconds);
            _clock.Restart();
            _time += passed;
            _ease = 1 - Math.Pow(1 - .13, passed * 30);
            double down = Math.Clamp((_time - LayAt) / LayTime, 0, 1);
            _lay = Math.Max(_lay, down * down * (3 - 2 * down));
            double wanted = _time > OpenAt ? 1 : 0;
            _open += (wanted - _open) * (1 - Math.Pow(1 - .07, passed * 30));
            if (Math.Abs(wanted - _open) < .004) _open = wanted;
            var goal = _time < LayAt ? Upright : _goal;
            Approach(ref _camera.X, goal.X);
            Approach(ref _camera.Y, goal.Y);
            Approach(ref _camera.Z, goal.Z);
            Approach(ref _camera.D, goal.D);
            Approach(ref _camera.Pitch, goal.Pitch);
            Approach(ref _camera.Yaw, goal.Yaw);
            var target = Target;
            if (_centreX == 0 && _centreY == 0) (_centreX, _centreY) = (target.X, target.Y);
            Approach(ref _centreX, target.X);
            Approach(ref _centreY, target.Y);
            _fanAngle += .06 + Math.Max(0, (Temperature ?? 55) - 40) * .004;

            if (Transferring && _particles.Count < 160)
                for (int i = 0; i < 3; i++) Send((0, 40, -600), (130, -10, -146), Color.Parse("#5AFFC0"));

            foreach (var p in _particles) p.K += p.Speed;
            _particles.RemoveAll(p => p.K >= 1);

            if (_pending is { } chosen && _time >= chosen.At)
            {
                _pending = null;
                PartSelected?.Invoke(chosen.Part, chosen.Tower);
            }
            InvalidateVisual();
        }

        private void Approach(ref double value, double goal)
        {
            value += (goal - value) * _ease;
            if (Math.Abs(goal - value) < .002) value = goal;
        }

        private void Send((double X, double Y, double Z) from, (double X, double Y, double Z) to, Color colour)
        {
            _particles.Add(new Particle
            {
                K = -_random.NextDouble() * .4,
                Speed = .024,
                Radius = 5 + _random.NextDouble() * 9,
                From = from,
                To = to,
                Mid = ((from.X + to.X) / 2 + (_random.NextDouble() - .5) * 70,
                       Math.Max(from.Y, to.Y) + 170 + (_random.NextDouble() - .5) * 60,
                       (from.Z + to.Z) / 2 + (_random.NextDouble() - .5) * 70),
                Colour = colour,
            });
        }

        // ---------------- input ----------------

        protected override void OnPointerPressed(PointerPressedEventArgs e)
        {
            base.OnPointerPressed(e);
            _down = true;
            _dragged = false;
            _pressed = _last = e.GetPosition(this);
            e.Pointer.Capture(this);
        }

        protected override void OnPointerMoved(PointerEventArgs e)
        {
            base.OnPointerMoved(e);
            var at = e.GetPosition(this);
            if (_down)
            {
                // A finger is never perfectly still: more slack than for a mouse.
                double slack = e.Pointer.Type == PointerType.Mouse ? 5 : 12;
                if (Math.Abs(at.X - _pressed.X) + Math.Abs(at.Y - _pressed.Y) > slack) _dragged = true;
                if (_dragged)
                {
                    _goal.Yaw += (at.X - _last.X) * .006;
                    _goal.Pitch = Math.Clamp(_goal.Pitch + (at.Y - _last.Y) * .004, .2, 1.35);
                }
                _last = at;
                return;
            }
            var hit = Pick(at);
            _hoverPart = hit?.Part;
            _hoverTower = hit?.Tower;
            Cursor = new Cursor(hit != null ? StandardCursorType.Hand : StandardCursorType.Arrow);
        }

        protected override void OnPointerReleased(PointerReleasedEventArgs e)
        {
            base.OnPointerReleased(e);
            if (!_down) return;
            _down = false;
            e.Pointer.Capture(null);
            if (_dragged) return;
            if (_timer.IsEnabled && _time < OpenAt) { SkipOpening(); return; }   // a click moves things along
            var hit = Pick(e.GetPosition(this));
            if (hit != null) Choose(hit.Part, hit.Tower);
        }

        protected override void OnPointerExited(PointerEventArgs e)
        {
            base.OnPointerExited(e);
            _hoverPart = null;
            _hoverTower = null;
        }

        protected override void OnPointerWheelChanged(PointerWheelEventArgs e)
        {
            base.OnPointerWheelChanged(e);
            _goal.D = Math.Clamp(_goal.D * (1 - Math.Sign(e.Delta.Y) * .09), 360, 2200);
            e.Handled = true;
        }

        /// <summary>Fly the camera to a part, then report it.</summary>
        public void Choose(string part, Tower? tower)
        {
            LookAt(part);
            if (_timer.IsEnabled) _pending = (part, tower, _time + .4);
            else PartSelected?.Invoke(part, tower);
        }

        private Hit? Pick(Point at)
        {
            for (int i = _hits.Count - 1; i >= 0; i--)
                if (Inside(at, _hits[i].Poly)) return _hits[i];
            return null;
        }

        private static bool Inside(Point p, Point[] poly)
        {
            bool inside = false;
            for (int i = 0, j = poly.Length - 1; i < poly.Length; j = i++)
                if (poly[i].Y > p.Y != poly[j].Y > p.Y &&
                    p.X < (poly[j].X - poly[i].X) * (p.Y - poly[i].Y) / (poly[j].Y - poly[i].Y) + poly[i].X)
                    inside = !inside;
            return inside;
        }

        // ---------------- drawing ----------------

        private bool Narrow => Bounds.Width < 700;

        private double _centreX, _centreY;

        private Point Target
        {
            get
            {
                if (Frame is { } area) return new Point(area.Center.X, area.Center.Y);
                double height = Bounds.Height - BottomCover;
                return new Point(Bounds.Width / 2, height / 2 + 14);
            }
        }

        private double CoolerSlide => Narrow ? 160 : 400;
        private double CoolerLift => Narrow ? 190 : 86;

        private Spot? Project(double x, double y, double z)
        {
            double dx = x - _camera.X, dy = y - _camera.Y, dz = z - _camera.Z;
            double cy = Math.Cos(_camera.Yaw), sy = Math.Sin(_camera.Yaw);
            double cp = Math.Cos(_camera.Pitch), sp = Math.Sin(_camera.Pitch);
            double rx = dx * cy - dz * sy, rz = dx * sy + dz * cy;
            double ry = dy * cp + rz * sp, depth = _camera.D + rz * cp - dy * sp;
            if (depth < 60) return null;
            double fit = Fit;
            double s = 1000 / depth * fit;
            return new Spot(new Point(CentreX(fit) + rx * s, CentreY - ry * s), s, depth);
        }

        private double Fit => Narrow
            ? Math.Max(.45, Math.Min(Bounds.Width / 620, (Bounds.Height - BottomCover) / 440))
            : Math.Max(.42, Math.Min(Bounds.Width / 1340, Bounds.Height / 720));

        // The phone view has no side labels, so centre on the board itself.
        private double CentreX(double fit) =>
            (_centreX == 0 ? Target.X : _centreX) + (Narrow && _focusPart == null ? -30 * fit * _lay : 0);

        private double CentreY => _centreY == 0 ? Target.Y : _centreY;

        private static Color Alpha(Color c, double a) => new((byte)(Math.Clamp(a, 0, 1) * 255), c.R, c.G, c.B);
        private static ImmutableSolidColorBrush Brush(Color c, double a = 1) => new(Alpha(c, a));
        private static ImmutablePen Pen(Color c, double a, double width = 1) => new(Brush(c, a), width);
        private static Color Hsl(double h, double s, double l, double a = 1) =>
            new HslColor(Math.Clamp(a, 0, 1), h, Math.Clamp(s, 0, 100) / 100, Math.Clamp(l, 0, 100) / 100).ToRgb();

        private static void Polygon(DrawingContext g, Point[] pts, IBrush? fill, IPen? pen)
        {
            var geometry = new StreamGeometry();
            using (var path = geometry.Open())
            {
                path.BeginFigure(pts[0], true);
                for (int i = 1; i < pts.Length; i++) path.LineTo(pts[i]);
                path.EndFigure(true);
            }
            g.DrawGeometry(fill, pen, geometry);
        }

        private Point[]? Ring(double x, double y, double z, double radius, int steps = 36, double turn = 0)
        {
            var pts = new Point[steps + 1];
            for (int i = 0; i <= steps; i++)
            {
                double a = (double)i / steps * Math.PI * 2 + turn;
                if (Project(x + Math.Cos(a) * radius, y, z + Math.Sin(a) * radius) is not { } s) return null;
                pts[i] = s.P;
            }
            return pts;
        }

        private static readonly (int[] Corners, double Light)[] Faces =
        {
            (new[] { 2, 3, 7, 6 }, 1.25), (new[] { 0, 1, 3, 2 }, .85), (new[] { 4, 5, 7, 6 }, .7),
            (new[] { 0, 2, 6, 4 }, .62), (new[] { 1, 3, 7, 5 }, .7),
        };

        private void Box(DrawingContext g, double x, double y, double z, double w, double h, double d,
            double hue, double sat, double light, double alpha, double edge, string? part = null, Tower? tower = null)
        {
            var v = new Spot[8];
            for (int i = 0; i < 8; i++)
            {
                if (Project(x + ((i & 1) != 0 ? w : -w) / 2, y + ((i & 2) != 0 ? h : -h) / 2,
                        z + ((i & 4) != 0 ? d : -d) / 2) is not { } s) return;
                v[i] = s;
            }
            var pen = edge > 0 ? Pen(Hsl(hue, 95, 72), edge) : null;
            foreach (var face in Faces.OrderByDescending(f => f.Corners.Sum(i => v[i].Depth)))
            {
                var poly = face.Corners.Select(i => v[i].P).ToArray();
                Polygon(g, poly, Brush(Hsl(hue, sat, light * face.Light), alpha), pen);
                if (part != null) _hits.Add(new Hit(poly, part, tower));
            }
        }

        private void Glow(DrawingContext g, double x, double y, double z, double radius, Color colour, double alpha)
        {
            if (Project(x, y, z) is not { } s || alpha <= 0) return;
            double r = radius * s.Scale;
            var brush = new RadialGradientBrush
            {
                GradientStops =
                {
                    new GradientStop(Alpha(colour, alpha), 0),
                    new GradientStop(Alpha(colour, 0), 1),
                },
            };
            g.DrawEllipse(brush, null, s.P, r, r);
        }

        private static void Text(DrawingContext g, string text, Point at, double size, Color colour,
            FontWeight weight = FontWeight.Normal, bool centred = false, double maxWidth = 0)
        {
            var formatted = new FormattedText(text, CultureInfo.CurrentCulture, FlowDirection.LeftToRight,
                new Typeface(FontFamily.Default, FontStyle.Normal, weight), size, Brush(colour));
            if (maxWidth > 0)
            {
                formatted.MaxTextWidth = maxWidth;
                formatted.MaxLineCount = 1;
                formatted.Trimming = TextTrimming.CharacterEllipsis;
            }
            g.DrawText(formatted, centred ? new Point(at.X - formatted.Width / 2, at.Y) : at);
        }

        private bool Lit(string part) => _hoverPart == part || _focusPart == part;
        private double Lift(string part) => _hoverPart == part ? 7 : 0;

        public override void Render(DrawingContext g)
        {
            _hits.Clear();
            var all = new Rect(Bounds.Size);
            g.FillRectangle(new RadialGradientBrush
            {
                Center = new RelativePoint(.5, .55, RelativeUnit.Relative),
                GradientOrigin = new RelativePoint(.5, .55, RelativeUnit.Relative),
                RadiusX = new RelativeScalar(.75, RelativeUnit.Relative),
                RadiusY = new RelativeScalar(.75, RelativeUnit.Relative),
                GradientStops =
                {
                    new GradientStop(Color.Parse("#0C1A36"), 0),
                    new GradientStop(Color.Parse("#03050A"), 1),
                },
            }, all);

            var grid = Color.Parse("#468CFF");
            for (int i = -14; i <= 14; i++)
            {
                var pen = Pen(grid, .16 * (1 - Math.Abs(i) / 15.0));
                if (Project(i * 80, -230, -900) is { } a && Project(i * 80, -230, 900) is { } b) g.DrawLine(pen, a.P, b.P);
                if (Project(-1120, -230, i * 64) is { } c && Project(1120, -230, i * 64) is { } d) g.DrawLine(pen, c.P, d.P);
            }

            DrawConsole(g);

            foreach (var p in _particles.Where(p => p.K >= 0))
            {
                double k = p.K, u = 1 - k;
                double Curve(double from, double mid, double to) => u * u * from + 2 * u * k * mid + k * k * to;
                Glow(g, Curve(p.From.X, p.Mid.X, p.To.X), Curve(p.From.Y, p.Mid.Y, p.To.Y),
                    Curve(p.From.Z, p.Mid.Z, p.To.Z), p.Radius, p.Colour, Math.Min(1, u * 3));
            }

            DrawLabels(g);

            // the licence of the model asks for its maker's name
            if (_focusPart == null)
                Text(g, Console3D.Credit, new Point(10, Bounds.Height - BottomCover - 18), 10, Alpha(Color.Parse("#C8E1FF"), .5));

            if (_open < .3)
                Text(g, "PS5 SUITE", new Point(Bounds.Width / 2, Bounds.Height * .06), 34,
                    Alpha(Color.Parse("#C8E1FF"), 1 - _open * 3), FontWeight.Light, centred: true);
        }

        private void DrawBoard(DrawingContext g)
        {
            Box(g, 0, -30, 0, 500, 10, 336, 215, 60, 16, .92, .5);
            foreach (var (id, line) in Traces)
            {
                var colour = Parts.First(p => p.Id == id).Colour;
                bool on = Lit(id);
                var pen = Pen(colour, on ? 1 : .45, on ? 2.4 : 1.2);
                Point? previous = null;
                foreach (var (x, z) in line)
                {
                    var spot = Project(x, -24, z);
                    if (previous is { } a && spot is { } b) g.DrawLine(pen, a, b.P);
                    previous = spot?.P;
                }

                var lengths = line.Skip(1).Select((q, i) => Math.Sqrt(Math.Pow(q.X - line[i].X, 2) + Math.Pow(q.Z - line[i].Z, 2))).ToArray();
                double total = lengths.Sum();
                for (int n = 0; n < 2; n++)
                {
                    double s = (_time * (on ? .55 : .22) + n / 2.0) % 1 * total;
                    int i = 0;
                    while (i < lengths.Length - 1 && s > lengths[i]) s -= lengths[i++];
                    double f = s / lengths[i];
                    Glow(g, line[i].X + (line[i + 1].X - line[i].X) * f, -23, line[i].Z + (line[i + 1].Z - line[i].Z) * f,
                        on ? 16 : 9, colour, on ? 1 : .75);
                }
            }
        }

        private void DrawChips(DrawingContext g)
        {
            var chips = new List<(double X, double Z, Action Draw)>();
            void Add(double x, double z, Action draw) => chips.Add((x, z, draw));
            double heat = Math.Clamp(200 - ((Temperature ?? 55) - 45) * 5.6, 0, 200);

            Add(-20, 0, () =>
            {
                Glow(g, -20, -16, 0, 140, Hsl(heat, 100, 55), .5 + .15 * Math.Sin(_time * 4));
                Box(g, -20, -16 + Lift("sys"), 0, 84, 18, 84, heat, 90, 42, 1, .9, "sys");
                Box(g, -20, -4 + Lift("sys"), 0, 42, 5, 42, heat, 100, 62, 1, .9, "sys");
            });

            (double X, double Z)[] memory = { (-92, -40), (-92, 0), (-92, 40), (50, -44), (-40, -68), (0, -68), (-40, 68), (0, 68) };
            for (int i = 0; i < memory.Length; i++)
            {
                var m = memory[i];
                bool side = i < 4;
                Add(m.X, m.Z, () => Box(g, m.X, -20 + Lift("mem"), m.Z, side ? 24 : 32, 9, side ? 32 : 22,
                    220, 45, Lit("mem") ? 52 : 30, 1, .55, "mem"));
            }

            Add(-212, -104, () =>
            {
                double y = -16 + Lift("net");
                Box(g, -212, y, -104, 62, 18, 48, 335, 70, 34, 1, .9, "net");
                Box(g, -234, y + 30, -118, 6, 44, 6, 335, 80, 55, 1, .8, "net");
                Glow(g, -234, y + 56, -118, 34, Color.Parse("#FF6FA8"), .6 + .4 * Math.Sin(_time * 5));
            });
            Add(-196, 0, () =>
            {
                Box(g, -196, -17 + Lift("cup"), 0, 50, 16, 44, 44, 90, 46, 1, .95, "cup");
                Glow(g, -196, -6, 0, 50, Color.Parse("#FFD25A"), .45);
            });
            Add(-188, 98, () =>
            {
                for (int k = 0; k < 3; k++)
                    Box(g, -188, -21 + k * 8 + Lift("save") * k, 98, 68, 5, 42, 160, 70, 36, 1, .9, "save");
            });
            Add(-105, -112, () =>
            {
                double y = -17 + Lift("pkg");
                Box(g, -105, y, -112, 94, 15, 72, 18, 45, 26, 1, .85, "pkg");
                if (Ring(-105, y + 9, -112, 28, 28, _time) is { } outer)
                    Polygon(g, outer, Brush(Color.Parse("#FF8C5A"), .18), Pen(Color.Parse("#FFAA82"), 1));
                if (Ring(-105, y + 9, -112, 8, 28, _time) is { } inner)
                    Polygon(g, inner, null, Pen(Color.Parse("#FFC8AA"), 1));
            });
            Add(-20, -152, () =>
            {
                double y = -20 + Lift("conn");
                Box(g, -20, y, -152, 86, 10, 18, 205, 80, 34, 1, .9, "conn");
                Box(g, -44, y + 8, -152, 14, 5, 12, 205, 100, 70, 1, 1, "conn");
                Glow(g, -44, y + 10, -152, 34, Color.Parse("#7FD0FF"), .55 + .45 * Math.Sin(_time * 3));
            });
            for (int k = 0; k < 3; k++)
            {
                double x = 96 + k * 34;
                Add(x, -146, () =>
                {
                    double y = -18 + Lift("files");
                    Box(g, x, y, -146, 26, 13, 24, 160, 60, 30, 1, .95, "files");
                    Box(g, x, y, -159, 15, 5, 3, 160, 100, 65, 1, 1, "files");
                });
            }
            Add(140, 122, () =>
            {
                double y = -13 + Lift("power");
                Box(g, 140, y, 122, 156, 22, 44, 352, 45, 28, 1, .85, "power");
                for (int k = 0; k < 3; k++) Box(g, 96 + k * 44, y + 15, 122, 26, 8, 26, 352, 55, 44, 1, .7, "power");
            });
            Add(-70, 112, () =>
            {
                double y = -19 + Lift("tools");
                Box(g, -70, y, 112, 48, 11, 46, 95, 55, 30, 1, .95, "tools");
                for (int k = -2; k < 3; k++)
                {
                    Box(g, -70 + k * 10, y - 4, 86, 3, 3, 7, 95, 40, 60, .8, 0);
                    Box(g, -70 + k * 10, y - 4, 138, 3, 3, 7, 95, 40, 60, .8, 0);
                }
            });
            AddTowers(g, Add);

            foreach (var chip in chips.OrderByDescending(c => Project(c.X, -25, c.Z)?.Depth ?? 0))
                chip.Draw();
        }

        private const int MaxTowers = 30;

        // Where each game tower stands; more games make a tighter grid.
        private IEnumerable<(Tower Game, double X, double Z, double Width, double Height)> TowerLayout()
        {
            var shown = _towers.OrderByDescending(t => t.Gigabytes).Take(MaxTowers).ToList();
            int columns = shown.Count <= 12 ? 3 : shown.Count <= 20 ? 4 : 5;
            int rows = Math.Max(1, (shown.Count + columns - 1) / columns);
            double stepX = 150.0 / columns, stepZ = Math.Min(54, 210.0 / rows);
            double width = Math.Min(38, Math.Min(stepX, stepZ) * .76);
            for (int i = 0; i < shown.Count; i++)
                yield return (shown[i], 64 + stepX / 2 + (i % columns) * stepX, -106 + stepZ / 2 + i / columns * stepZ,
                    width, Math.Min(170, 10 + Math.Sqrt(Math.Max(.05, shown[i].Gigabytes)) * 10));
        }

        private void AddTowers(DrawingContext g, Action<double, double, Action> add)
        {
            if (_towers.Count == 0)
            {
                // No list yet (not connected): empty slots on the drive.
                for (int i = 0; i < 6; i++)
                {
                    double x = 89 + i % 3 * 50, z = -60 + i / 3 * 60;
                    add(x, z, () => Box(g, x, -20, z, 36, 8, 36, 265, 45, Lit("games") ? 45 : 24, .7, .7, "games"));
                }
                return;
            }
            int index = 0;
            foreach (var (game, x, z, width, height) in TowerLayout())
            {
                // A stable colour per title.
                int code = game.TitleId.Aggregate(17, (h, c) => unchecked(h * 31 + c)) & 0x7fffffff;
                double hue = code % 3600 * 137.508 % 360;
                double grown = Math.Clamp(_time * 1.2 - .8 - index++ * .05, 0, 1);
                add(x, z, () =>
                {
                    double hh = height * grown;
                    if (hh < 1) return;
                    bool selected = _hoverTower?.TitleId == game.TitleId;
                    if (selected) Glow(g, x, -25 + hh, z, 70, Hsl(hue, 100, 65), .9);
                    Box(g, x, -25 + hh / 2 + (selected ? 6 : 0), z, width, hh, width, hue, 80, selected ? 56 : 42,
                        .82, selected ? 1 : .75, "games", game);
                });
            }
        }

        private void DrawCooler(DrawingContext g)
        {
            double e = _open, hx = -20 - e * CoolerSlide, hy = 10 + e * (Narrow ? 110 : 30);
            for (int i = 0; i < 11; i++)
            {
                double q = i * 13 - 65;
                Box(g, (e > .5 ? hx : -20) + q, e > .5 ? -70 * e + hy : 2 + e * 30, e > .5 ? 30 : 0, 4, 20, 120,
                    205, 30, 48, .75 - e * .2, .6, "fan");
            }
            double fx = -20 - e * CoolerSlide, fy = 26 + e * CoolerLift, fz = e * 30, radius = 98;
            var blue = Color.Parse("#5AD8FF");
            var pale = Color.Parse("#BEF0FF");
            Glow(g, fx, fy, fz, 170, blue, .3);
            if (Ring(fx, fy - 9, fz, radius) is { } floor)
            {
                Polygon(g, floor, Brush(Color.Parse("#0A1E37"), .55), Pen(blue, .7, 1.5));
                _hits.Add(new Hit(floor, "fan", null));
            }
            for (int blade = 0; blade < 11; blade++)
            {
                double s = _fanAngle + blade / 11.0 * Math.PI * 2;
                Spot? At(double r, double turn, double h) => Project(fx + Math.Cos(s + turn) * r, fy + h, fz + Math.Sin(s + turn) * r);
                if (At(24, 0, -6) is { } a && At(radius - 8, .3, 3) is { } b && At(radius - 8, .62, 3) is { } c && At(24, .55, -6) is { } d)
                    Polygon(g, new[] { a.P, b.P, c.P, d.P }, Brush(Color.Parse("#78DCFF"), .42), Pen(pale, .75));
            }
            if (Ring(fx, fy + 4, fz, 24) is { } hub)
                Polygon(g, hub, Brush(Color.Parse("#1E466E")), Pen(pale, 1, 1.5));
            if (Ring(fx, fy + 10, fz, radius + 8) is { } rim)
                Polygon(g, rim, null, Pen(blue, .9, Lit("fan") ? 4 : 2.5));
        }

        // The console itself, and inside it the board once the top cover lifts.
        private void DrawConsole(DrawingContext g)
        {
            double e = _open;
            double fit = Fit, density = Math.Min(TopLevel.GetTopLevel(this)?.RenderScaling ?? 1, Narrow ? 1.5 : 2);
            var eye = new Console3D.Eye(_camera.X, _camera.Y, _camera.Z, _camera.D, _camera.Pitch, _camera.Yaw,
                CentreX(fit), CentreY, fit);
            var pose = new Console3D.Pose(_lay, e * 260, e * 225, e * 90);
            var size = Bounds.Size;

            bool closed = e < .02;
            double stand = 1 - Math.Clamp(_lay * 2.5, 0, 1);
            if (closed)
            {
                const Console3D.Piece all = Console3D.Core | Console3D.Piece.CoverTop | Console3D.Piece.CoverBottom;
                if (stand >= 1) _model.Draw(g, 0, all | Console3D.Piece.Stand, eye, pose, size, density);
                else
                {
                    if (stand > 0)
                        using (g.PushOpacity(stand)) _model.Draw(g, 1, Console3D.Piece.Stand, eye, pose, size, density);
                    _model.Draw(g, 0, all, eye, pose, size, density);
                }
                return;
            }

            // under the board: the lower cover, and the black body while it fades
            using (g.PushOpacity(1 - .45 * Math.Min(1, e)))
                _model.Draw(g, 0, Console3D.Piece.CoverBottom, eye, pose, size, density);
            double body = 1 - Math.Clamp(e * 2.4, 0, 1);
            if (body > 0)
                using (g.PushOpacity(body)) _model.Draw(g, 1, Console3D.Core, eye, pose, size, density);

            using (g.PushOpacity(Math.Clamp(e * 2.4 - .15, 0, 1)))
            {
                DrawBoard(g);
                DrawChips(g);
                DrawCooler(g);
            }

            double lid = 1 - .93 * Math.Clamp(e * 1.15, 0, 1);
            if (lid > .02)
                using (g.PushOpacity(lid)) _model.Draw(g, 2, Console3D.Piece.CoverTop, eye, pose, size, density);
        }

        // With a page open: a lead from the part to its panel, and the part's name.
        private void DrawFocus(DrawingContext g)
        {
            if (Frame is not { } area) return;
            var part = Parts.First(p => p.Id == _focusPart);
            var (x, y, z) = _focusPart == "fan" ? (-20 - CoolerSlide, 26 + CoolerLift, 30d) : (part.X, part.Y, part.Z);
            if (Project(x, y, z) is not { } spot) return;
            bool beside = area.Width < Bounds.Width * .9;
            var end = beside ? new Point(area.Right, area.Center.Y) : new Point(area.Center.X, area.Bottom);
            g.DrawLine(Pen(part.Colour, .25, 7), spot.P, end);
            g.DrawLine(Pen(part.Colour, .9, 1.5), spot.P, end);
            g.DrawEllipse(Brush(part.Colour), null, spot.P, 5, 5);
            if (!beside) return;
            Text(g, Loc.T(part.Name), new Point(area.Center.X, area.Bottom - 74), 22, Colors.White, FontWeight.SemiBold, centred: true);
            Text(g, Loc.T(part.Hint), new Point(area.Center.X, area.Bottom - 42), 12, part.Colour, centred: true);
        }

        private void DrawLabels(DrawingContext g)
        {
            if (_open < .85) return;
            if (_hoverTower != null)
            {
                foreach (var (game, x, z, _, height) in TowerLayout())
                {
                    if (_hoverTower.TitleId != game.TitleId) continue;
                    if (Project(x, -25 + height + 8, z) is not { } top) continue;
                    Text(g, $"{game.Name} · {game.Gigabytes:0.00} GB", new Point(top.P.X, top.P.Y - 26), 13,
                        Colors.White, FontWeight.SemiBold, centred: true);
                }
            }
            if (Temperature is { } degrees && Project(-20, 30, 0) is { } chip)
                Text(g, $"{degrees} °C", new Point(chip.P.X, chip.P.Y - 16), 13, Colors.White, FontWeight.SemiBold, centred: true);

            if (_focusPart != null)
            {
                DrawFocus(g);
                return;
            }
            // The phone layout lists the parts as buttons under the console instead.
            if (Narrow) return;

            var list = Parts.Select(p => (Part: p, Spot: Project(p.X, p.Y, p.Z)))
                .Where(o => o.Spot != null)
                .Select(o => (o.Part, At: o.Spot!.Value.P))
                .OrderBy(o => o.At.X).ToList();
            int half = (list.Count + 1) / 2;
            double width = 214, step = Math.Min(64, (Bounds.Height - 40) / half);
            double tall = Math.Min(50, step - 4);
            var columns = new[] { list.Take(half).ToList(), list.Skip(half).ToList() };
            for (int side = 0; side < 2; side++)
            {
                var column = columns[side].OrderBy(o => o.At.Y).ToList();
                double bx = side == 1 ? Math.Min(Bounds.Width - width - 12, Bounds.Width * .8) : Math.Max(12, Bounds.Width * .2 - width);
                double top = Bounds.Height / 2 - column.Count * step / 2 + 4;
                for (int i = 0; i < column.Count; i++)
                {
                    var (part, at) = column[i];
                    double by = top + i * step, mid = by + tall / 2, end = side == 1 ? bx : bx + width;
                    bool on = _hoverPart == part.Id;
                    var pen = Pen(part.Colour, on ? 1 : .45, on ? 2 : 1);
                    var elbow = new Point(end + (side == 1 ? -26 : 26), mid);
                    g.DrawLine(pen, at, elbow);
                    g.DrawLine(pen, elbow, new Point(end, mid));
                    g.DrawEllipse(Brush(part.Colour), null, at, on ? 5 : 3, on ? 5 : 3);
                    var box = new Rect(bx, by, width, tall);
                    g.DrawRectangle(Brush(on ? Color.Parse("#223C6C") : Color.Parse("#081022"), .9), Pen(part.Colour, 1), box, 11, 11);
                    Text(g, Loc.T(part.Name), new Point(bx + 13, by + (tall >= 46 ? 7 : 2)), 14, Colors.White, FontWeight.SemiBold, maxWidth: width - 22);
                    if (tall >= 38)
                        Text(g, Loc.T(part.Hint), new Point(bx + 13, by + tall - 19), 11, part.Colour, maxWidth: width - 22);
                    _hits.Add(new Hit(new[] { box.TopLeft, box.TopRight, box.BottomRight, box.BottomLeft }, part.Id, null));
                }
            }
        }
    }
}
