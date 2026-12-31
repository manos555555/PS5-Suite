using System;
using System.Linq;
using Avalonia;
using Avalonia.Media;

namespace PS5Suite
{
    /// <summary>
    /// A flat rectangle turned in space and seen in perspective: the transform that
    /// puts a control there, the same projection for drawing its thickness, and the
    /// solid sides themselves.
    /// </summary>
    internal readonly record struct Pose3D(Rect Home, Point Eye, double Yaw, double Pitch, double Lift, double Scale)
    {
        public const double Depth = 1050;

        /// <summary>For a RenderTransform with its origin at the top left of the control.</summary>
        public Matrix Matrix
        {
            get
            {
                double r00 = Scale * Math.Cos(Yaw), r01 = Scale * Math.Sin(Pitch) * Math.Sin(Yaw), r11 = Scale * Math.Cos(Pitch);
                double r20 = -Scale * Math.Sin(Yaw), r21 = Scale * Math.Sin(Pitch) * Math.Cos(Yaw);
                double halfW = Home.Width / 2, halfH = Home.Height / 2;
                double a = -r20 / Depth, b = -r21 / Depth, w0 = 1 + (r20 * halfW + r21 * halfH - Lift) / Depth;
                double tx = Home.Center.X - Eye.X, ty = Home.Center.Y - Eye.Y;
                double ox = Eye.X - Home.X, oy = Eye.Y - Home.Y;
                // Written with a last element of 1: Avalonia loses track of what to redraw
                // for a transform that carries its scale there.
                return new Matrix(
                    (r00 + ox * a) / w0, oy * a / w0, a / w0,
                    (r01 + ox * b) / w0, (r11 + oy * b) / w0, b / w0,
                    (-r00 * halfW - r01 * halfH + tx + ox * w0) / w0, (-r11 * halfH + ty + oy * w0) / w0, 1);
            }
        }

        /// <summary>Where a point of the rectangle lands, the given distance behind its face.</summary>
        public Point Project(double u, double v, double back)
        {
            double x = (u - Home.Width / 2) * Scale, y = (v - Home.Height / 2) * Scale, z = -back;
            double y1 = y * Math.Cos(Pitch) - z * Math.Sin(Pitch);
            double z1 = y * Math.Sin(Pitch) + z * Math.Cos(Pitch);
            double x2 = x * Math.Cos(Yaw) + z1 * Math.Sin(Yaw);
            double z2 = -x * Math.Sin(Yaw) + z1 * Math.Cos(Yaw);
            double px = x2 + Home.Center.X - Eye.X, py = y1 + Home.Center.Y - Eye.Y;
            double f = Depth / (Depth - (z2 + Lift));
            return new Point(Eye.X + px * f, Eye.Y + py * f);
        }

        /// <summary>Shadow, back and sides. The face itself is the control, drawn above.</summary>
        public void DrawSolid(DrawingContext g, Color accent, double thickness, Color? face = null)
        {
            double w = Home.Width, h = Home.Height;
            var corners = new[] { (0d, 0d), (w, 0d), (w, h), (0d, h) };
            var pose = this;
            var front = corners.Select(c => pose.Project(c.Item1, c.Item2, 0)).ToArray();
            var rear = corners.Select(c => pose.Project(c.Item1, c.Item2, thickness)).ToArray();
            var shadow = new Point(0, thickness * .85);
            Fill(g, Color.Parse("#70000000"), rear.Select(p => p + shadow).ToArray());
            Fill(g, Shade(accent, .18), rear);
            for (int i = 0; i < 4; i++)
                Fill(g, Shade(accent, i == 2 ? .55 : i == 0 ? .42 : .3), front[i], front[(i + 1) % 4], rear[(i + 1) % 4], rear[i]);
            if (face is { } solid) Fill(g, solid, front);
        }

        private static Color Shade(Color c, double k) =>
            new(255, (byte)(c.R * k + 6), (byte)(c.G * k + 9), (byte)(c.B * k + 18));

        public static void Fill(DrawingContext g, Color colour, params Point[] points)
        {
            var shape = new StreamGeometry();
            using (var c = shape.Open())
            {
                c.BeginFigure(points[0], true);
                foreach (var p in points.Skip(1)) c.LineTo(p);
                c.EndFigure(true);
            }
            g.DrawGeometry(new SolidColorBrush(colour), null, shape);
        }
    }
}
