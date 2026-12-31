using System.Linq;
using Avalonia.Controls;
using Avalonia.Media;

namespace PS5Suite
{
    // Page 3 of the 3D look, the Games list.
    public partial class MainWindow
    {
        private void BuildGamesStand()
        {
            var host = TabHost(TabGames);
            var rows = host.Children.OfType<Control>().OrderBy(Grid.GetRow).ToList();   // title bar, search bar, list
            var stand = NewStand(host, OnTab(PageGames, GamesTabControl, TabGames));
            stand.Backdrops.Add((GamesTabControl, "Bg1E1E1E"));

            var colour = Color.Parse("#B990FF");
            stand.Relief.Add(rows[0], colour, 0, .16);
            stand.Relief.Add(rows[1], colour, 0, .14, busy: Open(GameSortComboBox));
            stand.Relief.Add(rows[2], colour, 0, .045, busy: Open(MountedGamesListBox));
        }
    }
}
