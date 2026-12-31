using System.Linq;
using Avalonia.Controls;
using Avalonia.Media;

namespace PS5Suite
{
    // Page 12 of the 3D look, Tools & Logs: shell, search, kernel log and the
    // program's own log.
    public partial class MainWindow
    {
        private void BuildToolStands()
        {
            var colour = Color.Parse("#9DFF6A");

            // the rows of a tab, top to bottom, each a slab
            (Stand Stand, System.Collections.Generic.List<Control> Rows) Tool(TabItem tab, string backdrop)
            {
                var host = TabHost(tab);
                var rows = host.Children.OfType<Control>().OrderBy(Grid.GetRow).ToList();
                var stand = NewStand(host, OnTab(PageTools, ToolsTabControl, tab));
                stand.Backdrops.Add((ToolsTabControl, "Bg1E1E1E"));
                stand.Backdrops.Add((host, backdrop));
                return (stand, rows);
            }

            var (shell, lines) = Tool(TabShell, "Bg0D0D0D");        // greeting, output, command, buttons
            shell.Relief.Add(lines[0], colour, 0, .14);
            shell.Relief.Add(lines[1], colour, 0, .05);
            shell.Relief.Add(lines[2], colour, 0, .12);
            shell.Relief.Add(lines[3], colour, 0, .12, solid: false);

            var (search, parts) = Tool(TabSearch, "Bg1E1E1E");      // index, search box, results
            search.Relief.Add(parts[0], colour, 0, .14);
            search.Relief.Add(parts[1], colour, 0, .12, solid: false);
            search.Relief.Add(parts[2], colour, 0, .045);

            var (klog, rows) = Tool(TabKernelLog, "Bg1E1E1E");      // title, buttons, text, note
            klog.Relief.Add(rows[0], colour, 0, .14, solid: false);
            klog.Relief.Add(rows[1], colour, 0, .12, busy: Open(KlogTailSelect));
            klog.Relief.Add(rows[2], colour, 0, .045);
            klog.Relief.Add(rows[3], colour, 0, .12, solid: false);

            var log = PageDebug.Children.OfType<Control>().OrderBy(Grid.GetRow).ToList();   // transfer history, log, buttons
            var debug = NewStand(PageDebug, () => PageDebug.IsVisible);
            debug.Relief.Add(log[0], colour, 0, .12, busy: Open(FailedTransfersListBox));
            debug.Relief.Add(log[1], colour, 0, .045);
            debug.Relief.Add(log[2], colour, 0, .12, solid: false);
        }
    }
}
