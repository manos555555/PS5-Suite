using System.Linq;
using Avalonia.Controls;
using Avalonia.Media;

namespace PS5Suite
{
    // Page 5 of the 3D look, System: every card of the monitor is a slab of
    // its own.
    public partial class MainWindow
    {
        private void BuildSystemStand()
        {
            var colour = Color.Parse("#FFB04A");
            var host = ScrollHost(PageSystem);
            var column = host.Children.OfType<StackPanel>().First().Children.OfType<Control>().ToList();   // title, two rows of cards, sensors, network, modules, note
            var stand = NewStand(host, () => PageSystem.IsVisible);

            void Card(Control card, double yaw, double pitch) => stand.Relief.Add(card, colour, yaw, pitch);

            stand.Relief.Add(column[0], colour, 0, .14, solid: false);
            var info = SysInfoRowGrid.Children.OfType<Border>().ToList();
            Card(info[0], .10, .08);
            Card(info[1], -.10, .08);
            Card(column[2], 0, .12);                        // live sensors
            var usage = SysCpuMemRowGrid.Children.OfType<Border>().ToList();
            Card(usage[0], .10, .06);
            Card(usage[1], -.10, .06);
            Card(column[4], 0, .07);                        // network
            Card(column[5], 0, .07);                        // loaded modules
            stand.Relief.Add(column[6], colour, 0, .14, solid: false);
        }
    }
}
