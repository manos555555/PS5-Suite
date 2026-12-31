using System.Linq;
using Avalonia.Controls;
using Avalonia.Media;

namespace PS5Suite
{
    // Page 9 of the 3D look, Trophies: title bar, toolbar, the games and their
    // trophies.
    public partial class MainWindow
    {
        private void BuildTrophyStand()
        {
            var colour = Color.Parse("#FFD25A");
            var host = TabHost(TabTrophies);
            var rows = host.Children.OfType<Control>().OrderBy(Grid.GetRow).ToList();   // title bar, toolbar, the two lists
            var cup = NewStand(host, OnTab(PageGames, GamesTabControl, TabTrophies));
            cup.Backdrops.Add((GamesTabControl, "Bg1E1E1E"));
            cup.Relief.Add(rows[0], colour, 0, .16);
            cup.Relief.Add(rows[1], colour, 0, .14, busy: Open(TrophyUserComboBox, TrophySetSortComboBox));
            cup.Relief.Add(TrophySetsListBox, colour, .12, .045);
            cup.Relief.Add(TrophyItemsListBox, colour, -.08, .045);
        }
    }
}
