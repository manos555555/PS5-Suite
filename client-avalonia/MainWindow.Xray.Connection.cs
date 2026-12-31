using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;

namespace PS5Suite
{
    // Page 1 of the 3D look. It owns no controls: the connection card, the payload
    // settings, the title and the Ko-fi button move here from the sidebar and go
    // back for the classic look, so every handler and setting stays as it was.
    public partial class MainWindow
    {
        private readonly List<(Control Control, Panel Home, int Index, Thickness Margin)> _borrowed = new();
        private bool _payloadWasOpen;

        private void PlaceConnectionControls(bool onStage)
        {
            if (onStage == _borrowed.Count > 0) return;
            if (onStage)
            {
                if (_connectSlot == null) BuildConnectionStage();
                _payloadWasOpen = SidePayload.IsExpanded;
                SidePayload.IsExpanded = true;
                Borrow(SideConnect, _connectSlot!);
                Borrow(SidePayload, _payloadSlot!);
                Borrow(SideLogo, _aboutSlot!);
                Borrow(BuyMeCoffeeButton, _aboutSlot!);
            }
            else
            {
                HideConnectionPage();
                foreach (var (control, home, index, margin) in _borrowed.OrderBy(b => b.Index))
                {
                    ((Panel)control.Parent!).Children.Remove(control);
                    control.Margin = margin;
                    home.Children.Insert(System.Math.Min(index, home.Children.Count), control);
                }
                _borrowed.Clear();
                SidePayload.IsExpanded = _payloadWasOpen;
            }
        }

        private StackPanel? _connectSlot, _payloadSlot, _aboutSlot;

        private void Borrow(Control control, StackPanel slot)
        {
            var home = (Panel)control.Parent!;
            _borrowed.Add((control, home, home.Children.IndexOf(control), control.Margin));
            home.Children.Remove(control);
            control.Margin = new Thickness(0, 2);
            slot.Children.Add(control);
        }

        private void BuildConnectionStage()
        {
            Control Scaled(StackPanel slot) => new LayoutTransformControl { LayoutTransform = new ScaleTransform(1.18, 1.18), Child = slot };
            _connectSlot = new StackPanel();
            _payloadSlot = new StackPanel();
            _aboutSlot = new StackPanel();
            ConnectionStage.Add(Scaled(_connectSlot), 0, Color.Parse("#4FC3FF"));
            ConnectionStage.Add(Scaled(_aboutSlot), 0, Color.Parse("#FF7A77"));
            ConnectionStage.Add(Scaled(_payloadSlot), 1, Color.Parse("#B48CFF"));
        }

        private void ShowConnectionPage()
        {
            if (_classicUi) return;
            CloseMobileDrawer();
            HideXrayHome();
            foreach (var page in new Control[] { PageFiles, PageGames, PageMedia, PageSystem, PageTools, PageDebug })
                page.IsVisible = false;
            StopHwAutoRefresh();
            PageConnection.IsVisible = true;
            ConnectionStage.Live = _protocol.IsConnected;
            _xrayShownPart = "conn";
            UpdateXrayHeader();
            ApplyXrayLayout();
            XrayConsole.LookAt("conn");
            ConnectionStage.Enter();
            Remeasure(PageConnection);
        }

        private void HideConnectionPage()
        {
            if (!PageConnection.IsVisible) return;
            PageConnection.IsVisible = false;
            ConnectionStage.Leave();
        }
    }
}