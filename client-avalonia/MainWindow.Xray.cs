using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Layout;
using Avalonia.LogicalTree;
using Avalonia.Media;
using Avalonia.Threading;
using Avalonia.VisualTree;

namespace PS5Suite
{
    // The 3D look: the console is the home screen and its parts open the same
    // pages the classic sidebar does. No feature lives here, only the way to it.
    public partial class MainWindow
    {
        private bool _classicUi;
        private DispatcherTimer? _xrayFeed;
        private bool _xrayFeedBusy;
        private bool _xrayAskedForGames;
        private List<XrayEntry>? _xrayIndex;
        private bool _xrayWide;
        private string? _xrayShownPart;
        private DispatcherTimer? _xrayUnfold;

        private sealed record XrayRoute(string Label, RadioButton Page, TabItem? Tab = null, Control? Anchor = null);
        // A null route means the control lives in the connection drawer.
        private sealed record XrayEntry(string Label, string Where, XrayRoute? Route, Control Target, string Words)
        {
            public override string ToString() => $"{Label}   ·   {Where}";
        }

        private bool DrawerMode => _isMobileLayout || !_classicUi;

        private Dictionary<string, XrayRoute[]> XrayRoutes => new()
        {
            ["files"] = new[] { new XrayRoute(Loc.T("File Transfer"), NavFiles) },
            ["games"] = new[] { new XrayRoute(Loc.T("Games"), NavGames, TabGames) },
            ["pkg"] = new[] { new XrayRoute(Loc.T("Install PKG"), NavTools, TabPkg), new XrayRoute(Loc.T("Prospero Store"), NavGames, TabProspero) },
            ["sys"] = new[] { new XrayRoute(Loc.T("System Info"), NavSystem) },
            ["mem"] = new[] { new XrayRoute(Loc.T("Memory"), NavTools, TabMemory), new XrayRoute(Loc.T("Apps"), NavTools, TabApps) },
            ["fan"] = new[] { new XrayRoute(Loc.T("Fan Control"), NavTools, TabFan) },
            ["net"] = new[] { new XrayRoute(Loc.T("Remote Play"), NavGames, TabRemotePlay), new XrayRoute(Loc.T("Network"), NavSystem, Anchor: SysNetGrid) },
            ["cup"] = new[] { new XrayRoute(Loc.T("Trophies"), NavGames, TabTrophies) },
            ["save"] = new[] { new XrayRoute(Loc.T("Saves"), NavMedia, TabSaves), new XrayRoute(Loc.T("Screenshots"), NavMedia, TabScreenshots) },
            ["power"] = new[] { new XrayRoute(Loc.T("Power & Devices"), NavTools, TabPower) },
            ["tools"] = new[]
            {
                new XrayRoute(Loc.T("Shell"), NavTools, TabShell), new XrayRoute(Loc.T("Search"), NavTools, TabSearch),
                new XrayRoute(Loc.T("Kernel Log"), NavTools, TabKernelLog), new XrayRoute(Loc.T("Debug Log"), NavDebug),
            },
        };

        private void InitXray()
        {
            XrayConsole.PartSelected += OpenXrayPart;
            DragDrop.SetAllowDrop(XrayConsole, true);
            XrayConsole.AddHandler(DragDrop.DragOverEvent, LocalFilesListBox_DragOver);
            XrayConsole.AddHandler(DragDrop.DropEvent, (object? s, DragEventArgs e) =>
            {
                LocalFilesListBox_Drop(s, e);
                OpenXrayPart("files", null);
            });

            foreach (var part in XrayView.Parts)
            {
                var button = new Button
                {
                    Classes = { "part" },
                    Margin = new Thickness(3),
                    Padding = new Thickness(10, 7),
                    FontSize = 12,
                    BorderThickness = new Thickness(1),
                    BorderBrush = new SolidColorBrush(part.Colour),
                };
                var id = part.Id;
                button.Bind(ContentControl.ContentProperty, Loc.Watch(part.Name).ToBinding());
                button.Click += (_, _) => OpenXrayPart(id, null);
                XrayPartButtons.Children.Add(button);
            }

            foreach (var tabs in new[] { GamesTabControl, MediaTabControl, ToolsTabControl })
                tabs.SelectionChanged += (_, e) =>
                {
                    if (!ReferenceEquals(e.Source, tabs) || XrayHome.IsVisible) return;
                    UpdateXrayHeader();
                    Remeasure(tabs);
                };

            // Panels of the pages cast a shadow in the 3D look (the style only applies there).
            BuildStands();
            foreach (var card in PageHost.GetLogicalDescendants().OfType<Border>())
                if (card.CornerRadius.TopLeft > 0) card.Classes.Add("card");
            ContentArea.SizeChanged += (_, _) => ApplyXrayLayout();
            PageConnection.SizeChanged += (_, e) => ConnectionStage.MinHeight = e.NewSize.Height;
            XrayPartButtons.SizeChanged += (_, _) => ApplyXrayLayout();

            _xrayFeed = new DispatcherTimer { Interval = TimeSpan.FromSeconds(3) };
            _xrayFeed.Tick += (_, _) => FeedXray();
            ApplyUiStyle();
        }

        // ---------------- look ----------------

        private void ApplyUiStyle()
        {
            if (Application.Current is { } app)
                app.RequestedThemeVariant = _classicUi ? Avalonia.Styling.ThemeVariant.Dark : SuiteTheme.Xray;
            Classes.Set("xray", !_classicUi);
            XrayHeader.IsVisible = !_classicUi;
            XraySearchPanel.IsVisible = false;
            Use3DButton.IsVisible = _classicUi;
            PlaceConnectionControls(!_classicUi);
            ApplyShellLayout();
            if (_classicUi)
            {
                HideXrayHome();
                NavButton_Click(CheckedNavButton(), new RoutedEventArgs());
            }
            else ShowXrayHome();
        }

        // Sidebar: a fixed column in the classic desktop layout, otherwise a drawer.
        private void ApplyShellLayout()
        {
            CloseMobileDrawer();
            SidebarPane.IsVisible = !DrawerMode;
            RootLayoutGrid.ColumnDefinitions[0].Width = DrawerMode ? new GridLength(0) : new GridLength(220);
            MobileTopBar.IsVisible = _isMobileLayout && _classicUi;
            XrayPartButtons.IsVisible = _isMobileLayout;
            ApplyXrayLayout();
        }

        private RadioButton CheckedNavButton() =>
            new[] { NavFiles, NavGames, NavMedia, NavSystem, NavTools, NavDebug }.FirstOrDefault(n => n.IsChecked == true) ?? NavFiles;

        private void ClassicLookButton_Click(object? sender, RoutedEventArgs e) => SetClassicUi(true);
        private void Use3DButton_Click(object? sender, RoutedEventArgs e) => SetClassicUi(false);

        private void SetClassicUi(bool classic)
        {
            _classicUi = classic;
            SaveSettings();
            ApplyUiStyle();
        }

        // ---------------- navigation ----------------

        private void ShowXrayHome()
        {
            foreach (var page in new Control[] { PageFiles, PageGames, PageMedia, PageSystem, PageTools, PageDebug })
                page.IsVisible = false;
            HideConnectionPage();
            StopHwAutoRefresh();
            XraySearchPanel.IsVisible = false;
            XrayHome.IsVisible = true;
            _xrayShownPart = null;
            ApplyXrayLayout();
            XrayConsole.LookHome();
            XrayConsole.Start();
            _xrayFeed?.Start();
            FeedXray();
            UpdateXrayHeader();
        }

        // Where the console and the page panel go. The classic look has neither.
        private void ApplyXrayLayout()
        {
            bool home = XrayHome.IsVisible, glass = !_classicUi && !home;
            XrayConsole.IsVisible = !_classicUi;
            PageHost.IsVisible = !home;
            XrayWideButton.IsVisible = glass;
            ContentArea.Margin = new Thickness(_classicUi ? (_isMobileLayout ? 4 : 15) : 0);
            XrayConsole.BottomCover = home && XrayPartButtons.IsVisible ? XrayPartButtons.Bounds.Height : 0;

            PlaceStands(glass);
            // the memory dump gives up some height to the results on a short window
            MemDumpText.Height = glass && ContentArea.Bounds.Height is > 0 and < 760 ? 100 : 150;
            if (!glass)
            {
                XrayConsole.Frame = null;
                PageHost.Margin = default;
                PageHost.Padding = default;
                PageHost.Background = null;
                PageHost.BorderBrush = null;
                PageHost.BorderThickness = default;
                PageHost.CornerRadius = default;
                PageHost.BoxShadow = default;
                PageHost.RenderTransform = null;
                PageHost.Opacity = 1;
                return;
            }

            double width = ContentArea.Bounds.Width, height = ContentArea.Bounds.Height;
            if (width <= 0 || height <= 0) return;
            bool beside = width >= 980;
            Classes.Set("compact", _isMobileLayout);
            // A phone or a small window has no room to spare on the lists: there
            // the console stays behind the page only, without a strip of its own.
            double side = Math.Clamp(width * .27, 260, 440);
            bool full = AnyStandShowing && (width < 1200 || width - side < _stands.Where(s => s.Showing()).Max(s => s.Room));
            double strip = _xrayWide || full ? 0 : beside ? side : Math.Clamp(height * (_isMobileLayout ? .14 : .2), 90, _isMobileLayout ? 130 : 190);
            bool tight = _isMobileLayout || (AnyStandShowing && height < 760);
            double gap = tight ? 4 : 12;
            PageHost.Margin = beside ? new Thickness(Math.Max(strip, gap), gap, gap, gap) : new Thickness(gap, Math.Max(strip, gap), gap, gap);
            PageHost.Padding = new Thickness(tight ? 5 : 12);
            // Slabs that stand on their own need no panel behind them.
            bool open = PageConnection.IsVisible || AnyStandShowing;
            PageHost.BorderThickness = new Thickness(open ? 0 : 1);
            PageHost.CornerRadius = new CornerRadius(18);
            PageHost.Background = open ? null : new SolidColorBrush(Color.Parse("#C4081024"));

            var colour = XrayView.Parts.FirstOrDefault(p => p.Id == _xrayShownPart)?.Colour ?? Color.Parse("#6EB4FF");
            PageHost.BorderBrush = new SolidColorBrush(colour, .8);
            PageHost.BoxShadow = open ? default : new BoxShadows(
                new BoxShadow { Blur = 40, Color = new Color(110, colour.R, colour.G, colour.B) },
                new[] { new BoxShadow { OffsetY = 18, Blur = 50, Color = Color.Parse("#C0000000") } });

            XrayConsole.Frame = strip < 80 ? null : beside ? new Rect(0, 0, strip, height) : new Rect(0, 0, width, strip);
        }

        // The panel swings in from its hinge, like a page of the console opening.
        private void UnfoldPanel()
        {
            _xrayUnfold?.Stop();
            var started = DateTime.UtcNow;
            bool beside = ContentArea.Bounds.Width >= 980;
            PageHost.RenderTransformOrigin = beside ? new RelativePoint(0, .5, RelativeUnit.Relative) : new RelativePoint(.5, 0, RelativeUnit.Relative);
            void Frame()
            {
                double k = Math.Clamp((DateTime.UtcNow - started).TotalMilliseconds / 420, 0, 1);
                double left = Math.Pow(1 - k, 3);
                PageHost.Opacity = Math.Min(1, k * 2.2);
                PageHost.RenderTransform = k >= 1 ? null
                    : new Rotate3DTransform(beside ? 0 : -42 * left, beside ? 48 * left : 0, 0, 0, 0, 0, 1400);
                if (k >= 1) _xrayUnfold?.Stop();
            }
            _xrayUnfold = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(16) };
            _xrayUnfold.Tick += (_, _) => Frame();
            Frame();
            _xrayUnfold.Start();
        }

        private void XrayWideButton_Click(object? sender, RoutedEventArgs e)
        {
            _xrayWide = !_xrayWide;
            ApplyXrayLayout();
        }

        private void HideXrayHome()
        {
            XrayHome.IsVisible = false;
            XraySearchPanel.IsVisible = false;
            if (_classicUi)
            {
                XrayConsole.Stop();
                _xrayFeed?.Stop();
            }
            else
            {
                XrayConsole.Start();
                _xrayFeed?.Start();
            }
            ApplyXrayLayout();
        }

        private void XrayHomeButton_Click(object? sender, RoutedEventArgs e)
        {
            CloseMobileDrawer();
            ShowXrayHome();
        }

        private void XrayConnectionButton_Click(object? sender, RoutedEventArgs e) => ShowConnectionPage();

        private void OpenXrayPart(string part, XrayView.Tower? tower)
        {
            if (part == "conn")
            {
                ShowConnectionPage();
                return;
            }
            GoXray(XrayRoutes[part][0]);
            if (tower == null) return;
            var game = (MountedGamesListBox.ItemsSource as IEnumerable<PS5MountedGame>)?.FirstOrDefault(g => g.TitleId == tower.TitleId);
            if (game == null) return;
            MountedGamesListBox.SelectedItem = game;
            Dispatcher.UIThread.Post(() => MountedGamesListBox.ScrollIntoView(game), DispatcherPriority.Background);
        }

        private void GoXray(XrayRoute route)
        {
            route.Page.IsChecked = true;
            NavButton_Click(route.Page, new RoutedEventArgs());
            if (route.Tab != null)
            {
                var tabs = route.Page == NavGames ? GamesTabControl : route.Page == NavMedia ? MediaTabControl : ToolsTabControl;
                tabs.SelectedItem = route.Tab;
            }
            if (route.Anchor is { } anchor)
                Dispatcher.UIThread.Post(() => anchor.BringIntoView(), DispatcherPriority.Background);
            UpdateXrayHeader();
        }

        // Avalonia can keep an old arrangement (clipped tab titles) for a page that
        // was hidden while the console was on screen: lay it out again once shown.
        private static void Remeasure(Control shown) => Dispatcher.UIThread.Post(() =>
        {
            foreach (var control in shown.GetVisualDescendants().OfType<Layoutable>())
                control.InvalidateMeasure();
        }, DispatcherPriority.Loaded);

        // Title and shortcuts of the part that owns what is on screen.
        private void UpdateXrayHeader()
        {
            if (_classicUi) return;
            XrayChips.Children.Clear();
            if (PageConnection.IsVisible)
            {
                XrayTitle.Text = Loc.T(XrayView.Parts.First(p => p.Id == "conn").Name);
                return;
            }
            if (XrayHome.IsVisible)
            {
                XrayTitle.Text = "PS5 Suite";
                return;
            }
            var page = CheckedNavButton();
            var tabs = page == NavGames ? GamesTabControl : page == NavMedia ? MediaTabControl : page == NavTools ? ToolsTabControl : null;
            var tab = tabs?.SelectedItem as TabItem;
            var owner = XrayRoutes.FirstOrDefault(p => p.Value.Any(r => r.Page == page && r.Tab == tab));
            if (owner.Value == null) return;

            XrayTitle.Text = Loc.T(XrayView.Parts.First(p => p.Id == owner.Key).Name);
            bool changed = _xrayShownPart != owner.Key;
            _xrayShownPart = owner.Key;
            ApplyXrayLayout();
            XrayConsole.LookAt(owner.Key);
            // A page with its own depth is not swung in as one flat panel.
            if (changed && !AnyStandShowing) UnfoldPanel();
            else if (AnyStandShowing)
            {
                _xrayUnfold?.Stop();
                PageHost.RenderTransform = null;
                PageHost.Opacity = 1;
            }
            if (owner.Value.Length < 2) return;
            foreach (var route in owner.Value)
            {
                var chip = new Button
                {
                    Content = route.Label,
                    Margin = new Thickness(2),
                    Padding = new Thickness(10, 4),
                    FontSize = 12,
                    Opacity = route.Page == page && route.Tab == tab ? 1 : .6,
                };
                chip.Click += (_, _) => GoXray(route);
                XrayChips.Children.Add(chip);
            }
        }

        // ---------------- live picture ----------------

        private async void FeedXray()
        {
            if (_classicUi) return;
            ConnectionStage.Live = _protocol.IsConnected;
            XrayConsole.Transferring = ProgressPanel.IsVisible;
            XrayConsole.Towers = _allGames
                .Select(g => new XrayView.Tower(g.TitleId, g.Name, g.Size / 1e9))
                .ToList();

            if (!_protocol.IsConnected)
            {
                XrayConsole.Temperature = null;
                _xrayAskedForGames = false;
                return;
            }
            // Never compete with a transfer for the command connection.
            if (_xrayFeedBusy || _activeTaskCount > 0 || ProgressPanel.IsVisible) return;
            _xrayFeedBusy = true;
            try
            {
                if (_allGames.Count == 0 && !_xrayAskedForGames)
                {
                    _xrayAskedForGames = true;
                    await RefreshGameListAsync();
                }
                XrayConsole.Temperature = (await _protocol.GetTemperatureInfoAsync())?.SocTemp;
            }
            catch (Exception ex) { Log($"⚠️ Console view: {ex.Message}"); }
            finally { _xrayFeedBusy = false; }
        }

        // ---------------- search and index ----------------

        private static string Plain(string text) => string.Concat(text.Normalize(NormalizationForm.FormD)
            .Where(c => CharUnicodeInfo.GetUnicodeCategory(c) != UnicodeCategory.NonSpacingMark)).ToLowerInvariant();

        // Read from the live controls, so a new button is searchable by itself.
        private List<XrayEntry> XrayIndex()
        {
            if (_xrayIndex != null) return _xrayIndex;
            var entries = new List<XrayEntry>();
            var routes = XrayRoutes.SelectMany(p => p.Value.Select(r => (Part: Loc.T(XrayView.Parts.First(x => x.Id == p.Key).Name), Route: r)))
                .Where(o => o.Route.Anchor == null).ToList();
            var pages = new (RadioButton Nav, Control Page)[]
            {
                (NavFiles, PageFiles), (NavGames, PageGames), (NavMedia, PageMedia),
                (NavSystem, PageSystem), (NavTools, PageTools), (NavDebug, PageDebug),
            };

            foreach (var (nav, page) in pages)
                Walk(page, tab =>
                {
                    var found = routes.FirstOrDefault(o => o.Route.Page == nav && o.Route.Tab == tab);
                    if (found.Route == null) return null;
                    return (found.Part == found.Route.Label ? found.Part : $"{found.Part} › {found.Route.Label}", found.Route);
                }, null);
            Walk(PageConnection, _ => ("Connection", null), null);
            Walk(SidebarPane, _ => ("Connection", null), null);

            void Walk(Control control, Func<TabItem?, (string Where, XrayRoute? Route)?> locate, TabItem? tab)
            {
                // The drawer's page buttons and the look switch are not features.
                if (control is RadioButton || control == Use3DButton) return;
                if (control is TabItem item) tab = item;
                if (locate(tab) is { } place)
                {
                    var tip = ToolTip.GetTip(control) as string;
                    void Add(string? label, Control target, string? extra = null)
                    {
                        if (string.IsNullOrWhiteSpace(label) || !label.Any(char.IsLetter)) return;
                        entries.Add(new XrayEntry(label.Trim(), place.Where, place.Route, target,
                            Plain($"{label} {place.Where} {extra}")));
                    }
                    switch (control)
                    {
                        case TabItem t: Add(t.Header as string, t); break;
                        case CheckBox c: Add(c.Content as string, c, tip); break;
                        case Button b: Add(b.Content as string ?? tip, b, tip); break;
                        case Expander x: Add(x.Header as string, x); break;
                        case TextBox box: Add(box.PlaceholderText, box, tip); break;
                        case TextBlock block when block.FontWeight >= FontWeight.SemiBold: Add(block.Text, block, tip); break;
                    }
                    if (control.ContextMenu is { } menu)
                        foreach (var option in menu.Items.OfType<MenuItem>())
                        {
                            Add(Loc.T("{0} (right-click)", option.Header), control);
                            foreach (var sub in option.Items.OfType<MenuItem>())
                                Add(Loc.T("{0} (right-click)", sub.Header), control);
                        }
                }
                foreach (var child in control.GetLogicalChildren().OfType<Control>())
                    Walk(child, locate, tab);
            }

            return _xrayIndex = entries.DistinctBy(e => (e.Label, e.Where)).ToList();
        }

        private void XraySearchBox_TextChanged(object? sender, TextChangedEventArgs e)
        {
            var words = Plain(XraySearchBox.Text?.Trim() ?? "");
            if (words.Length < 2)
            {
                XraySearchPanel.IsVisible = false;
                return;
            }
            XrayResults.ItemsSource = XrayIndex().Where(x => x.Words.Contains(words))
                .OrderByDescending(x => Plain(x.Label).Contains(words)).Take(40).ToList();
            XraySearchPanel.IsVisible = true;
        }

        private void XraySearchBox_KeyDown(object? sender, KeyEventArgs e)
        {
            if (e.Key == Key.Escape) XraySearchBox.Text = "";
            else if (e.Key == Key.Enter && XrayResults.ItemsSource is IEnumerable<XrayEntry> found && found.FirstOrDefault() is { } first)
                OpenXrayEntry(first);
        }

        private void XrayIndexButton_Click(object? sender, RoutedEventArgs e)
        {
            if (XraySearchPanel.IsVisible)
            {
                XraySearchPanel.IsVisible = false;
                return;
            }
            XrayResults.ItemsSource = XrayIndex().OrderBy(x => x.Where).ToList();
            XraySearchPanel.IsVisible = true;
        }

        private void XrayResults_Tapped(object? sender, TappedEventArgs e)
        {
            if (XrayResults.SelectedItem is XrayEntry entry) OpenXrayEntry(entry);
        }

        private void OpenXrayEntry(XrayEntry entry)
        {
            XraySearchBox.Text = "";
            XraySearchPanel.IsVisible = false;
            if (entry.Route != null) GoXray(entry.Route);
            else ShowConnectionPage();
            foreach (var folded in entry.Target.GetLogicalAncestors().OfType<Expander>())
                folded.IsExpanded = true;
            Dispatcher.UIThread.Post(() =>
            {
                entry.Target.BringIntoView();
                Flash(entry.Target);
            }, DispatcherPriority.Background);
        }

        // A short golden glow around what was searched for.
        private static void Flash(Control target)
        {
            var before = target.Effect;
            target.Effect = new DropShadowEffect { Color = Color.Parse("#FFD25A"), BlurRadius = 18, OffsetX = 0, OffsetY = 0, Opacity = 1 };
            DispatcherTimer.RunOnce(() => target.Effect = before, TimeSpan.FromSeconds(2.5));
        }
    }
}
