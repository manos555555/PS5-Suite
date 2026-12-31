using System.Linq;
using Avalonia.Controls;
using Avalonia.Media;

namespace PS5Suite
{
    // Page 8 of the 3D look, Remote Play: status, pairing, Suite Link, play
    // together and paired devices, each a slab of its own.
    public partial class MainWindow
    {
        private void BuildRemoteStand()
        {
            var colour = Color.Parse("#FF6FA8");
            var host = TabHost(TabRemotePlay);
            var parts = host.Children.OfType<StackPanel>().First().Children.OfType<Control>().ToList();   // heading, status, pairing, link, play together, devices
            var remote = NewStand(host, OnTab(PageGames, GamesTabControl, TabRemotePlay));
            remote.Backdrops.Add((GamesTabControl, "Bg1E1E1E"));
            if (TabRemotePlay.Content is ScrollViewer scroll) remote.Backdrops.Add((scroll, "Bg1E1E1E"));
            remote.Relief.Add(parts[0], colour, 0, .14, solid: false);
            remote.Relief.Add(parts[1], colour, .05, .08);
            remote.Relief.Add(parts[2], colour, -.05, .08);
            remote.Relief.Add(parts[3], colour, .05, .07, busy: Open(RpTransportBox));
            remote.Relief.Add(parts[4], colour, -.05, .07);
            remote.Relief.Add(parts[5], colour, .05, .07);
        }
    }
}
