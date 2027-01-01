// Remote Play tab — pairing orchestration + chiaki-ng launch.
//
// Flow: the first press of "Remote Play" asks the payload for a fresh PIN + the console's PSN
// account id (CMD_REMOTEPLAY / rp|pin), performs the Remote Play registration
// handshake from this PC (UDP probe + encrypted TCP regist on :9295 — see
// RemotePlay.cs), stores the returned credentials locally, mirrors them into
// chiaki-ng's QSettings, then launches `chiaki.exe stream <nickname> <ip>`.

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Net.Sockets;
using System.Threading;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Interactivity;
using Avalonia.Media;
using Avalonia.Platform.Storage;
using Avalonia.Threading;

namespace PS5Suite
{
    public partial class MainWindow
    {
        private async void RpControls_Click(object? sender, RoutedEventArgs e)
        {
#if !ANDROID
            if (TopLevel.GetTopLevel(this) is Window owner)
                await new RemoteControlsWindow().ShowDialog(owner);
#endif
        }

        private PunchTunnel? _punch;
        private string? _directHost;
        private MqttTunnel? _mqttTun;

        // Status lines flash by too fast to read on the phone — mirror every
        // Suite Link status into the main log so it can be reviewed/copied.
        private void RpLinkSet(string s)
        {
            // Tunnels invoke this from background threads — marshal to UI.
            Avalonia.Threading.Dispatcher.UIThread.Post(() =>
            {
                RpLinkStatus.Text = s;
                Log($"🔗 {s}");
            });
        }

        private static string RpStoreFile => OperatingSystem.IsAndroid()
            ? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "PS5Suite", "ps5suite_remoteplay.json")
            : "ps5suite_remoteplay.json";
        private RemotePlayRegistration? _rpRegistration;
        private string? _rpChiakiPath;
        private bool _rpBusy;

        // ---------------- store ----------------

        private void RpLoadStore()
        {
            try
            {
                if (!File.Exists(RpStoreFile)) return;
                var doc = System.Text.Json.JsonSerializer.Deserialize<Dictionary<string, object>>(File.ReadAllText(RpStoreFile));
                if (doc == null) return;
                if (doc.TryGetValue("chiaki_path", out var cp)) _rpChiakiPath = cp?.ToString();
                if (doc.TryGetValue("registration", out var reg) && reg is System.Text.Json.JsonElement je)
                    _rpRegistration = System.Text.Json.JsonSerializer.Deserialize<RemotePlayRegistration>(je.GetRawText());
            }
            catch { }
            try
            {
                var code = SuiteLink.LoadSavedCode() ?? "";
                RpShowLine(code, SuiteLink.LoadSavedKey(code));
            }
            catch { }
        }

        private void RpSaveStore()
        {
            try
            {
                var dir = Path.GetDirectoryName(RpStoreFile);
                if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
                var doc = new Dictionary<string, object>
                {
                    ["chiaki_path"] = _rpChiakiPath ?? "",
                    ["registration"] = _rpRegistration!
                };
                File.WriteAllText(RpStoreFile,
                    System.Text.Json.JsonSerializer.Serialize(doc, new System.Text.Json.JsonSerializerOptions { WriteIndented = true }));
            }
            catch { }
        }

        // ---------------- picture options ----------------

        // Called once, after LoadSettings, so that showing what was saved does
        // not count as a change.
        private void RpInitPictureOptions()
        {
            var qualities = RpQualityBox.Items.OfType<ComboBoxItem>().ToList();
            RpQualityBox.SelectedIndex = Math.Max(0, qualities.FindIndex(i => (string?)i.Tag == ChiakiStreamSession.Quality));
            RpCodecBox.SelectedIndex = ChiakiStreamSession.PreferHevc ? 0 : 1;
            RpVibrationBox.IsChecked = ChiakiStreamSession.Vibration;
            RpVibrationBox.IsCheckedChanged += (_, _) =>
            {
                ChiakiStreamSession.Vibration = RpVibrationBox.IsChecked == true;
                SaveSettings();
            };
            RpQualityBox.SelectionChanged += (_, _) =>
            {
                if (RpQualityBox.SelectedItem is not ComboBoxItem { Tag: string quality }) return;
                ChiakiStreamSession.Quality = quality;
                SaveSettings();
            };
            RpCodecBox.SelectionChanged += (_, _) =>
            {
                if (RpCodecBox.SelectedIndex < 0) return;
                ChiakiStreamSession.PreferHevc = RpCodecBox.SelectedIndex == 0;
                SaveSettings();
            };
        }

        // ---------------- UI refresh ----------------

        private async Task RpRefreshAsync()
        {
            if (!_protocol.IsConnected) { RpStateText.Text = Loc.T("Not connected to PS5"); return; }
            var (ok, json) = await _protocol.RemotePlayCommandAsync("status");
            if (!ok) { RpStateText.Text = $"⚠️ {json}"; return; }
            var st = RemotePlayStatus.FromJson(json);
            if (st == null) { RpStateText.Text = Loc.T("⚠️ could not parse status"); return; }
            RpApplyStatus(st);
        }

        private void RpApplyStatus(RemotePlayStatus st)
        {
            string stateLabel = st.State switch
            {
                "waiting" => Loc.T("🟡 Waiting for device (PIN active, {0}s left)", st.SecondsLeft),
                "paired" => Loc.T("🟢 Device paired"),
                "failed" => Loc.T("🔴 Pairing failed"),
                "timeout" => Loc.T("🟠 PIN expired"),
                "busy" => Loc.T("🟡 Busy"),
                _ => Loc.T("⚪ Idle — ready to pair")
            };
            RpStateText.Text = stateLabel;

            RpAccountText.Text = string.IsNullOrEmpty(st.AccountId)
                ? Loc.T("Account: —")
                : Loc.T("Account: {0}  ({1}{2})", st.AccountId, st.AccountType, (string.IsNullOrEmpty(st.UserName) ? "" : $", {st.UserName}"));

            var svc = st.ServiceEnabled ? "on" : "off";
            var usr = st.HasPerUser ? (st.UserEnabled ? "allowed" : "blocked") : "n/a";
            RpServiceText.Text = Loc.T("Service: {0} · user: {1} · symbols: {2} · regmgr: {3}", svc, usr, (st.SymbolsOk ? Loc.T("ok") : Loc.T("missing")), (st.RegmgrOk ? Loc.T("ok") : Loc.T("missing")));

            if (!string.IsNullOrEmpty(st.Error))
            {
                RpErrorText.Text = $"⚠️ {ConsoleText.Show(st.Error)}";
                RpErrorText.IsVisible = true;
            }
            else RpErrorText.IsVisible = false;

            RpDevicesText.Text = st.DeviceCount > 0 ? Loc.T("{0} paired", st.DeviceCount) : "";

            // PIN panel mirrors payload state (e.g. PIN issued from web UI too)
            bool waiting = st.State == "waiting" && !string.IsNullOrEmpty(st.Pin);
            RpPinPanel.IsVisible = waiting;
            if (waiting)
            {
                RpPinText.Text = st.Pin;
                RpPinCountdown.Text = Loc.T("expires in {0}s", st.SecondsLeft);
            }
            RpCancelButton.IsVisible = waiting;

            RpDevicesList.Text = st.Devices.Count == 0
                ? Loc.T("No paired devices yet.")
                : string.Join("\n", st.Devices.ConvertAll(d =>
                    $"  slot {d.Slot,2}: user_id {d.UserId} · client_type {d.ClientType}"));

            if (_rpRegistration != null)
                RpOurRegText.Text = Loc.T("This PC is registered as \"{0}\" ", _rpRegistration.ServerNickname) +
                                    Loc.T("(mac {0}, {1:yyyy-MM-dd HH:mm} UTC).", _rpRegistration.ServerMacHex, _rpRegistration.RegisteredUtc);
            else
                RpOurRegText.Text = Loc.T("This PC is not paired yet.");
        }

        // ---------------- enable toggles ----------------

        // With Remote Play switched off on the console, or not allowed for the
        // user, nothing connects - so it is set on the way, without a button.
        private async Task RpSwitchOnAsync()
        {
            if (!_protocol.IsConnected) return;
            var (ok, json) = await _protocol.RemotePlayCommandAsync("status");
            if (!ok || RemotePlayStatus.FromJson(json) is not { } st) return;
            bool changed = false;
            if (!st.ServiceEnabled) changed = await RpSetAsync("enable");
            if (st.HasPerUser && !st.UserEnabled) changed |= await RpSetAsync("enableuser");
            if (!changed) return;
            await Task.Delay(1500);
            await RpRefreshAsync();   // the status card was read with it off
        }

        private async Task<bool> RpSetAsync(string verb)
        {
            var (ok, why) = await _protocol.RemotePlayCommandAsync(verb);
            Log(ok ? $"✅ Remote Play: {verb} done on the console" : $"⚠️ Remote Play {verb}: {ConsoleText.Show(why)}");
            return ok;
        }

        // ---------------- pair & connect ----------------

        // "already running"/"still finishing"/"timed out" are transient — a
        // previous RP call may still own the payload worker. Retry a couple
        // of times so a single collision doesn't surface as a failure.
        private async Task<(bool ok, string json)> RpSendWithRetryAsync(string arg, int timeoutMs, int tries = 3)
        {
            for (int i = 0; ; i++)
            {
                var r = await _protocol.RemotePlayCommandAsync(arg, timeoutMs);
                if (r.success || i >= tries - 1) return r;
                if (!(r.json.Contains("running") || r.json.Contains("timed out") ||
                      r.json.Contains("finishing") || r.json.Contains("busy"))) return r;
                await Task.Delay(1500);
            }
        }

        // Opens the picture of the console the app is connected to, pairing first
        // when this device has no pairing yet.
        private async Task RpPairAndOpenAsync()
        {
            if (_rpBusy) return;
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Remote Play")); return; }
            if (string.IsNullOrEmpty(RpHost)) { await ShowMessageAsync(Loc.T("No PS5 IP known"), Loc.T("Remote Play")); return; }

            if (!ChiakiStreamSession.EngineAvailable)
            {
                await ShowMessageAsync(
                    Loc.T("Streaming engine not found.\n\nps5chiaki.dll is missing next to PS5Suite.exe — reinstall or restore the native engine, then retry."),
                    Loc.T("Remote Play"));
                return;
            }

            _rpBusy = true;
            RpProgress.IsVisible = true;
            RpPlayButton.IsEnabled = false;
            try
            {
                RpPairStatus.Text = Loc.T("Checking console pairing state…");
                var (ok, json) = await _protocol.RemotePlayCommandAsync("status", 20000);
                var st = RemotePlayStatus.FromJson(json);
                if (st != null) RpApplyStatus(st);
                if (st == null)
                {
                    RpPairStatus.Text = Loc.T("❌ status failed: {0}", json);
                    return;
                }

                // 1. The account may already have a paired device on the
                // console — those credentials are account-level and work from
                // any transport, so cloning them beats a fresh /rgst (which
                // Sony only accepts from a real LAN/remote peer anyway).
                var existing = st.Devices.FirstOrDefault(d =>
                    d.UserId == st.AccountUid && d.Aes.Length == 32 &&
                    d.RegistKey.Length > 2);
                var cloned = RemotePlayRegistration.FromConsoleDevice(st, existing, RpHost);
                if (cloned != null)
                {
                    Log("🔑 Reusing console-side pairing — account already has a registered device");
                    _rpRegistration = cloned;
                    RpSaveStore();
                    RpPairStatus.Text = Loc.T("✅ Already paired — opening stream…");
                    await RpSwitchOnAsync();
                    OpenRemotePlayView(cloned);
                    Log("🎬 Remote Play stream opened (in-process engine)");
                    return;
                }

                // Another user is in front now: the keys kept here still open
                // the picture as long as the console knows any device.
                if (_rpRegistration != null && st.DeviceCount > 0)
                {
                    await RpSwitchOnAsync();
                    OpenRemotePlayView(_rpRegistration);
                    Log("🎬 Remote Play stream opened (saved pairing)");
                    return;
                }

                // 2. No stored device — a real /rgst is required. It can't
                // work through a tunnel (127.0.0.1): the daemon 403s any peer
                // that isn't a genuine remote host.
                if (RpHost == "127.0.0.1")
                {
                    RpPairStatus.Text = Loc.T("❌ First-time pairing needs a direct connection (LAN or IPv6) — the relay path can stream but cannot register a new device.");
                    return;
                }

                // 3. PIN: reuse the console's live one when a previous attempt
                // already armed it — issuing "pin" again invalidates the PIN a
                // still-running regist would use (the repeated-press 403 bug).
                RpPairStatus.Text = Loc.T("Requesting PIN from console…");
                if (!(st.State == "waiting" && st.SecondsLeft > 60 &&
                      !string.IsNullOrEmpty(st.Pin) && !string.IsNullOrEmpty(st.AccountId)))
                {
                    // Busy responses ("already running"/"still finishing") are
                    // transient — a previous call may still own the worker.
                    (ok, json) = await RpSendWithRetryAsync("pin", 45000);
                    st = RemotePlayStatus.FromJson(json);
                    if (st != null) RpApplyStatus(st);
                }
                else { ok = true; Log($"🔗 reusing live PIN {st.Pin} ({st.SecondsLeft}s left)"); }
                if (st != null && st.State == "paired")
                {
                    // Console-side registration already completed (e.g. an
                    // earlier attempt whose reply arrived late) — the device
                    // table holds everything needed; clone it like step 1.
                    var dev = st.Devices.FirstOrDefault(d =>
                        d.UserId == st.AccountUid && d.Aes.Length == 32 && d.RegistKey.Length > 2);
                    var done = RemotePlayRegistration.FromConsoleDevice(st, dev, RpHost);
                    if (done != null)
                    {
                        _rpRegistration = done;
                        RpSaveStore();
                        RpPairStatus.Text = Loc.T("✅ Already paired — opening stream…");
                        OpenRemotePlayView(done);
                        return;
                    }
                }
                if (!ok || st == null || st.State != "waiting" || string.IsNullOrEmpty(st.Pin))
                {
                    RpPairStatus.Text = Loc.T("❌ PIN request failed: {0}", (string.IsNullOrEmpty(st?.Error) ? json : ConsoleText.Show(st!.Error)));
                    return;
                }
                uint pin = uint.Parse(st.Pin);
                string accountB64 = st.AccountId;
                RpPairStatus.Text = Loc.T("PIN {0} issued — registering this PC…", st.Pin);

                // 4. quick probe: console should answer SRC3 while pairing mode is up
                bool found = await RemotePlayRegist.SearchAsync(RpHost, CancellationToken.None);
                if (!found)
                    Log("⚠️ No RES3 probe answer (console may still accept regist — continuing)");

                // 5. regist handshake from this PC
                var cts = new CancellationTokenSource(TimeSpan.FromSeconds(25));
                var res = await RemotePlayRegist.RegisterAsync(RpHost, accountB64, pin, cts.Token);
                if (!res.Ok || res.Registration == null)
                {
                    RpPairStatus.Text = Loc.T("❌ Registration failed: {0}", res.Error);
                    // let the payload know the attempt is over (its poll shows the console-side reason)
                    await _protocol.RemotePlayCommandAsync("poll");
                    return;
                }
                _rpRegistration = res.Registration;
                RpSaveStore();
                RpPairStatus.Text = Loc.T("✅ Paired with \"{0}\" — opening stream…", res.Registration.ServerNickname);

                var (pok, pjson) = await _protocol.RemotePlayCommandAsync("poll");
                var pst = RemotePlayStatus.FromJson(pjson);
                if (pst != null) RpApplyStatus(pst);

                OpenRemotePlayView(res.Registration);
                Log("🎬 Remote Play stream opened (in-process engine)");
            }
            catch (Exception ex)
            {
                RpPairStatus.Text = $"❌ {ex.Message}";
            }
            finally
            {
                _rpBusy = false;
                RpProgress.IsVisible = false;
                RpPlayButton.IsEnabled = true;
            }
        }

        // The one button for the picture, whatever the situation.
        private async void RpPlay_Click(object? sender, RoutedEventArgs e)
        {
            if (_rpBusy || _rpLinkBusy) return;
            RpPlayButton.IsEnabled = false;
            try
            {
                bool home = _protocol.IsConnected && _rpPath.Length == 0 && RpForcedTransport() == "auto";
                if (!home)
                {
                    // With the console in reach the saved pairing is enough,
                    // payload running or not.
                    var near = RpHost.Length > 0 ? RpHost : (IpAddressTextBox.Text ?? "").Trim();
                    if (!_protocol.IsConnected && _rpRegistration != null && near.Length > 0 && near != "127.0.0.1" &&
                        RpForcedTransport() == "auto" && await ProbeTcpAsync(near, 9295, 1500, CancellationToken.None))
                    {
                        await RpOpenSavedAsync(near);
                        return;
                    }
                    if (SecureLink.TryParse(RpLinkCodeBox.Text, out _, out _))
                    {
                        await RpRunLinkAsync(withStream: true);
                        return;
                    }
                }
                if (_protocol.IsConnected) await RpPairAndOpenAsync();
                else if (_rpRegistration != null) await RpOpenSavedAsync(null);
                else await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Remote Play"));
            }
            catch (Exception ex) { RpPairStatus.Text = $"❌ {ex.Message}"; }
            finally { RpPlayButton.IsEnabled = true; }
        }

        private async Task RpOpenSavedAsync(string? host)
        {
            if (_rpRegistration == null) return;
            if (!ChiakiStreamSession.EngineAvailable) { RpPairStatus.Text = Loc.T("Streaming engine (ps5chiaki) missing next to PS5Suite"); return; }
            if (!_protocol.IsConnected && host != null)
            {
                // the app is not connected, but the payload may be there to ask
                try
                {
                    using var ask = new PS5Protocol();
                    using var limit = new CancellationTokenSource(3000);
                    if (await ask.ConnectAsync(host, ct: limit.Token)) await RpRefreshSavedAsync(ask, host);
                }
                catch (Exception ex) { Log($"Remote Play: payload not reached, using the kept pairing ({ex.Message})"); }
            }
            await RpSwitchOnAsync();
            OpenRemotePlayView(_rpRegistration, host);
            Log("🎬 Remote Play stream opened");
        }

        // Unpairing a device and pairing again gives the console new keys, so
        // a kept pairing is compared with the console's before it is used.
        private async Task RpRefreshSavedAsync(PS5Protocol console, string host)
        {
            try
            {
                var (_, json) = await console.RemotePlayCommandAsync("status", 20000);
                var st = RemotePlayStatus.FromJson(json);
                if (st == null) return;
                var device = st.Devices.FirstOrDefault(d =>
                    d.UserId == st.AccountUid && d.Aes.Length == 32 && d.RegistKey.Length > 2);
                // through a tunnel the address is 127.0.0.1: keep the real one
                var ip = host.Length == 0 || host == "127.0.0.1" ? _rpRegistration?.Ps5Ip ?? "" : host;
                var fresh = RemotePlayRegistration.FromConsoleDevice(st, device, ip);
                if (fresh == null) return;
                _rpRegistration = fresh;
                RpSaveStore();
            }
            catch (Exception ex) { Log($"Remote Play: pairing not refreshed ({ex.Message})"); }
        }

        // Android hosts a single view (no windows), so the stream/controller
        // surface is shown as an overlay page; the phone build starts in
        // controller mode (gamepad on the TV's game while this app runs).
        private void OpenRemotePlayView(RemotePlayRegistration reg, string? hostOverride = null,
            Action<object, string>? earlyQuit = null, Action? onConnected = null)
        {
            var host = hostOverride ?? RpHost;
            if (OperatingSystem.IsAndroid())
            {
                RemoteControllerView? view = null;
                // only hand over an early end when there is someone to retry it:
                // otherwise the view has to say itself that the console refused
                view = new RemoteControllerView(reg, host, withVideo: true, diag: s => Log(s),
                    earlyQuit: earlyQuit == null ? null : r => earlyQuit(view!, r));
                if (onConnected != null) view.SessionConnected += onConnected;
                _ = OverlayDialogs.ShowAsync(view, fullscreen: true);
            }
            else
            {
                RemotePlayWindow? wnd = null;
                wnd = new RemotePlayWindow(reg, host, earlyQuit == null ? null : r => earlyQuit(wnd!, r));
                if (onConnected != null) wnd.SessionConnected += onConnected;
                _rpWindow = wnd;
                wnd.Closed += (s, _) => { if (ReferenceEquals(_rpWindow, s)) _rpWindow = null; };
                wnd.Show();
            }
        }

        private RemotePlayWindow? _rpWindow;   // the picture, on a PC

        private bool _rpLinkBusy;

        // Connects the whole app from outside, from the sidebar.
        private async void RemoteConnect_Click(object? sender, RoutedEventArgs e)
        {
            if (_protocol.IsConnected) { Log("Already connected."); return; }
            if (!SecureLink.TryParse(RpLinkCodeBox.Text, out _, out _))
            {
                // nothing saved yet: show where the line goes
                NavGames.IsChecked = true;
                NavButton_Click(NavGames, e);
                GamesTabControl.SelectedItem = TabRemotePlay;
                await ShowMessageAsync(Loc.T("Type your link code (CODE-XXXX-XXXX-XXXX-XXXX) in the Suite Link box, then press “Connect from outside”."), Loc.T("Connect from outside"));
                return;
            }
            RemoteConnectButton.IsEnabled = false;
            RemoteConnectButton.Content = Loc.T("⏳ Connecting…");
            try
            {
                await RpRunLinkAsync(withStream: false);
                if (!_protocol.IsConnected)
                    await ShowMessageAsync(Loc.T("Could not connect. Check that the console is on and the payload is running."), Loc.T("Connect from outside"));
            }
            finally
            {
                RemoteConnectButton.IsEnabled = true;
                RemoteConnectButton.Content = Loc.T("🌐 Connect from outside");
            }
        }

        private async Task RpRunLinkAsync(bool withStream)
        {
            // Reentry guard: every press used to rerun the whole flow, and a
            // second "pin" request invalidates the PIN the previous attempt
            // was still registering with -> console answered 403 "invalid or
            // expired" even though the digits were correct.
            if (_rpLinkBusy) { RpLinkSet(Loc.T("Already connecting — wait for the current attempt.")); return; }
            _rpLinkBusy = true;
            try { await RpLinkConnectAsync(withStream); }
            catch (Exception ex) { RpLinkSet($"❌ {ex.Message}"); }
            finally { _rpLinkBusy = false; }
        }

        private string _rpKeyFor = "";   // the code the key on screen belongs to

        private void RpShowLine(string code, string? key)
        {
            _rpKeyFor = code;
            RpLinkKeyBox.Text = SecureLink.IsValidKey(key) ? SecureLink.Format(code, key)[(code.Length + 1)..] : "";
            RpLinkCodeBox.Text = code;
        }

        private string? RpShownKey()
        {
            var key = (RpLinkKeyBox.Text ?? "").Replace("-", "");
            return SecureLink.IsValidKey(key) ? key : null;
        }

        private void RpLinkCode_TextChanged(object? sender, TextChangedEventArgs e)
        {
            if (!SecureLink.TryParse(RpLinkCodeBox.Text, out var code, out var key)) return;
            if (key != null)   // a whole CODE-KEY line was pasted: the key goes to its own box
            {
                RpShowLine(code, key);
                RpLinkCodeBox.CaretIndex = code.Length;
            }
            else if (code != _rpKeyFor && SuiteLink.LoadSavedKey(code) is { } saved)
            {
                _rpKeyFor = code;
                RpLinkKeyBox.Text = SecureLink.Format(code, saved)[(code.Length + 1)..];
            }
        }

        private async void RpLinkCopy_Click(object? sender, RoutedEventArgs e)
        {
            if (!SecureLink.TryParse(RpLinkCodeBox.Text, out var code, out _))
            {
                RpLinkSet(Loc.T("Code must be exactly 8 chars: A-Z (no I/O) and 2-9."));
                return;
            }
            if (TopLevel.GetTopLevel(this)?.Clipboard is not { } clipboard) return;
            var item = new Avalonia.Input.DataTransferItem();
            item.Set(Avalonia.Input.DataFormat.Text, SecureLink.Format(code, RpShownKey()));
            var data = new Avalonia.Input.DataTransfer();
            data.Add(item);
            await clipboard.SetDataAsync(data);
            RpLinkSet(Loc.T("Copied to clipboard"));
        }

        // Same alphabet the console generator uses (no I/O to avoid confusion).
        private const string SlCodeAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

        private async void RpLinkSet_Click(object? sender, RoutedEventArgs e)
        {
            // only the code is chosen by hand; the console keeps its key
            bool valid = SecureLink.TryParse(RpLinkCodeBox.Text, out var code, out _);
            if (valid) foreach (var c in code)
                if (SlCodeAlphabet.IndexOf(c) < 0) { valid = false; break; }
            if (!valid)
            {
                RpLinkSet(Loc.T("Code must be exactly 8 chars: A-Z (no I/O) and 2-9."));
                return;
            }
            if (!_protocol.IsConnected)
            {
                RpLinkSet(Loc.T("Not connected — connect to the console first, then set the code."));
                return;
            }
            var (ok, msg) = await _protocol.SuiteLinkCodeAsync("set:" + code);
            if (ok)
            {
                SuiteLink.SaveCode(code);
                await RpSyncLinkKeyAsync();
                RpLinkSet(Loc.T("Console link code set to {0} — re-advertising under it now.", code));
            }
            else RpLinkSet(Loc.T("Set failed: {0}", msg));
        }

        private DateTime _rpRekeyAsked;

        // A new key shuts out everyone holding the old line — so it takes a second press.
        private async void RpLinkRekey_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected)
            {
                RpLinkSet(Loc.T("Not connected — connect to the console first."));
                return;
            }
            // the key changes, the code stays the one the console has now
            var (got, current) = await _protocol.SuiteLinkCodeAsync("get");
            var code = (current ?? "").Trim().ToUpperInvariant();
            if (!got || code.Length != SecureLink.CodeLen)
            {
                RpLinkSet(Loc.T("Read failed: {0}", current));
                return;
            }
            if (DateTime.UtcNow - _rpRekeyAsked > TimeSpan.FromSeconds(15))
            {
                _rpRekeyAsked = DateTime.UtcNow;
                RpLinkSet(Loc.T("Code {0} gets a NEW key: every other device stops working until you give it the new line. Press again to confirm.", code));
                return;
            }
            _rpRekeyAsked = default;

            var key = SecureLink.NewKey();
            var line = SecureLink.Format(code, key);
            var (ok, msg) = await _protocol.SuiteLinkCodeAsync($"rekey:{code}:{key}");
            if (ok)
            {
                SuiteLink.SaveKey(code, key);
                SuiteLink.SaveCode(code);
                RpShowLine(code, key);
                // the console closes links made with the old key
                if (_rpPath.Length > 0)
                {
                    RpDropConnection();
                    RpLinkSet(Loc.T("New line saved on this device: {0} — wait a few seconds, then connect again.", line));
                }
                else RpLinkSet(Loc.T("New line saved on this device: {0}", line));
            }
            else if (msg.StartsWith("usage") || msg.StartsWith("invalid"))
                RpLinkSet(Loc.T("Not changed — send the latest payload to the console. ({0})", msg));
            else
            {
                // the answer got lost: the change may or may not have happened
                RpShowLine(code, key);
                RpLinkSet(Loc.T("No answer from the console. Try the new line {0}; if it does not work, the old one is still valid. ({1})", line, msg));
            }
        }

        // ---------------- connecting over Suite Link ----------------

        private SecureSuiteProxy? _suiteProxy;
        private string? _rpStreamHost;   // where Remote Play itself should connect
        private string _rpPath = "";     // "ipv6" | "ipv4" | "punch" | "relay"
        private int _rpEarlyRetries;
        private SuiteLinkEndpoint? _rpEp;  // the console a live link leads to
        private byte[]? _rpPsk;
        private bool _rpNoPlay;          // connected, but no route for the picture

        // With the direct path protected by a link key the app talks to the
        // console through a local proxy, but Remote Play has its own
        // protection and goes to the console's real address.
        private string RpHost =>
            _suiteProxy != null && _ps5IpAddress == "127.0.0.1" && _rpStreamHost != null
                ? _rpStreamHost : _ps5IpAddress;

        private RpPortForward? _rpFront;

        // The console answers Remote Play on spare ports: serve 9295-9297 here.
        private void RpFrontPlay(DirectPath d)
        {
            if (!d.Play || d.PlayPort == 9295 || !_protocol.IsConnected) return;
            try
            {
                _rpFront?.Dispose();
                _rpFront = new RpPortForward(d.Host, d.PlayPort);
                _rpStreamHost = "127.0.0.1";
            }
            catch (Exception ex)
            {
                _rpNoPlay = true;
                RpLinkSet(Loc.T("Remote Play ports are busy on this device: {0}", ex.Message));
            }
        }

        private void RpClosePaths()
        {
            _rpFront?.Dispose(); _rpFront = null;
            _punch?.Dispose(); _punch = null;
            _mqttTun?.Dispose(); _mqttTun = null;
            _suiteProxy?.Dispose(); _suiteProxy = null;
            _directHost = null;
            _rpStreamHost = null;
            _rpPath = "";
            _rpNoPlay = false;
            _rpEp = null;
            _rpPsk = null;
            if (_ps5Port == SecureSuiteProxy.LocalPort) _ps5Port = 9113;
        }

        // The connect button and what hangs on it follow Suite Link too.
        private void RpShowConnection(bool up)
        {
            ConnectButton.Content = up ? Loc.T("🟢 Disconnect") : Loc.T("🔵 Connect");
            ConnectButton.Background = new Avalonia.Media.SolidColorBrush(
                up ? Avalonia.Media.Colors.DarkGreen : Avalonia.Media.Color.FromRgb(0, 122, 204));
            UploadButton.IsEnabled = up;
            MountGamesButton.IsEnabled = up;
        }

        private void RpDropConnection()
        {
            if (_protocol.IsConnected)
            {
                StopHwAutoRefresh();
                _protocol.Disconnect();
                _shellActive = false;
                _shellCurrentDir = "/data";
            }
            RpClosePaths();
            RpShowConnection(false);
        }

        // Anyone who connected on the home network can later connect from
        // outside: pick up the console's link code and key on the way.
        private async Task RpSyncLinkKeyAsync()
        {
            try
            {
                if (!_protocol.IsConnected) return;
                await RpRefreshAsync();
                var (ok, msg) = await _protocol.SuiteLinkCodeAsync("get");
                var code = (msg ?? "").Trim().ToUpperInvariant();
                if (!ok || code.Length != SecureLink.CodeLen) return;
                var (kok, kmsg) = await _protocol.SuiteLinkCodeAsync("getkey");
                var key = (kmsg ?? "").Trim();
                if (!kok || !SecureLink.IsValidKey(key)) return;   // console without keys
                SuiteLink.SaveKey(code, key);
                if (!SecureLink.TryParse(RpLinkCodeBox.Text, out var shown, out _) || shown == code)
                {
                    SuiteLink.SaveCode(code);
                    RpShowLine(code, key);
                }
            }
            catch (Exception ex) { Log($"⚠️ link key: {ex.Message}"); }
        }

        private static async Task<bool> ProbeTcpAsync(string host, int port, int ms,
                                                      CancellationToken ct)
        {
            try
            {
                using var t = new TcpClient();
                using var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
                cts.CancelAfter(ms);
                await t.ConnectAsync(System.Net.IPAddress.Parse(host), port, cts.Token).AsTask();
                return t.Connected;
            }
            catch { return false; }
        }

        // Which advertised address answers? With a link key the probe is the
        // full handshake, so only our own console can answer. Remote Play is
        // probed alongside: it can be dead where the suite port works.
        private static async Task<DirectPath?> RpFindDirectAsync(SuiteLinkEndpoint ep, byte[]? psk,
            string forced, CancellationToken ct, Action<string>? log = null,
            Action<string>? suiteFound = null)
        {
            if (ep.SuitePort <= 0) return null;
            var h6 = forced == "ipv4" ? null : ep.Ipv6;
            var h4 = forced == "ipv6" ? null : ep.Ipv4;
            if (h6 == null && h4 == null) return null;

            var playPorts = new System.Collections.Concurrent.ConcurrentDictionary<string, int>();
            var found = await LinkRace.FindDirectAsync(h6, h4,
                h => psk != null ? SecureSuiteProxy.ProbeAsync(h, ep.SuitePort, psk, 3500, ct)
                                 : ProbeTcpAsync(h, ep.SuitePort, 3500, ct),
                async h => (playPorts[h] = await LinkRace.FindPlayPortAsync(h, 1500, ct)) > 0,
                suiteFound, ct);
            if (found is { Play: true } f) found = f with { PlayPort = playPorts[f.Host] };

            log?.Invoke(found is not { } d ? "no direct address answered"
                : d.Play ? $"direct {d.Host}:{ep.SuitePort} answered ✓ (Remote Play on {d.PlayPort})"
                : $"direct {d.Host}:{ep.SuitePort} answered, but Remote Play does not there");
            return found;
        }

        private async Task<PunchTunnel?> RpTryPunchAsync(SuiteLinkEndpoint ep, byte[]? psk,
            CancellationToken ct)
        {
            var parts = ep.PunchEndpoint?.Split(':');
            if (parts is not { Length: 2 } || !int.TryParse(parts[1], out var port) ||
                !System.Net.IPAddress.TryParse(parts[0], out var ip)) return null;
            var t = new PunchTunnel(s => RpLinkSet(s), psk);
            try
            {
                await t.StunAsync(ct);
                if (t.PublicEndpoint.Length > 0)
                {
                    await SuiteLink.SendPunchAsync(ep.Code, t.PublicEndpoint,
                        s => RpLinkSet(s), ct, ep.BrokerNode, t.Hello);
                    if (await t.PunchAsync(new System.Net.IPEndPoint(ip, port), ct)) return t;
                }
            }
            catch (Exception ex) when (ex is not OperationCanceledException) { RpLinkSet(Loc.T("punch: {0}", ex.Message)); }
            catch (OperationCanceledException) { }
            t.Dispose();
            return null;
        }

        private async Task<MqttTunnel?> RpTryRelayAsync(SuiteLinkEndpoint ep, byte[]? psk,
            CancellationToken ct)
        {
            var t = new MqttTunnel(s => RpLinkSet(s), psk);
            try { if (await t.StartAsync(ep.Code, ct, ep.BrokerNode)) return t; }
            catch (Exception ex) when (ex is not OperationCanceledException) { RpLinkSet(Loc.T("relay: {0}", ex.Message)); }
            catch (OperationCanceledException) { }
            t.Dispose();
            return null;
        }

        private string RpForcedTransport() =>
            (RpTransportBox.SelectedItem as ComboBoxItem)?.Tag as string ?? "auto";

        private async Task RpConnectLoopbackAsync(CancellationToken ct)
        {
            await _protocol.ConnectAsync("127.0.0.1", SecureSuiteProxy.LocalPort, ct, skipProbe: true);
            if (_protocol.IsConnected) _ps5IpAddress = "127.0.0.1";
            // Without the secure proxy this is a punch or relay tunnel, and
            // those carry one suite connection at a time.
            _protocol.SingleLink = _suiteProxy == null;
        }

        private async Task RpConnectDirectAsync(string host, int port, byte[]? psk, CancellationToken ct)
        {
            _directHost = host;
            _rpStreamHost = host;
            _rpPath = host.Contains(':') ? "ipv6" : "ipv4";
            if (psk == null)
            {
                await _protocol.ConnectAsync(host, port, ct);
                if (_protocol.IsConnected) _ps5IpAddress = host;
                return;
            }
            _suiteProxy = new SecureSuiteProxy(host, port, psk, s => RpLinkSet(s));
            _suiteProxy.Start();
            await RpConnectLoopbackAsync(ct);
            // uploads and thumbnails open more connections — through the proxy too
            if (_protocol.IsConnected) _ps5Port = SecureSuiteProxy.LocalPort;
        }

        // All paths are prepared at once and LinkRace picks: direct > punch >
        // relay. The relay is taken after punch's short head start, so a
        // failed punch does not keep the user waiting.
        private async Task RpRaceAndConnectAsync(SuiteLinkEndpoint ep, byte[]? psk,
            CancellationToken ct, string forced = "auto")
        {
            RpClosePaths();
            var race = CancellationTokenSource.CreateLinkedTokenSource(ct);
            var rt = race.Token;
            var suiteSeen = false;

            var direct = forced is "auto" or "ipv6" or "ipv4"
                ? Task.Run(() => RpFindDirectAsync(ep, psk, forced, rt, s => RpLinkSet(s),
                                                   _ => suiteSeen = true))
                : Task.FromResult<DirectPath?>(null);
            var punch = forced is "auto" or "punch"
                ? Task.Run(() => RpTryPunchAsync(ep, psk, rt))
                : Task.FromResult<PunchTunnel?>(null);
            var relay = forced is "auto" or "relay"
                ? Task.Run(() => RpTryRelayAsync(ep, psk, rt))
                : Task.FromResult<MqttTunnel?>(null);

            RpLinkSet(forced == "auto" ? Loc.T("Trying direct, punch and relay…")
                                       : Loc.T("Forced transport: {0}…", forced));

            var winner = await LinkRace.PickAsync(direct, punch, relay, () => suiteSeen, 2500, ct);
            var found = direct.IsCompletedSuccessfully ? direct.Result : null;
            race.Cancel();
            // dispose whatever the losers built, now or when they finish
            var won = winner;
            _ = punch.ContinueWith(t =>
            {
                if (won != "punch" && t.IsCompletedSuccessfully) t.Result?.Dispose();
            }, TaskScheduler.Default);
            _ = relay.ContinueWith(t =>
            {
                if (won != "relay" && t.IsCompletedSuccessfully) t.Result?.Dispose();
            }, TaskScheduler.Default);

            if (winner == "direct")
            {
                await RpConnectDirectAsync(found!.Value.Host, ep.SuitePort, psk, ct);
                _rpNoPlay = !found.Value.Play;
                RpFrontPlay(found.Value);
            }
            else if (winner is "punch" or "relay")
            {
                // When only Remote Play is dead on the direct address, files
                // and the rest stay on it and the tunnel carries the stream.
                var keepDirect = false;
                if (found is { } d && psk != null)
                {
                    await RpConnectDirectAsync(d.Host, ep.SuitePort, psk, ct);
                    keepDirect = _protocol.IsConnected;
                    if (!keepDirect) { _suiteProxy?.Dispose(); _suiteProxy = null; _directHost = null; }
                }
                if (winner == "punch")
                {
                    _punch = punch.Result!;
                    _punch.StartLocalProxies(withSuite: !keepDirect);
                }
                else
                {
                    _mqttTun = relay.Result!;
                    _mqttTun.StartLocalProxies(withSuite: !keepDirect);
                }
                _rpStreamHost = "127.0.0.1";
                _rpPath = winner;
                if (!keepDirect) await RpConnectLoopbackAsync(ct);
            }

            if (_protocol.IsConnected) SuiteLink.SaveCachedEndpoint(ep, winner);
            else if (winner.Length > 0) RpLinkSet(Loc.T("{0} path up but suite connect refused.", winner));
            else RpLinkSet(Loc.T("No path connected — see 🔗 lines above."));
        }

        // Is the link that is up still good, and the one being asked for?
        private async Task<bool> RpLinkAliveAsync()
        {
            if (!_protocol.IsConnected || _rpPath.Length == 0) return false;
            var forced = RpForcedTransport();
            if (forced != "auto" && forced != _rpPath) return false;
            // a running transfer proves it, and holds the line so a ping would wait
            if (_activeTaskCount > 0 || _uploadCancellation is { IsCancellationRequested: false }) return true;
            var ping = _protocol.PingAsync();
            return await Task.WhenAny(ping, Task.Delay(5000)) == ping && ping.Result;
        }

        // What a connect on the home network also does, so every tab is ready.
        private async Task RpLoadBrowserAsync()
        {
            try
            {
                await OpenShellAsync();
                await LoadPS5DirectoryAsync(_currentPS5Path);
                await RefreshStorageInfoAsync();
                await RpRefreshAsync();
            }
            catch (Exception ex) { Log($"⚠️ {ex.Message}"); }
        }

        private async Task RpLinkConnectAsync(bool withStream)
        {
            // Connected on the home network: nothing to set up.
            if (_protocol.IsConnected && _rpPath.Length == 0 && RpForcedTransport() == "auto")
            {
                if (!withStream) RpLinkSet(Loc.T("Already connected on this network."));
                else await RpPairAndOpenAsync();
                return;
            }

            if (!SecureLink.TryParse(RpLinkCodeBox.Text, out var code, out var key))
            {
                RpLinkSet(Loc.T("Enter the 8-char code, or the code with its link key (CODE-XXXX-XXXX-XXXX-XXXX)."));
                return;
            }
            key ??= code == _rpKeyFor ? RpShownKey() : null;
            if (key != null) SuiteLink.SaveKey(code, key);
            else key = SuiteLink.LoadSavedKey(code) ?? RpShownKey();
            var psk = key != null ? SecureLink.Psk(key) : null;

            // Remote Play on top of a link that is already up: no second connect.
            if (withStream && _rpEp?.Code == code && await RpLinkAliveAsync())
            {
                if (_rpRegistration != null) await RpRefreshSavedAsync(_protocol, RpHost);
                RpStartStream(_rpEp!, _rpPsk, System.Diagnostics.Stopwatch.StartNew());
                return;
            }

            var forced = RpForcedTransport();
            // A press starts afresh when the link was already up: the old
            // tunnel may be dead (phone slept, network changed) and a newly
            // chosen transport has to apply.
            if (_rpPath.Length > 0 || forced != "auto")
            {
                var idle = (_uploadCancellation == null || _uploadCancellation.IsCancellationRequested) &&
                           _activeTaskCount == 0;
                if (!idle)
                {
                    RpLinkSet(Loc.T("A transfer is running — wait for it or cancel it, then connect again."));
                    return;
                }
                RpDropConnection();
            }

            var clock = System.Diagnostics.Stopwatch.StartNew();
            var linkCts = new CancellationTokenSource();
            var cached = SuiteLink.LoadCachedEndpoint(code);
            var resolveTask = SuiteLink.ResolveAsync(code, s => RpLinkSet(s),
                ct: linkCts.Token, wantSecure: psk != null, preferredNode: cached?.BrokerNode);
            var resolveSafe = resolveTask.ContinueWith(
                t => t.IsCompletedSuccessfully ? t.Result : null, TaskScheduler.Default);
            SuiteLinkEndpoint? ep = null;

            // Fast path: probe the cached endpoint WHILE the rendezvous runs —
            // a still-valid endpoint connects in ms instead of waiting out
            // the broker round-trip. Skipped on a forced transport — the user
            // asked for a specific path, not "whatever worked last".
            if (forced == "auto" && !_protocol.IsConnected && cached is { SuitePort: > 0 } && cached.Reachable)
            {
                RpLinkSet(Loc.T("Trying last endpoint {0}:{1}…", cached.Host, cached.SuitePort));
                var probe = RpFindDirectAsync(cached, psk, "auto", linkCts.Token);
                var done = await Task.WhenAny(probe, resolveTask);
                if (done == probe && probe.IsCompletedSuccessfully && probe.Result is { Play: true } hit)
                {
                    RpClosePaths();
                    await RpConnectDirectAsync(hit.Host, cached.SuitePort, psk, linkCts.Token);
                    if (_protocol.IsConnected)
                    {
                        RpFrontPlay(hit);
                        ep = cached;
                        linkCts.Cancel();   // cache won — stop the rendezvous churn
                    }
                }
            }
            ep ??= await resolveSafe;
            if (ep == null) return;
            if (ep.Secure && psk == null && !_protocol.IsConnected)
            {
                RpLinkSet(Loc.T("This console needs its link key. Connect to it once on the home network (the app reads the key by itself), or type CODE-KEY here."));
                return;
            }
            SuiteLink.SaveCode(ep.Code);
            if (ep.Reachable) SuiteLink.SaveCachedEndpoint(ep, ep == cached ? "cached" : "resolved");

            // Full path race — only when the cache didn't already connect us.
            // No direct address is fine: punch and relay do not need one.
            if (!_protocol.IsConnected)
                await RpRaceAndConnectAsync(ep, psk, linkCts.Token, forced);

            if (!_protocol.IsConnected && !withStream) return;   // the reason is on the status line
            if (_protocol.IsConnected)
            {
                RpShowConnection(true);
                _rpEp = ep;
                _rpPsk = psk;
            }

            if (withStream)
            {
                if (_rpRegistration != null && _protocol.IsConnected) await RpRefreshSavedAsync(_protocol, RpHost);
                RpStartStream(ep, psk, clock);
                if (_protocol.IsConnected) await RpLoadBrowserAsync();
                return;
            }

            var took = clock.Elapsed.TotalSeconds.ToString("0.0", System.Globalization.CultureInfo.InvariantCulture);
            var road = _rpPath == "relay" ? Loc.T("MQTT relay") : _rpPath == "punch" ? Loc.T("UDP punch") : Loc.T("direct");
            RpLinkSet(_rpNoPlay
                ? Loc.T("Connected for files — {0} · {1} s. Remote Play does not answer on this path.", road, took)
                : Loc.T("Connected — {0} · {1} s. The whole app is ready; press Remote Play for the picture.", road, took));
            await RpLoadBrowserAsync();
        }

        private void RpStartStream(SuiteLinkEndpoint ep, byte[]? psk, System.Diagnostics.Stopwatch clock)
        {
            var forced = RpForcedTransport();
            var sessionHost = _rpStreamHost ?? (ep.Reachable ? ep.Host : _ps5IpAddress);
            var via = _rpPath.Length > 0 ? _rpPath : sessionHost.Contains(':') ? "ipv6" : "ipv4";
            if (_rpNoPlay && _protocol.IsConnected)
            {
                RpLinkSet(forced == "auto"
                    ? Loc.T("Connected for files only — Remote Play does not answer on the direct address and no tunnel came up.")
                    : Loc.T("Connected for files only — Remote Play does not answer over {0} on this console. Choose Auto for the picture.", via));
                return;
            }
            if (_rpRegistration == null)
            {
                if (_protocol.IsConnected)
                {
                    RpLinkSet(Loc.T("Endpoint found via {0} — pairing remotely…", via));
                    _ = RpPairAndOpenAsync();
                    return;
                }
                RpLinkSet(Loc.T("Console found, but no path connected — see 🔗 lines above for which stage failed."));
                return;
            }
            if (!_protocol.IsConnected) return;
            if (!ChiakiStreamSession.EngineAvailable) { RpLinkSet(Loc.T("Streaming engine (ps5chiaki) missing next to PS5Suite")); return; }
            _rpEarlyRetries = 0;
            var reg = _rpRegistration;
            OpenRemotePlayView(reg, sessionHost,
                (v, r) => _ = RpEarlyRetryAsync(v, ep, psk, r),
                // evaluated at connect time — correct even after relay retry
                () =>
                {
                    _rpEarlyRetries = 0;
                    var took = clock.Elapsed.TotalSeconds.ToString("0.0", System.Globalization.CultureInfo.InvariantCulture);
                    RpLinkSet((_rpPath == "relay" ? Loc.T("Connected — MQTT relay (fallback)")
                             : _rpPath == "punch" ? Loc.T("Connected — UDP punch (direct)")
                             : Loc.T("Connected — direct {0}", via)) + $" · {took} s");
                });
            Log($"🌐 Suite Link connect {ep.Code} via {sessionHost} ({via}) after {clock.ElapsedMilliseconds} ms");
        }

        private static void RpSwitchView(object view, string host) =>
            Dispatcher.UIThread.Post(() =>
            {
                switch (view)
                {
                    case RemotePlayWindow w: w.SwitchHost(host); break;
                    case RemoteControllerView c: c.SwitchHost(host); break;
                }
            });

        private static void RpGiveUp(object view, string message) =>
            Dispatcher.UIThread.Post(() =>
            {
                switch (view)
                {
                    case RemotePlayWindow w: w.GiveUp(message); break;
                    case RemoteControllerView c: c.GiveUp(message); break;
                }
            });

        // The session ended before it ever connected.
        private async Task RpEarlyRetryAsync(object view, SuiteLinkEndpoint ep, byte[]? psk, string reason)
        {
            // The daemon keeps the previous session slot for a moment and says
            // "already in use" — every path would hit that, so wait and retry.
            if (reason.Contains("in use", StringComparison.OrdinalIgnoreCase))
            {
                int n = Interlocked.Increment(ref _rpEarlyRetries);
                if (n <= 6)
                {
                    RpLinkSet(Loc.T("Session still held — retrying ({0}/6) in 5s…", n));
                    await Task.Delay(5000);
                    RpSwitchView(view, _rpStreamHost ?? ep.Host);
                    return;
                }
            }
            // anything else on a direct address: the listener there is dead
            // (accepts, then silence) — go to the relay at once
            else if (_rpPath is "ipv6" or "ipv4")
            {
                if (await RpRetryViaRelayAsync(view, ep, psk)) return;
            }
            RpGiveUp(view, Loc.T("Stream ended ({0})", reason));
        }

        private async Task<bool> RpRetryViaRelayAsync(object view, SuiteLinkEndpoint ep, byte[]? psk)
        {
            RpLinkSet(Loc.T("No answer on the direct path — switching to broker relay…"));
            _mqttTun?.Dispose();
            _mqttTun = await RpTryRelayAsync(ep, psk, default);
            if (_mqttTun == null) return false;
            try
            {
                _rpFront?.Dispose(); _rpFront = null;   // same local ports
                // the secure proxy already carries the suite connection
                _mqttTun.StartLocalProxies(withSuite: _suiteProxy == null);
            }
            catch (Exception ex) { RpLinkSet(Loc.T("relay: {0}", ex.Message)); return false; }
            _rpStreamHost = "127.0.0.1";
            _rpPath = "relay";
            RpSwitchView(view, "127.0.0.1");
            return true;
        }

        private async void RpCancel_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) return;
            var (_, json) = await _protocol.RemotePlayCommandAsync("cancel");
            var st = RemotePlayStatus.FromJson(json);
            if (st != null) RpApplyStatus(st);
            Log("⏹ Remote Play pairing cancelled");
        }

        private async void RpUnpair_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { RpPairStatus.Text = Loc.T("Not connected to PS5"); return; }
            var (ok, json) = await _protocol.RemotePlayCommandAsync("unpair", 30000);
            _rpRegistration = null;
            try { if (File.Exists(RpStoreFile)) File.Delete(RpStoreFile); } catch { }
            RpPairStatus.Text = ok
                ? Loc.T("✅ Unpaired — console forgot all devices, this PC forgot its keys")
                : Loc.T("⚠️ unpair: {0}", json);
            Log(ok ? "🗑 Unpaired all Remote Play devices" : $"⚠️ unpair: {json}");
            await RpRefreshAsync();
        }
    }
}
