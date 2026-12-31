using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;

namespace PS5Suite
{
    /// <summary>The console's storage as a solid bar: games, user data, reserved, free.</summary>
    public sealed class StorageBar3D : Control
    {
        private static readonly Color[] Colours =
        {
            Color.Parse("#2F9BFF"), Color.Parse("#B48CFF"), Color.Parse("#FFC107"), Color.Parse("#28C76F"),
        };
        private readonly double[] _parts = new double[4];

        public void Set(double games, double user, double reserved, double free)
        {
            (_parts[0], _parts[1], _parts[2], _parts[3]) = (games, user, reserved, free);
            InvalidateVisual();
        }

        protected override Size MeasureOverride(Size available) =>
            new(double.IsInfinity(available.Width) ? 300 : available.Width, 26);

        public override void Render(DrawingContext g)
        {
            double total = _parts[0] + _parts[1] + _parts[2] + _parts[3];
            if (total <= 0) return;
            const double deep = 8;
            double width = Bounds.Width - deep, height = Bounds.Height - deep, x = 0;
            for (int i = 0; i < 4; i++)
            {
                double w = width * _parts[i] / total;
                if (w < .5) continue;
                var c = Colours[i];
                Color Shade(double k) => new(255, (byte)Math.Min(255, c.R * k), (byte)Math.Min(255, c.G * k), (byte)Math.Min(255, c.B * k));
                // top and right face first, then the front over them
                Pose3D.Fill(g, Shade(1.25), new(x, deep), new(x + deep, 0), new(x + w + deep, 0), new(x + w, deep));
                Pose3D.Fill(g, Shade(.55), new(x + w, deep), new(x + w + deep, 0), new(x + w + deep, height), new(x + w, height + deep));
                Pose3D.Fill(g, Shade(.85), new(x, deep), new(x + w, deep), new(x + w, height + deep), new(x, height + deep));
                x += w;
            }
        }
    }
}
