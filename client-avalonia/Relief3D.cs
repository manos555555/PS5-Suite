using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Media;
using Avalonia.Threading;
using Avalonia.VisualTree;

namespace PS5Suite
{
    /// <summary>
    /// Makes the panels of an existing page solid and turns them in space, where
    /// they are: nothing is moved in the layout. Lies behind the panels, draws their
    /// thickness, and lays the one in use flat and sharp.
    /// </summary>
    public sealed class Relief3D : Control
    {
        private const double Thickness = 24;

        private sealed class Panel3D
        {
            public required Control Target;
            public required Color Accent;
            public required double Yaw, Pitch;      // how it stands when not in use
            public required bool Solid;             // gets an opaque backing
            public Func<bool>? Busy;                // e.g. its menu is open
            public double Turn, Lean, Small;        // current pose (Small: how far it sits back)
            public Rect Home;
        }

        private readonly List<Panel3D> _panels = new();
        private readonly DispatcherTimer _timer;
        private Panel? _host;
        private Point? _pointer;
        private Panel3D? _pressed;
        private double _entered;
        private bool _on;

        public Relief3D()
        {
            IsHitTestVisible = false;
            _timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(33) };
            _timer.Tick += (_, _) => Advance(.033);
        }

        /// <summary>Listens to the pointer on the page that holds the panels.</summary>
        public void Attach(Panel host)
        {
            _host = host;
            host.AddHandler(PointerMovedEvent, (_, e) => _pointer = e.GetPosition(this), RoutingStrategies.Tunnel, true);
            host.AddHandler(PointerPressedEvent, (_, e) =>
            {
                _pointer = e.GetPosition(this);
                _pressed = Under(_pointer.Value);   // nothing moves under a button that is down
            }, RoutingStrategies.Tunnel, true);
            host.AddHandler(PointerReleasedEvent, (_, _) => _pressed = null, RoutingStrategies.Tunnel, true);
            host.PointerExited += (_, _) => _pointer = null;
        }

        public void Add(Control target, Color accent, double yaw, double pitch, bool solid = true, Func<bool>? busy = null)
        {
            target.RenderTransformOrigin = new RelativePoint(0, 0, RelativeUnit.Relative);
            _panels.Add(new Panel3D { Target = target, Accent = accent, Yaw = yaw, Pitch = pitch, Solid = solid, Busy = busy });
        }

        /// <summary>The panels fly in and stand in space.</summary>
        public void Enter()
        {
            _on = true;
            _entered = 0;
            _pointer = null;
            _pressed = null;
            foreach (var p in _panels) (p.Turn, p.Lean, p.Small) = (p.Yaw, p.Pitch, 1);
            _timer.Start();
        }

        /// <summary>Back to an ordinary flat page.</summary>
        public void Leave()
        {
            _on = false;
            _timer.Stop();
            foreach (var p in _panels)
            {
                p.Target.RenderTransform = null;
                p.Target.Opacity = 1;
            }
            InvalidateVisual();
        }

        private Panel3D? Under(Point at) => _panels.FirstOrDefault(p => p.Home.Width > 0 && p.Home.Inflate(5).Contains(at));

        // The place the layout gave a panel, ignoring any transform on the way.
        private Rect HomeOf(Control target)
        {
            if (_host == null || !target.IsEffectivelyVisible || target.Bounds.Width <= 0) return default;
            var at = new Point();
            for (Visual? v = target; v != null && v != _host; v = v.GetVisualParent())
                at += v.Bounds.Position;
            return new Rect(at - Bounds.Position, target.Bounds.Size);
        }

        private void Advance(double seconds)
        {
            if (!_on || !IsEffectivelyVisible) return;
            _entered += seconds;
            bool changed = false;
            foreach (var p in _panels)
            {
                // a panel that grew or moved is drawn again, even while it lies flat
                var home = HomeOf(p.Target);
                if (home == p.Home) continue;
                p.Home = home;
                changed = true;
            }
            var active = _pressed ?? (_pointer is { } at ? Under(at) : null);

            for (int i = 0; i < _panels.Count; i++)
            {
                var p = _panels[i];
                if (p.Home.Width <= 0 || p == _pressed) continue;
                bool facing = p == active || p.Target.IsKeyboardFocusWithin || p.Busy?.Invoke() == true;
                double turn = facing ? 0 : p.Yaw, lean = facing ? 0 : p.Pitch, small = facing ? 0 : 1;
                p.Turn += (turn - p.Turn) * .25;
                p.Lean += (lean - p.Lean) * .25;
                p.Small += (small - p.Small) * .25;
                if (Math.Abs(turn - p.Turn) < .002) p.Turn = turn;
                if (Math.Abs(lean - p.Lean) < .002) p.Lean = lean;
                if (Math.Abs(small - p.Small) < .01) p.Small = small;

                double k = Math.Clamp((_entered - i * .07) / .5, 0, 1), left = Math.Pow(1 - k, 3);
                var pose = PoseOf(p, left);
                // A panel that faces the viewer is left without any transform: flat and sharp.
                bool flat = pose.Yaw == 0 && pose.Pitch == 0 && pose.Lift == 0 && pose.Scale == 1;
                var current = p.Target.RenderTransform?.Value;
                if (flat)
                {
                    if (current != null) { p.Target.RenderTransform = null; changed = true; }
                }
                else
                {
                    var matrix = pose.Matrix;
                    if (current != matrix) { p.Target.RenderTransform = new MatrixTransform(matrix); changed = true; }
                }
                p.Target.Opacity = Math.Min(1, k * 1.8);
            }
            if (changed || _entered < 1.5) InvalidateVisual();
        }

        // Seen from the middle of the page; on a page that scrolls a long way, from
        // just above the panel itself, so that nothing is seen steeply from afar.
        private Point EyeFor(Panel3D p) =>
            new(Bounds.Width / 2, Bounds.Height > 900 ? p.Home.Center.Y - 140 : Bounds.Height / 2);

        // Panels standing back are a little smaller, which leaves room for their sides.
        private Pose3D PoseOf(Panel3D p, double arriving) => new(p.Home, EyeFor(p),
            p.Turn + arriving * .9 * (p.Yaw < 0 ? -1 : 1), p.Lean - arriving * .5, -arriving * 700,
            1 - .035 * p.Small);

        public override void Render(DrawingContext g)
        {
            if (!_on) return;
            for (int i = 0; i < _panels.Count; i++)
            {
                var p = _panels[i];
                if (p.Home.Width <= 0 || !p.Target.IsEffectivelyVisible) continue;
                double k = Math.Clamp((_entered - i * .07) / .5, 0, 1);
                using (g.PushOpacity(Math.Min(1, k * 1.8)))
                    PoseOf(p, Math.Pow(1 - k, 3)).DrawSolid(g, p.Accent, p.Solid ? Thickness : Thickness / 2,
                        p.Solid ? Color.Parse("#F20B1428") : null);
            }
        }
    }
}
