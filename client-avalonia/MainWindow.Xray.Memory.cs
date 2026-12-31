using System.Linq;
using Avalonia.Controls;
using Avalonia.Media;

namespace PS5Suite
{
    // Page 6 of the 3D look, Memory & Apps: the memory editor and the app
    // manager.
    public partial class MainWindow
    {
        private void BuildMemoryStands()
        {
            var colour = Color.Parse("#C8D8FF");

            var editor = TabHost(TabMemory);
            var columns = editor.Children.OfType<Grid>().OrderBy(Grid.GetColumn).ToList();   // processes, search
            var left = columns[0].Children.OfType<Control>().OrderBy(Grid.GetRow).ToList();  // title, processes, regions
            var right = columns[1].Children.OfType<Control>().OrderBy(Grid.GetRow).ToList(); // search, status, results, view and edit
            var mem = NewStand(editor, OnTab(PageTools, ToolsTabControl, TabMemory));
            mem.Backdrops.Add((ToolsTabControl, "Bg1E1E1E"));
            mem.Backdrops.Add((editor, "Bg1E1E1E"));
            mem.Room = 1200;   // two columns with long rows of fields
            mem.Relief.Add(left[0], colour, .10, .10, solid: false);
            mem.Relief.Add(left[1], colour, .10, .06, busy: Open(MemProcessList));
            mem.Relief.Add(left[2], colour, .10, .04);
            mem.Relief.Add(right[0], colour, -.04, .12, busy: Open(MemValueType));
            mem.Relief.Add(right[1], colour, -.04, .10, solid: false);
            mem.Relief.Add(right[2], colour, -.08, .04);
            mem.Relief.Add(right[3], colour, -.04, .08);

            var apps = TabHost(TabApps);
            var rows = apps.Children.OfType<Control>().OrderBy(Grid.GetRow).ToList();        // title, buttons, list, note
            var manager = NewStand(apps, OnTab(PageTools, ToolsTabControl, TabApps));
            manager.Backdrops.Add((ToolsTabControl, "Bg1E1E1E"));
            manager.Backdrops.Add((apps, "Bg1E1E1E"));
            manager.Relief.Add(rows[0], colour, 0, .14, solid: false);
            manager.Relief.Add(rows[1], colour, 0, .12);
            manager.Relief.Add(rows[2], colour, 0, .05);
            manager.Relief.Add(rows[3], colour, 0, .12, solid: false);
        }
    }
}
