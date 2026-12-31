using System.Linq;
using Avalonia.Controls;
using Avalonia.Media;

namespace PS5Suite
{
    // Page 4 of the 3D look, PKG & Store: package install and conversion, and
    // the Prospero catalog.
    public partial class MainWindow
    {
        private void BuildStoreStands()
        {
            var colour = Color.Parse("#FF8A5A");

            var install = TabHost(TabPkg);
            var parts = install.Children.OfType<Control>().OrderBy(Grid.GetRow).ToList();   // heading, install, status, convert
            var pkg = NewStand(install, OnTab(PageTools, ToolsTabControl, TabPkg));
            pkg.Backdrops.Add((ToolsTabControl, "Bg1E1E1E"));
            pkg.Backdrops.Add((PkgScroll, "Bg1E1E1E"));
            pkg.Relief.Add(parts[0], colour, 0, .12);
            pkg.Relief.Add(parts[1], colour, 0, .10);
            pkg.Relief.Add(parts[2], colour, 0, .08);
            pkg.Relief.Add(parts[3], colour, 0, .05);

            var store = TabHost(TabProspero);
            var rows = store.Children.OfType<Control>().OrderBy(Grid.GetRow).ToList();   // title bar, search bar, list
            var prospero = NewStand(store, OnTab(PageGames, GamesTabControl, TabProspero));
            prospero.Backdrops.Add((GamesTabControl, "Bg1E1E1E"));
            prospero.Relief.Add(rows[0], colour, 0, .16);
            prospero.Relief.Add(rows[1], colour, 0, .14, busy: Open(ProsperoCategoryComboBox, ProsperoSortComboBox));
            prospero.Relief.Add(rows[2], colour, 0, .045);
        }
    }
}
