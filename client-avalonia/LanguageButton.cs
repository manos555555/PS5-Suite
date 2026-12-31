using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;

namespace PS5Suite
{
    // The flag of a language, drawn: Windows has no flag emoji.
    public sealed class FlagIcon : Control
    {
        private readonly string _code;

        public FlagIcon(string code)
        {
            _code = code;
            Width = 30;
            Height = 20;
            VerticalAlignment = VerticalAlignment.Center;
        }

        private static IBrush Paint(string colour) => new SolidColorBrush(Color.Parse(colour));

        public override void Render(DrawingContext context)
        {
            // every flag is drawn on a 30 x 20 field
            var field = new Rect(0, 0, 30, 20);
            using (context.PushTransform(Matrix.CreateScale(Bounds.Width / 30, Bounds.Height / 20)))
            {
                using (context.PushClip(new RoundedRect(field, 3)))
                    Draw(context);
                context.DrawRectangle(null, new Pen(Paint("#55FFFFFF"), 0.8), new RoundedRect(field.Deflate(0.4), 3));
            }
        }

        private void Draw(DrawingContext c)
        {
            void Box(string colour, double x, double y, double w, double h) => c.FillRectangle(Paint(colour), new Rect(x, y, w, h));
            void Line(string colour, double width, double x1, double y1, double x2, double y2) =>
                c.DrawLine(new Pen(Paint(colour), width), new Point(x1, y1), new Point(x2, y2));
            void Shape(string colour, IEnumerable<Point> points) =>
                c.DrawGeometry(Paint(colour), null, new PolylineGeometry(points, true));
            void Star(string colour, double x, double y, double radius) =>
                Shape(colour, Enumerable.Range(0, 10).Select(i =>
                {
                    double angle = -Math.PI / 2 + i * Math.PI / 5, r = i % 2 == 0 ? radius : radius * 0.4;
                    return new Point(x + r * Math.Cos(angle), y + r * Math.Sin(angle));
                }).ToList());
            void Across(params string[] colours)
            {
                for (int i = 0; i < colours.Length; i++) Box(colours[i], 0, i * 20.0 / colours.Length, 30, 20.0 / colours.Length + 0.05);
            }
            void Down(params string[] colours)
            {
                for (int i = 0; i < colours.Length; i++) Box(colours[i], i * 30.0 / colours.Length, 0, 30.0 / colours.Length + 0.05, 20);
            }

            switch (_code)
            {
                case "en":
                    Box("#012169", 0, 0, 30, 20);
                    Line("#FFFFFF", 4, 0, 0, 30, 20);
                    Line("#FFFFFF", 4, 30, 0, 0, 20);
                    Line("#C8102E", 1.6, 0, 0, 30, 20);
                    Line("#C8102E", 1.6, 30, 0, 0, 20);
                    Box("#FFFFFF", 11.5, 0, 7, 20);
                    Box("#FFFFFF", 0, 6.5, 30, 7);
                    Box("#C8102E", 13, 0, 4, 20);
                    Box("#C8102E", 0, 8, 30, 4);
                    break;
                case "el":
                    for (int i = 0; i < 9; i++) Box(i % 2 == 0 ? "#0D5EAF" : "#FFFFFF", 0, i * 20.0 / 9, 30, 20.0 / 9 + 0.05);
                    double side = 5 * 20.0 / 9, bar = 20.0 / 9;
                    Box("#0D5EAF", 0, 0, side, side);
                    Box("#FFFFFF", (side - bar) / 2, 0, bar, side);
                    Box("#FFFFFF", 0, (side - bar) / 2, side, bar);
                    break;
                case "es":
                    Box("#AA151B", 0, 0, 30, 20);
                    Box("#F1BF00", 0, 5, 30, 10);
                    Box("#AA151B", 7, 7.5, 4, 5);
                    break;
                case "pt-BR":
                    Box("#009C3B", 0, 0, 30, 20);
                    Shape("#FFDF00", new[] { new Point(15, 2), new Point(28, 10), new Point(15, 18), new Point(2, 10) });
                    c.DrawEllipse(Paint("#002776"), null, new Point(15, 10), 4.6, 4.6);
                    Line("#FFFFFF", 0.9, 10.7, 8.8, 19.3, 11.2);
                    break;
                case "fr": Down("#0055A4", "#FFFFFF", "#EF4135"); break;
                case "de": Across("#000000", "#DD0000", "#FFCE00"); break;
                case "it": Down("#009246", "#FFFFFF", "#CE2B37"); break;
                case "ru": Across("#FFFFFF", "#0039A6", "#D52B1E"); break;
                case "zh-Hans":
                    Box("#DE2910", 0, 0, 30, 20);
                    Star("#FFDE00", 6, 6, 3.6);
                    Star("#FFDE00", 11.5, 2.6, 1.3);
                    Star("#FFDE00", 13.6, 5, 1.3);
                    Star("#FFDE00", 13.6, 8.2, 1.3);
                    Star("#FFDE00", 11.5, 10.6, 1.3);
                    break;
                case "ja":
                    Box("#FFFFFF", 0, 0, 30, 20);
                    c.DrawEllipse(Paint("#BC002D"), null, new Point(15, 10), 6, 6);
                    break;
            }
        }
    }

    // Shows the flag and name of the language in use; a press opens all of them.
    public sealed class LanguageButton : Button
    {
        protected override Type StyleKeyOverride => typeof(Button);

        public event Action<string>? Chosen;

        public LanguageButton()
        {
            var flyout = new Flyout { Placement = PlacementMode.Bottom };
            flyout.Opening += (_, _) => flyout.Content = Choices(flyout);
            Flyout = flyout;
            this.Bind(ToolTip.TipProperty, Loc.Watch("Language"));
            ShowCurrent();
        }

        public void ShowCurrent()
        {
            var language = Loc.Languages.First(l => l.Code == Loc.Current);
            var row = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
            row.Children.Add(new FlagIcon(language.Code) { Width = 24, Height = 16 });
            row.Children.Add(new TextBlock { Text = language.Name, VerticalAlignment = VerticalAlignment.Center });
            row.Children.Add(new TextBlock { Text = "▾", Opacity = 0.7, VerticalAlignment = VerticalAlignment.Center });
            Content = row;
        }

        private Control Choices(Flyout flyout)
        {
            var grid = new Avalonia.Controls.Primitives.UniformGrid { Columns = 2, Width = 340 };
            foreach (var language in Loc.Languages)
            {
                bool current = language.Code == Loc.Current;
                var row = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 10 };
                row.Children.Add(new FlagIcon(language.Code));
                row.Children.Add(new TextBlock
                {
                    Text = language.Name,
                    VerticalAlignment = VerticalAlignment.Center,
                    FontSize = 13,
                    FontWeight = current ? FontWeight.Bold : FontWeight.Normal,
                });
                var tile = new Button
                {
                    Content = row,
                    Margin = new Thickness(3),
                    Padding = new Thickness(8, 7),
                    HorizontalAlignment = HorizontalAlignment.Stretch,
                    HorizontalContentAlignment = HorizontalAlignment.Left,
                    BorderThickness = new Thickness(2),
                    BorderBrush = current ? new SolidColorBrush(Color.Parse("#0E9CFF")) : Brushes.Transparent,
                    Tag = language.Code,
                };
                tile.Click += (_, _) =>
                {
                    flyout.Hide();
                    Chosen?.Invoke((string)tile.Tag!);
                };
                grid.Children.Add(tile);
            }
            return grid;
        }
    }
}
