using System.Linq;
using Avalonia.Controls;
using Avalonia.Media;

namespace PS5Suite
{
    // Page 7 of the 3D look, Fan: the current threshold and the way to set it.
    public partial class MainWindow
    {
        private void BuildFanStand()
        {
            var colour = Color.Parse("#5AD8FF");
            var host = TabHost(TabFan);
            var rows = host.Children.OfType<Control>().OrderBy(Grid.GetRow).ToList();   // title, current, new
            var fan = NewStand(host, OnTab(PageTools, ToolsTabControl, TabFan));
            fan.Backdrops.Add((ToolsTabControl, "Bg1E1E1E"));
            fan.Backdrops.Add((host, "Bg1E1E1E"));
            fan.Relief.Add(rows[0], colour, 0, .14, solid: false);
            fan.Relief.Add(rows[1], colour, .10, .08);
            fan.Relief.Add(rows[2], colour, -.06, .08);
        }
    }
}
