// "Play together" on the Remote Play page: hosting friends, or joining one.

using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Input.Platform;
using Avalonia.Interactivity;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Threading;

namespace PS5Suite
{
    public partial class MainWindow
    {
        private PlayHost? _playHost;
        private bool _playBusy;

        private static string PlayStoreFile => OperatingSystem.IsAndroid()
            ? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "PS5Suite", "ps5suite_play.json")
            : "ps5suite_play.json";

        private sealed class PlayStore
        {
            public string? Code { get; set; }   // ours, to give to friends
            public string? Name { get; set; }   // how a host sees us
            // the PS5's own two, kept so they are at hand away from home
            public string? Ps5Own { get; set; }
            public string? Ps5Friend { get; set; }
        }

        private PlayStore _playStore = new();

        private void PlayInit()
        {
            try
            {
                if (File.Exists(PlayStoreFile))
                    _playStore = JsonSerializer.Deserialize<PlayStore>(File.ReadAllText(PlayStoreFile)) ?? new();
            }
            catch (Exception ex) { App.LogToFile($"[play] settings: {ex.Message}"); }
            // the picture comes from the engine's own window, which a phone has not
            PlayHostPanel.IsVisible = !OperatingSystem.IsAndroid();
            PlayPs5Panel.IsVisible = PlayConsole.Available;     // the PS5 as host: any device
            if (Play.Parse(_playStore.Code) == null) _playStore.Code = Play.NewCode();
            PlayCodeBox.Text = Play.Show(_playStore.Code!);
            PlayNameBox.Text = _playStore.Name ?? "";
            PlayPs5ShowCodes();
        }

        private void PlayPs5ShowCodes()
        {
            if (Play.Parse(_playStore.Ps5Own) is not { } own || Play.Parse(_playStore.Ps5Friend) is not { } friend) return;
            PlayPs5OwnBox.Text = Play.Show(own);
            PlayPs5FriendBox.Text = Play.Show(friend);
            PlayPs5Codes.IsVisible = true;
        }

        private void PlaySave()
        {
            try
            {
                var dir = Path.GetDirectoryName(PlayStoreFile);
                if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
                File.WriteAllText(PlayStoreFile, JsonSerializer.Serialize(_playStore));
            }
            catch (Exception ex) { App.LogToFile($"[play] settings: {ex.Message}"); }
        }

        private void PlaySet(string s) => Dispatcher.UIThread.Post(() =>
        {
            PlayStatusText.Text = s;
            Log($"🎮 {s}");
        });

        private async void PlayCopy_Click(object? sender, RoutedEventArgs e)
        {
            try
            {
                var clipboard = TopLevel.GetTopLevel(this)?.Clipboard;
                if (clipboard == null) return;
                await clipboard.SetTextAsync(PlayCodeBox.Text ?? "");
                PlaySet(Loc.T("Play code copied"));
            }
            catch (Exception ex) { PlaySet($"❌ {ex.Message}"); }
        }

        private void PlayNewCode_Click(object? sender, RoutedEventArgs e)
        {
            _playStore.Code = Play.NewCode();
            PlaySave();
            PlayCodeBox.Text = Play.Show(_playStore.Code);
        }

        private void PlayPs_Changed(object? sender, RoutedEventArgs e)
        {
            if (_playHost != null) _playHost.AllowPsButton = PlayPsBox.IsChecked == true;
        }

        private async void PlayStart_Click(object? sender, RoutedEventArgs e)
        {
            if (_playBusy) return;
            _playBusy = true;
            PlayStartButton.IsEnabled = false;
            try
            {
                if (_playHost != null) PlayStop();
                else await PlayStartAsync();
            }
            catch (Exception ex) { PlaySet($"❌ {ex.Message}"); }
            finally
            {
                _playBusy = false;
                PlayStartButton.IsEnabled = true;
            }
        }

        private async Task PlayStartAsync()
        {
            if (!_protocol.IsConnected) { PlaySet(Loc.T("Connect to the console first.")); return; }
            if (_protocol.SingleLink) { PlaySet(Loc.T("This remote connection carries only one channel. Play together needs a direct connection to the console.")); return; }
            if (_rpRegistration == null) { PlaySet(Loc.T("Not paired — press Remote Play first")); return; }
            if (!ChiakiStreamSession.EngineAvailable) { PlaySet(Loc.T("Streaming engine (ps5chiaki) missing next to PS5Suite")); return; }

            string ip = _ps5IpAddress;
            int port = _ps5Port;
            var (why, users) = await Task.Run(() =>
            {
                using var pads = new PlayPads(ip, port);
                var no = pads.Check();
                return (no, no == null ? pads.Users() : 0);
            });
            if (why != null) { PlaySet(Loc.T("The console cannot add controllers: {0}. Send the newest payload.", why)); return; }

            ChiakiStreamSession.HostProfile = PlayQualityBox.SelectedIndex switch
            {
                0 => (960u, 540u, 30u, 1500u),
                2 => (1280u, 720u, 60u, 6000u),
                _ => (1280u, 720u, 30u, 4000u)
            };
            var host = new PlayHost(ip, port, _playStore.Code!) { AllowPsButton = PlayPsBox.IsChecked == true };
            host.Status += PlaySet;
            host.Changed += () => Dispatcher.UIThread.Post(PlayShowFriends);
            _playHost = host;
            PlaySave();
            host.Start();
            host.Talk.Changed += () => host.Talk.Paint(PlayMicButton);
            host.Talk.Paint(PlayMicButton);
            PlayMicButton.IsVisible = PlayMic.Supported;
            PlayStartButton.Content = Loc.T("⏹ Stop");
            PlayNewCodeButton.IsEnabled = false;
            PlayQualityBox.IsEnabled = false;
            PlaySet(users >= 4 && ChiakiStreamSession.ActiveVideo == null
                ? Loc.T("Four users are signed in to the console, so Remote Play may not get in. If the picture does not open, sign one of them out.")
                : Loc.T("Waiting for friends — give them the play code."));

            // a stream that was opened at full quality is too big to pass on
            if (_rpWindow != null)
            {
                _rpWindow.Close();
                await Task.Delay(2500);   // the console lets go of the old one
            }
            PlayOpenPicture(host, 4);
        }

        // The console needs a few seconds to let go of the last stream and says
        // "in use" until it has, so an early end is tried again.
        private void PlayOpenPicture(PlayHost host, int tries)
        {
            if (_playHost != host || _rpRegistration == null) return;
            // the last try keeps its window, to show why the console refused
            Action<object, string>? again = tries <= 1 ? null : (view, reason) => Dispatcher.UIThread.Post(async () =>
            {
                App.LogToFile($"[play] no picture ({reason}), trying again");
                (view as Window)?.Close();
                await Task.Delay(3000);
                if (_rpWindow == null) PlayOpenPicture(host, tries - 1);
            });
            OpenRemotePlayView(_rpRegistration, earlyQuit: again);
        }

        private void PlayStop()
        {
            var host = _playHost;
            _playHost = null;
            PlayMicButton.IsVisible = false;
            host?.Dispose();
            ChiakiStreamSession.HostProfile = null;
            PlayStartButton.Content = Loc.T("▶ Start");
            PlayNewCodeButton.IsEnabled = true;
            PlayQualityBox.IsEnabled = true;
            PlayShowFriends();
            PlaySet(Loc.T("Play together stopped"));
        }

        private async void PlayMic_Click(object? sender, RoutedEventArgs e)
        {
            if (_playHost == null) return;
            try { await _playHost.Talk.PressAsync(PlaySet); }
            catch (Exception ex) { PlaySet($"❌ {ex.Message}"); }
        }

        // ---------------- the PS5 as host ----------------

        private bool _ps5Busy;

        // sending and stopping go straight to the console, so only at home
        private bool PlayPs5Reachable()
        {
            if (!_protocol.IsConnected) { PlaySet(Loc.T("Connect to the console first.")); return false; }
            if (_protocol.SingleLink || _ps5IpAddress.StartsWith("127.", StringComparison.Ordinal))
            {
                PlaySet(Loc.T("This works only on the same network as the console."));
                return false;
            }
            return true;
        }

        private async void PlayPs5Start_Click(object? sender, RoutedEventArgs e)
        {
            if (_ps5Busy || !PlayPs5Reachable()) return;
            _ps5Busy = true;
            PlayPs5StartButton.IsEnabled = false;
            try { await PlayPs5StartAsync(_ps5IpAddress, _ps5Port); }
            catch (Exception ex) { PlaySet($"❌ {ex.Message}"); }
            finally
            {
                _ps5Busy = false;
                PlayPs5StartButton.IsEnabled = true;
            }
        }

        private async Task PlayPs5StartAsync(string ip, int port)
        {
            // only one of the two can have the console's Remote Play
            if (_playHost != null) PlayStop();
            PlaySet(Loc.T("Starting on the PS5…"));
            if (await PlayConsole.AskAsync(ip, "status") == null)
            {
                if (!await PlayConsole.PairedAsync(ip, port)) { PlaySet(Loc.T("Not paired — press Remote Play first")); return; }
                _rpWindow?.Close();
                await PlayConsole.SendAsync(ip);
                string? state = null;
                for (int i = 0; i < 10 && state == null; i++)
                {
                    await Task.Delay(1500);
                    state = await PlayConsole.AskAsync(ip, "status");
                }
                if (state == null) { PlaySet(Loc.T("It did not start. Is the ELF loader running on the PS5?")); return; }
            }
            if (await PlayConsole.CodesAsync(ip, port) is not { } codes) { PlaySet(Loc.T("It did not start. Is the ELF loader running on the PS5?")); return; }
            (_playStore.Ps5Own, _playStore.Ps5Friend) = codes;
            PlaySave();
            PlayPs5ShowCodes();
            PlaySet(Loc.T("The PS5 is hosting — join with a code."));
        }

        private async void PlayPs5Stop_Click(object? sender, RoutedEventArgs e)
        {
            if (_ps5Busy || !PlayPs5Reachable()) return;
            try
            {
                var answer = await PlayConsole.AskAsync(_ps5IpAddress, "stop");
                PlaySet(answer != null ? Loc.T("Stopped on the PS5.") : Loc.T("It was not running."));
            }
            catch (Exception ex) { PlaySet($"❌ {ex.Message}"); }
        }

        private void PlayPs5Join_Click(object? sender, RoutedEventArgs e)
        {
            PlayJoinBox.Text = PlayPs5OwnBox.Text;
            PlayJoin_Click(sender, e);
        }

        private async void PlayPs5Copy_Click(object? sender, RoutedEventArgs e)
        {
            try
            {
                var clipboard = TopLevel.GetTopLevel(this)?.Clipboard;
                if (clipboard == null) return;
                await clipboard.SetTextAsync(PlayPs5FriendBox.Text ?? "");
                PlaySet(Loc.T("Play code copied"));
            }
            catch (Exception ex) { PlaySet($"❌ {ex.Message}"); }
        }

        private void PlayShowFriends()
        {
            PlayFriendsPanel.Children.Clear();
            var host = _playHost;
            if (host == null) return;
            foreach (var who in host.Friends)
            {
                var row = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 10 };
                row.Children.Add(new TextBlock
                {
                    Text = who.Player > 0 ? $"🎮 {who.Name} — {Loc.T("player {0}", who.Player)}"
                                          : $"⏳ {who.Name}",
                    VerticalAlignment = VerticalAlignment.Center,
                    FontSize = 13
                });
                var id = who.Id;
                var remove = new Button { Content = Loc.T("✖ Remove"), Padding = new Avalonia.Thickness(8, 3), Background = new SolidColorBrush(Color.Parse("#6E2626")) };
                remove.Click += (_, _) => host.Remove(id);
                row.Children.Add(remove);
                PlayFriendsPanel.Children.Add(row);
            }
        }

        private void PlayJoin_Click(object? sender, RoutedEventArgs e)
        {
            var code = Play.Parse(PlayJoinBox.Text);
            if (code == null) { PlaySet(Loc.T("The play code is 12 characters, like XXXX-XXXX-XXXX.")); return; }
            var name = (PlayNameBox.Text ?? "").Trim();
            _playStore.Name = name;
            PlaySave();
            if (!ChiakiStreamSession.EngineAvailable) { PlaySet(Loc.T("Streaming engine (ps5chiaki) missing next to PS5Suite")); return; }
            var guest = new PlayGuest(code, name.Length > 0 ? name : Loc.T("Friend"));
            if (OperatingSystem.IsAndroid())
                _ = OverlayDialogs.ShowAsync(new RemoteControllerView(guest), fullscreen: true);
            else
                new RemotePlayWindow(guest).Show();
        }
    }
}
