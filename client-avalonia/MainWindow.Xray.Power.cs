using System.Linq;
using Avalonia.Controls;
using Avalonia.Media;

namespace PS5Suite
{
    // Page 11 of the 3D look, Power & Devices: each group is a heading with its
    // own slab under it.
    public partial class MainWindow
    {
        private void BuildPowerStand()
        {
            var colour = Color.Parse("#FF5F78");
            var host = TabHost(TabPower);
            var groups = host.Children.OfType<StackPanel>().First().Children.OfType<Control>().ToList();
            var power = NewStand(host, OnTab(PageTools, ToolsTabControl, TabPower));
            power.Backdrops.Add((ToolsTabControl, "Bg1E1E1E"));
            if (TabPower.Content is ScrollViewer scroll) power.Backdrops.Add((scroll, "Bg1E1E1E"));
            int card = 0;
            foreach (var part in groups)
            {
                if (part is TextBlock heading)
                {
                    heading.Classes.Add("heading");
                    heading.Classes.Add("slim");
                    power.Relief.Add(heading, colour, 0, .14, solid: false);
                }
                else power.Relief.Add(part, colour, card++ % 2 == 0 ? .05 : -.05, .07, busy: Open(LedEffectCombo));
            }
        }
    }
}
