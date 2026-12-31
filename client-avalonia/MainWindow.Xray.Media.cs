using System.Linq;
using Avalonia.Controls;
using Avalonia.Media;

namespace PS5Suite
{
    // Page 10 of the 3D look, Saves & Screenshots.
    public partial class MainWindow
    {
        private void BuildMediaStands()
        {
            var colour = Color.Parse("#44E0AE");
            foreach (var (tab, list) in new[] { (TabSaves, SavesListBox), (TabScreenshots, ScreenshotsListBox) })
            {
                var host = TabHost(tab);
                var rows = host.Children.OfType<Control>().OrderBy(Grid.GetRow).ToList();   // title and buttons, list
                var stand = NewStand(host, OnTab(PageMedia, MediaTabControl, tab));
                stand.Backdrops.Add((MediaTabControl, "Bg1E1E1E"));
                stand.Relief.Add(rows[0], colour, 0, .16);
                stand.Relief.Add(rows[1], colour, 0, .045, busy: Open(list));
            }
        }
    }
}
