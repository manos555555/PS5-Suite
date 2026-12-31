using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Threading;

namespace PS5Suite
{
    /// <summary>
    /// Real controls on solid slabs standing in space. Each slab has thickness and
    /// stands at an angle; the one in use turns to face the viewer and comes forward.
    /// The controls stay ordinary controls: the same transform that draws them is
    /// the one that receives the pointer.
    /// </summary>
    public sealed class Stage3D : Panel
    {
        private const double Thickness3D = 30, Gap = 40, Edge = 34;

        private sealed class Slab
        {
            public required Border Face;
            public required Color Accent;
            public int Column;
            public Rect Home;                       // where it lies when seen head on
            public double Yaw, Pitch, Lift;         // current pose
        }

        // Panels cannot paint, so the slabs' sides and the cable are drawn by a layer behind them.
        private sealed class Scenery : Control
        {
            public required Action<DrawingContext> Paint;
            public override void Render(DrawingContext context) => Paint(context);
        }

        private readonly Scenery _scenery;
        private readonly List<Slab> _slabs = new();
        private readonly DispatcherTimer _timer;
        private Point? _pointer;
        private Slab? _pressed;
        private double _time, _entered;
        private int _columns = 1;

        /// <summary>Draws the cable from the console and lets pulses run along it.</summary>
        public bool Live { get; set; }

        public Stage3D()
        {
            _scenery = new Scenery { Paint = Draw };
            Children.Add(_scenery);
            _timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(33) };
            _timer.Tick += (_, _) => Advance(.033);
            AddHandler(PointerMovedEvent, (_, e) => _pointer = e.GetPosition(this), RoutingStrategies.Tunnel, true);
            AddHandler(PointerPressedEvent, (_, e) =>
            {
                _pointer = e.GetPosition(this);
                _pressed = Under(_pointer.Value);   // nothing moves under a finger that is down
            }, RoutingStrategies.Tunnel, true);
            AddHandler(PointerReleasedEvent, (_, e) =>
            {
                _pressed = null;
                if (e.Pointer.Type == PointerType.Touch) _pointer = e.GetPosition(this);
            }, RoutingStrategies.Tunnel, true);
            PointerCaptureLost += (_, _) => _pressed = null;
            PointerExited += (_, _) => _pointer = null;
        }

        public void Add(Control content, int column, Color accent)
        {
            var face = new Border
            {
                Child = content,
                CornerRadius = new CornerRadius(14),
                BorderThickness = new Thickness(1.5),
                BorderBrush = new SolidColorBrush(accent, .85),
                Background = new LinearGradientBrush
                {
                    StartPoint = new RelativePoint(0, 0, RelativeUnit.Relative),
                    EndPoint = new RelativePoint(1, 1, RelativeUnit.Relative),
                    GradientStops = { new GradientStop(Color.Parse("#FA14234A"), 0), new GradientStop(Color.Parse("#FA0A1226"), 1) },
                },
                Padding = new Thickness(10),
                RenderTransformOrigin = new RelativePoint(0, 0, RelativeUnit.Relative),
            };
            _slabs.Add(new Slab { Face = face, Accent = accent, Column = column });
            Children.Add(face);
        }

        /// <summary>Slabs fly in from the back of the scene.</summary>
        public void Enter()
        {
            _entered = 0;
            _time = 0;
            _pointer = null;
            _pressed = null;
            _timer.Start();
            Advance(0);
        }

        public void Leave() => _timer.Stop();

        /// <summary>Ends the flight at once (used when something must be clickable right now).</summary>
        public void Settle()
        {
            _entered = 10;
            for (int i = 0; i < 60; i++) Advance(0);
        }

        protected override Size MeasureOverride(Size available)
        {
            double width = double.IsInfinity(available.Width) ? 900 : available.Width;
            int wanted = _slabs.Count == 0 ? 1 : _slabs.Max(s => s.Column) + 1;
            double slab = Math.Min(360, Math.Max(220, width - 2 * Edge));
            _columns = width >= wanted * 360 + (wanted - 1) * Gap + 2 * Edge ? wanted : 1;
            _scenery.Measure(new Size(width, 0));
            foreach (var s in _slabs) s.Face.Measure(new Size(slab, double.PositiveInfinity));

            var heights = new double[_columns];
            foreach (var s in _slabs)
                heights[_columns == 1 ? 0 : s.Column] += s.Face.DesiredSize.Height + Gap;
            return new Size(width, heights.Max() - Gap + 2 * Edge);
        }

        protected override Size ArrangeOverride(Size final)
        {
            double slab = Math.Min(360, Math.Max(220, final.Width - 2 * Edge));
            double total = _columns * slab + (_columns - 1) * Gap;
            var heights = new double[_columns];
            foreach (var s in _slabs)
                heights[_columns == 1 ? 0 : s.Column] += s.Face.DesiredSize.Height + Gap;
            var tops = heights.Select(h => Math.Max(Edge, (final.Height - (h - Gap)) / 2)).ToArray();
            foreach (var s in _slabs)
            {
                int column = _columns == 1 ? 0 : s.Column;
                s.Home = new Rect((final.Width - total) / 2 + column * (slab + Gap), tops[column], slab, s.Face.DesiredSize.Height);
                tops[column] += s.Home.Height + Gap;
                s.Face.Arrange(s.Home);
            }
            _scenery.Arrange(new Rect(final));
            Pose();
            return final;
        }

        private Slab? Under(Point p) => _slabs.FirstOrDefault(s => s.Home.Inflate(14).Contains(p));

        private void Advance(double seconds)
        {
            if (!IsEffectivelyVisible && seconds > 0) return;
            _time += seconds;
            _entered += seconds;
            var active = _pressed ?? (_pointer is { } p ? Under(p) : null);
            for (int i = 0; i < _slabs.Count; i++)
            {
                var s = _slabs[i];
                if (s == _pressed) continue;
                bool facing = s == active || s.Face.IsKeyboardFocusWithin;
                // Side by side they turn towards each other; stacked they lean back.
                double yaw = facing || _columns == 1 ? 0 : (s.Column == 0 ? .40 : -.40);
                double pitch = facing ? 0 : _columns == 1 ? .13 : .09;
                double lift = facing ? 26 : Math.Sin(_time * 1.3 + i * 1.9) * 4;
                s.Yaw += (yaw - s.Yaw) * .2;
                s.Pitch += (pitch - s.Pitch) * .2;
                s.Lift += (lift - s.Lift) * .2;
                if (facing && Math.Abs(s.Yaw) < .002 && Math.Abs(s.Pitch) < .002) (s.Yaw, s.Pitch) = (0, 0);
                if (facing && Math.Abs(s.Lift - lift) < .05) s.Lift = lift;
            }
            Pose();
        }

        // Rotation of a slab followed by a perspective with its eye at the centre of the stage.
        private (double Yaw, double Pitch, double Lift, double Fade) PoseOf(Slab s)
        {
            double k = Math.Clamp((_entered - _slabs.IndexOf(s) * .09) / .55, 0, 1);
            double left = Math.Pow(1 - k, 3);
            return (s.Yaw + left * .9 * (s.Column == 0 ? 1 : -1), s.Pitch - left * .35, s.Lift - left * 700, Math.Min(1, k * 1.8));
        }

        private Pose3D At(Slab s)
        {
            var (yaw, pitch, lift, _) = PoseOf(s);
            return new Pose3D(s.Home, new Point(Bounds.Width / 2, Bounds.Height / 2), yaw, pitch, lift, 1);
        }

        private void Pose()
        {
            foreach (var s in _slabs)
            {
                if (s.Home.Width <= 0) continue;
                var matrix = At(s).Matrix;
                if (s.Face.RenderTransform?.Value != matrix) s.Face.RenderTransform = new MatrixTransform(matrix);
                s.Face.Opacity = PoseOf(s).Fade;
            }
            _scenery.InvalidateVisual();
        }

        private void Draw(DrawingContext g)
        {
            // An invisible sheet, so that the pointer is followed between the slabs too.
            g.FillRectangle(Brushes.Transparent, new Rect(Bounds.Size));
            if (_slabs.Count > 0 && _slabs[0].Home.Width > 0) DrawCable(g);
            foreach (var s in _slabs)
            {
                if (s.Home.Width <= 0) continue;
                using (g.PushOpacity(PoseOf(s).Fade))
                    At(s).DrawSolid(g, s.Accent, Thickness3D);
            }
        }

        private void DrawCable(DrawingContext g)
        {
            var s = _slabs[0];
            var end = At(s).Project(0, Math.Min(54, s.Home.Height / 2), Thickness3D / 2);
            var start = new Point(0, Math.Min(Bounds.Height - 20, end.Y + 90));
            var middle = new Point((start.X + end.X) / 2, start.Y);
            var colour = Live ? Color.Parse("#3DF59A") : Color.Parse("#E0566A");
            var path = new StreamGeometry();
            using (var c = path.Open())
            {
                c.BeginFigure(start, false);
                c.QuadraticBezierTo(middle, end);
                c.EndFigure(false);
            }
            g.DrawGeometry(null, new Pen(new SolidColorBrush(colour, .22), 10), path);
            g.DrawGeometry(null, new Pen(new SolidColorBrush(colour, .9), 2.5,
                Live ? null : new DashStyle(new double[] { 3, 3 }, 0), PenLineCap.Round), path);
            g.DrawEllipse(new SolidColorBrush(colour), null, end, 5, 5);
            if (!Live) return;
            for (int i = 0; i < 3; i++)
            {
                double t = (_time * .55 + i / 3d) % 1, u = 1 - t;
                var p = new Point(u * u * start.X + 2 * u * t * middle.X + t * t * end.X,
                                  u * u * start.Y + 2 * u * t * middle.Y + t * t * end.Y);
                g.DrawEllipse(new SolidColorBrush(colour, .35), null, p, 8, 8);
                g.DrawEllipse(Brushes.White, null, p, 2.6, 2.6);
            }
        }
    }
}
