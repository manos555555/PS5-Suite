using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Media;

namespace PS5Suite
{
    // The 3D look of the pages that keep their controls where they are: the
    // panels of a page (or of one of its tabs) are made solid and turned in
    // space while it is on screen.
    public partial class MainWindow
    {
        private sealed class Stand
        {
            public required Relief3D Relief;
            public required Func<bool> Showing;
            /// <summary>Backgrounds that would hide the console behind the panels.</summary>
            public readonly List<(Control Control, string Resource)> Backdrops = new();
            public bool Up;
            /// <summary>Width the page needs before the console may take a strip beside it.</summary>
            public double Room;
        }

        private readonly List<Stand> _stands = new();

        private bool AnyStandShowing => _stands.Any(s => s.Showing());

        private void BuildStands()
        {
            BuildFilesStand();
            BuildGamesStand();
            BuildStoreStands();
            BuildSystemStand();
            BuildMemoryStands();
            BuildFanStand();
            BuildRemoteStand();
            BuildTrophyStand();
            BuildMediaStands();
            BuildPowerStand();
            BuildToolStands();
        }

        // Puts the drawing layer behind what the host already holds.
        private Stand NewStand(Panel host, Func<bool> showing, Relief3D? relief = null)
        {
            if (relief == null)
            {
                relief = new Relief3D();
                if (host is Grid)
                {
                    Grid.SetRowSpan(relief, 99);
                    Grid.SetColumnSpan(relief, 99);
                }
                host.Children.Insert(0, relief);
            }
            relief.Attach(host);
            var stand = new Stand { Relief = relief, Showing = showing };
            _stands.Add(stand);
            return stand;
        }

        // The content of a tab as a panel that can carry the drawing layer.
        private static Panel TabHost(TabItem tab)
        {
            if (tab.Content is Grid grid) return grid;
            var content = (Control)tab.Content!;
            if (content is ScrollViewer scroll) return ScrollHost(scroll);
            tab.Content = null;
            var host = new Grid();
            host.Children.Add(content);
            tab.Content = host;
            return host;
        }

        // The same for the content of a page that scrolls.
        private static Panel ScrollHost(ScrollViewer scroll)
        {
            var inner = (Control)scroll.Content!;
            if (inner is Grid already) return already;
            scroll.Content = null;
            var wrapper = new Grid();
            wrapper.Children.Add(inner);
            scroll.Content = wrapper;
            return wrapper;
        }

        private Func<bool> OnTab(Control page, TabControl tabs, TabItem tab) =>
            () => page.IsVisible && ReferenceEquals(tabs.SelectedItem, tab);

        // True while one of these has a list or a menu dropped open over the page.
        private static Func<bool> Open(params Control[] controls) =>
            () => controls.Any(c => c.ContextMenu?.IsOpen == true || c is ComboBox { IsDropDownOpen: true });

        // Stands the panels up when their page comes on screen in the 3D look, and
        // lays them flat again for the classic look or when the page is left.
        private void PlaceStands(bool glass)
        {
            StorageBar.IsVisible = !_classicUi;
            CompactStorage(!_classicUi && _isMobileLayout);

            var changed = new List<(Control Control, string Resource)>();
            foreach (var stand in _stands)
            {
                bool up = glass && stand.Showing();
                if (up == stand.Up) continue;
                stand.Up = up;
                if (up) stand.Relief.Enter();
                else stand.Relief.Leave();
                changed.AddRange(stand.Backdrops);
            }
            foreach (var (control, resource) in changed.DistinctBy(c => c.Control))
            {
                AvaloniaProperty background = control is Panel ? Panel.BackgroundProperty : TemplatedControl.BackgroundProperty;
                if (_stands.Any(s => s.Up && s.Backdrops.Any(b => b.Control == control))) control.SetValue(background, null);
                else control.Bind(background, control.GetResourceObservable(resource));
            }
        }
    }
}
