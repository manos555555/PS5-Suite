using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Net.Http;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Interactivity;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Platform.Storage;
using Avalonia.Threading;

namespace PS5Suite
{
    // Shell, Profiles, Favorites, Payload, Mount Games, Transfer History, Storage
    public partial class MainWindow
    {
        // ============================================================
        // SHELL TERMINAL
        // ============================================================
        private async Task OpenShellAsync()
        {
            try
            {
                if (_shellActive) { ShellLog("[Shell] Already connected"); return; }
                ShellLog($"[Shell] Connecting to {_ps5IpAddress}:9113...");
                bool success = await _protocol.OpenShellAsync();
                if (success)
                {
                    _shellActive = true;
                    _shellCurrentDir = "/data";
                    ShellLog($"✅ Connected to PS5 at {_ps5IpAddress}");
                    ShellLog($"PS5:{_shellCurrentDir} $");
                }
                else
                    ShellLog("[Shell] Failed to open shell session");
            }
            catch (Exception ex) { ShellLog($"[Shell] Error: {ex.Message}"); }
        }

        private async void ShellCommandInput_KeyDown(object? sender, Avalonia.Input.KeyEventArgs e)
        {
            if (e.Key == Avalonia.Input.Key.Enter && sender is TextBox textBox)
            {
                string command = textBox.Text?.Trim() ?? "";
                if (string.IsNullOrEmpty(command)) return;
                textBox.Text = "";

                if (!_shellActive) { ShellLog("Shell not connected. Connect to PS5 first."); return; }
                ShellLog($"PS5:{_shellCurrentDir} $ {command}");

                try
                {
                    string output = await _protocol.ExecuteShellCommandAsync(command);
                    if (!string.IsNullOrEmpty(output)) ShellLog(output);
                    if (command.Trim().StartsWith("cd ") || command.Trim() == "cd")
                    {
                        try { string pwd = await _protocol.ExecuteShellCommandAsync("pwd"); if (!string.IsNullOrEmpty(pwd)) _shellCurrentDir = pwd.Trim(); } catch { }
                    }
                    ShellLog($"PS5:{_shellCurrentDir} $");
                }
                catch (Exception ex) { ShellLog($"Error: {ex.Message}"); }
            }
        }

        private void ShellLog(string message)
        {
            Dispatcher.UIThread.Post(() =>
            {
                _shellOutput.Add(message);
                if (ShellOutputListBox != null && _shellOutput.Count > 0)
                    ShellOutputListBox.ScrollIntoView(_shellOutput.Last());
            });
        }

        private void ClearShellButton_Click(object? sender, RoutedEventArgs e)
        {
            _shellOutput.Clear();
            ShellLog("PS5 Shell Terminal - Ready");
            ShellLog("Type 'help' for available commands");
            if (_shellActive) ShellLog($"PS5:{_shellCurrentDir} $");
        }

        private async void SaveShellLogButton_Click(object? sender, RoutedEventArgs e)
        {
            try
            {
                var topLevel = TopLevel.GetTopLevel(this);
                if (topLevel == null) return;
                var file = await topLevel.StorageProvider.SaveFilePickerAsync(new FilePickerSaveOptions
                {
                    Title = Loc.T("Save Shell Log"),
                    SuggestedFileName = $"ps5_shell_log_{DateTime.Now:yyyyMMdd_HHmmss}.txt"
                });
                if (file != null)
                {
                    var path = file.TryGetLocalPath();
                    if (path != null)
                    {
                        File.WriteAllLines(path, _shellOutput);
                        Log($"✅ Shell log saved to {path}");
                    }
                }
            }
            catch (Exception ex) { Log($"❌ Failed to save shell log: {ex.Message}"); }
        }

        // ============================================================
        // PROFILES
        // ============================================================
        private void LoadProfiles()
        {
            try
            {
                if (File.Exists(ProfilesFileName))
                {
                    string json = File.ReadAllText(ProfilesFileName);
                    _ps5Profiles = System.Text.Json.JsonSerializer.Deserialize<Dictionary<string, string>>(json) ?? new();
                    PS5ProfileComboBox.ItemsSource = _ps5Profiles.Keys.ToList();
                    if (_ps5Profiles.Count > 0) PS5ProfileComboBox.SelectedIndex = 0;
                }
            }
            catch (Exception ex) { Log($"⚠️ Failed to load profiles: {ex.Message}"); }
        }

        private void SaveProfiles()
        {
            try
            {
                string json = System.Text.Json.JsonSerializer.Serialize(_ps5Profiles, new System.Text.Json.JsonSerializerOptions { WriteIndented = true });
                File.WriteAllText(ProfilesFileName, json);
            }
            catch (Exception ex) { Log($"❌ Failed to save profiles: {ex.Message}"); }
        }

        private async void SaveProfileButton_Click(object? sender, RoutedEventArgs e)
        {
            string ipAddress = IpAddressTextBox.Text?.Trim() ?? "";
            if (string.IsNullOrWhiteSpace(ipAddress)) { await ShowMessageAsync(Loc.T("Please enter a PS5 IP address first"), Loc.T("Error")); return; }
            string? profileName = await ShowInputDialogAsync(Loc.T("Save PS5 Profile"), Loc.T("Profile Name:"), "My PS5");
            if (!string.IsNullOrWhiteSpace(profileName))
            {
                _ps5Profiles[profileName] = ipAddress;
                SaveProfiles();
                PS5ProfileComboBox.ItemsSource = _ps5Profiles.Keys.ToList();
                PS5ProfileComboBox.SelectedItem = profileName;
                Log($"💾 Saved profile: {profileName} ({ipAddress})");
            }
        }

        private async void DeleteProfileButton_Click(object? sender, RoutedEventArgs e)
        {
            if (PS5ProfileComboBox.SelectedItem is string profileName)
            {
                if (await ShowConfirmAsync(Loc.T("Delete profile '{0}'?", profileName)))
                {
                    _ps5Profiles.Remove(profileName);
                    SaveProfiles();
                    PS5ProfileComboBox.ItemsSource = _ps5Profiles.Keys.ToList();
                    if (_ps5Profiles.Count > 0) PS5ProfileComboBox.SelectedIndex = 0;
                    Log($"🗑️ Deleted profile: {profileName}");
                }
            }
            else await ShowMessageAsync(Loc.T("No profile selected"));
        }

        private void PS5ProfileComboBox_SelectionChanged(object? sender, SelectionChangedEventArgs e)
        {
            if (PS5ProfileComboBox.SelectedItem is string profileName && _ps5Profiles.ContainsKey(profileName))
            {
                IpAddressTextBox.Text = _ps5Profiles[profileName];
                Log($"📋 Loaded profile: {profileName}");
            }
        }

        // ============================================================
        // FAVORITES
        // ============================================================
        private void LoadFavorites()
        {
            try
            {
                if (File.Exists(FavoritesFileName))
                {
                    string json = File.ReadAllText(FavoritesFileName);
                    _favoritePaths = System.Text.Json.JsonSerializer.Deserialize<List<string>>(json) ?? new();
                    FavoritesComboBox.ItemsSource = _favoritePaths.ToList();
                }
            }
            catch (Exception ex) { Log($"⚠️ Failed to load favorites: {ex.Message}"); }
        }

        private void SaveFavorites()
        {
            try
            {
                string json = System.Text.Json.JsonSerializer.Serialize(_favoritePaths, new System.Text.Json.JsonSerializerOptions { WriteIndented = true });
                File.WriteAllText(FavoritesFileName, json);
            }
            catch (Exception ex) { Log($"❌ Failed to save favorites: {ex.Message}"); }
        }

        private async void AddFavoriteButton_Click(object? sender, RoutedEventArgs e)
        {
            string currentPath = CurrentPathTextBox.Text?.Trim() ?? "";
            if (string.IsNullOrWhiteSpace(currentPath)) { await ShowMessageAsync(Loc.T("No path to add to favorites")); return; }
            if (_favoritePaths.Contains(currentPath)) { await ShowMessageAsync(Loc.T("This path is already in favorites")); return; }
            _favoritePaths.Add(currentPath);
            SaveFavorites();
            FavoritesComboBox.ItemsSource = _favoritePaths.ToList();
            FavoritesComboBox.SelectedItem = currentPath;
            Log($"⭐ Added to favorites: {currentPath}");
        }

        private async void RemoveFavoriteButton_Click(object? sender, RoutedEventArgs e)
        {
            if (FavoritesComboBox.SelectedItem is string selectedPath)
            {
                if (await ShowConfirmAsync(Loc.T("Remove from favorites?\n{0}", selectedPath)))
                {
                    _favoritePaths.Remove(selectedPath);
                    SaveFavorites();
                    FavoritesComboBox.ItemsSource = _favoritePaths.ToList();
                    if (_favoritePaths.Count > 0) FavoritesComboBox.SelectedIndex = 0;
                    Log($"🗑️ Removed from favorites: {selectedPath}");
                }
            }
            else await ShowMessageAsync(Loc.T("No favorite selected"));
        }

        // ============================================================
        // SAVED NAS CONNECTIONS
        // ============================================================
        private void LoadNasConnections()
        {
            try
            {
                if (File.Exists(NasFileName))
                {
                    string json = File.ReadAllText(NasFileName);
                    _nasSaved = System.Text.Json.JsonSerializer.Deserialize<List<NasManager.SavedConnection>>(json) ?? new();
                }
            }
            catch (Exception ex) { Log($"⚠️ Failed to load NAS connections: {ex.Message}"); }
        }

        private void SaveNasConnections()
        {
            try
            {
                string json = System.Text.Json.JsonSerializer.Serialize(_nasSaved, new System.Text.Json.JsonSerializerOptions { WriteIndented = true });
                File.WriteAllText(NasFileName, json);
            }
            catch (Exception ex) { Log($"❌ Failed to save NAS connections: {ex.Message}"); }
        }

        private async void FavoritesComboBox_SelectionChanged(object? sender, SelectionChangedEventArgs e)
        {
            if (FavoritesComboBox.SelectedItem is string favoritePath && !string.IsNullOrWhiteSpace(favoritePath))
            {
                Log($"⭐ Navigating to favorite: {favoritePath}");
                CurrentPathTextBox.Text = favoritePath;
                await LoadPS5DirectoryAsync(favoritePath);
            }
        }

        // ============================================================
        // PAYLOAD
        // ============================================================
        private void AutoSendPayloadCheckBox_Changed(object? sender, RoutedEventArgs e)
        {
            if (AutoSendPayloadCheckBox != null) { _autoSendPayload = AutoSendPayloadCheckBox.IsChecked == true; SaveSettings(); }
        }

        private async void BrowsePayloadButton_Click(object? sender, RoutedEventArgs e)
        {
            var topLevel = TopLevel.GetTopLevel(this);
            if (topLevel == null) return;
            var files = await topLevel.StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
            {
                Title = Loc.T("Select Payload File"),
                FileTypeFilter = new[] { new FilePickerFileType(Loc.T("Payload files")) { Patterns = new[] { "*.elf", "*.bin" } } }
            });
            if (files.Count > 0)
            {
                var path = files[0].TryGetLocalPath();
                if (path != null) { _payloadPath = path; PayloadPathTextBox.Text = _payloadPath; SaveSettings(); Log($"✅ Payload file selected: {_payloadPath}"); }
            }
        }

        private void PayloadPortTextBox_Changed(object? sender, TextChangedEventArgs e)
        {
            if (PayloadPortTextBox != null && int.TryParse(PayloadPortTextBox.Text, out int port)) { _payloadPort = port; SaveSettings(); }
        }

        private async void SendPayloadButton_Click(object? sender, RoutedEventArgs e)
        {
            try
            {
                string ipAddress = IpAddressTextBox.Text?.Trim() ?? "";
                if (string.IsNullOrEmpty(ipAddress)) { await ShowMessageAsync(Loc.T("Please enter PS5 IP address first"), Loc.T("Error")); return; }
                if (string.IsNullOrEmpty(_payloadPath) || !File.Exists(_payloadPath)) { await ShowMessageAsync(Loc.T("Please select a valid payload file first"), Loc.T("Error")); return; }

                SendPayloadButton.IsEnabled = false;
                Log($"📤 Sending payload to {ipAddress}:{_payloadPort}...");
                var progress = new InlineProgress<long>(bytes => { });
                bool success = await PS5Protocol.SendPayloadAsync(ipAddress, _payloadPath, _payloadPort, progress);

                if (success)
                {
                    Log($"✅ Payload sent successfully ({new FileInfo(_payloadPath).Length} bytes)");
                    await ShowMessageAsync(Loc.T("Payload sent successfully!\n\nFile: {0}\nSize: {1} bytes", Path.GetFileName(_payloadPath), new FileInfo(_payloadPath).Length), Loc.T("Success"));
                }
                else
                {
                    Log("❌ Failed to send payload");
                    await ShowMessageAsync(Loc.T("Failed to send payload to {0}:{1}\n\nMake sure a payload loader (for example elfldr) is listening on that port.", ipAddress, _payloadPort), Loc.T("Connection Failed"));
                }
                SendPayloadButton.IsEnabled = true;
            }
            catch (Exception ex) { Log($"❌ Payload send error: {ex.Message}"); await ShowMessageAsync(Loc.T("Error sending payload: {0}", ex.Message), Loc.T("Error")); SendPayloadButton.IsEnabled = true; }
        }

        private async void UpdatePayloadButton_Click(object? sender, RoutedEventArgs e)
        {
            try
            {
                if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Connect to the PS5 first — self-update goes through the running server."), Loc.T("Error")); return; }
                if (string.IsNullOrEmpty(_payloadPath) || !File.Exists(_payloadPath)) { await ShowMessageAsync(Loc.T("Please select a payload ELF file first"), Loc.T("Error")); return; }

                UpdatePayloadButton.IsEnabled = false;
                SendPayloadButton.IsEnabled = false;
                await DeployUpdateElfAsync(_payloadPath);
            }
            catch (Exception ex) { Log($"❌ Self-update error: {ex.Message}"); }
            finally { UpdatePayloadButton.IsEnabled = true; SendPayloadButton.IsEnabled = true; }
        }

        // Stage an ELF on the console and ask the running server to swap
        // itself in, then reconnect. Returns true once the new instance is up.
        private async Task DeployUpdateElfAsync(string localElf)
        {
            Log("📦 Staging update ELF → /data/ps5suite/update.elf ...");
            await _protocol.CreateDirAsync("/data/ps5suite");   // ok if it exists
            bool staged = await _protocol.UploadFileAsync(localElf, "/data/ps5suite/update.elf");
            if (!staged)
            {
                Log("❌ Failed to stage the update ELF");
                await ShowMessageAsync(Loc.T("Failed to upload the update ELF to the PS5"), Loc.T("Error"));
                return;
            }

            Log($"🔄 Requesting self-update (loader port {_payloadPort})...");
            var (ok, msg) = await _protocol.SelfUpdateAsync("/data/ps5suite/update.elf", _payloadPort);
            if (!ok)
            {
                Log($"❌ Self-update refused: {msg}");
                await ShowMessageAsync(Loc.T("Self-update failed:\n{0}", msg), Loc.T("Error"));
                return;
            }

            Log($"✅ {msg} — new instance spawning, reconnecting...");
            _protocol.Disconnect();   // the old process is about to die
            await Task.Delay(6000);       // loader spawn + stale-sweep + bind
            await ConnectToPS5Async();
            Log(_protocol.IsConnected
                ? "✅ Self-update complete — new payload is serving"
                : "⚠️ Reconnect failed — the new instance may still be starting; press Connect");
        }

        // ============================================================
        // GITHUB PAYLOAD UPDATE
        // The PC does the HTTPS part (free in .NET); the console only
        // stages + swaps — no TLS needed inside the payload.
        // ============================================================
        private const string GitHubRepo = "manos555555/PS5-Suite";
        private const string PayloadAssetName = "ps5_suite_server.elf";

        private static HttpClient? _githubHttp;
        private static HttpClient GitHubClient
        {
            get
            {
                if (_githubHttp == null)
                {
                    _githubHttp = new HttpClient { Timeout = TimeSpan.FromSeconds(60) };
                    _githubHttp.DefaultRequestHeaders.UserAgent.ParseAdd("PS5-Suite-Client");
                }
                return _githubHttp;
            }
        }

        private async void CheckUpdateButton_Click(object? sender, RoutedEventArgs e)
        {
            try
            {
                if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Connect to the PS5 first."), Loc.T("Error")); return; }

                CheckUpdateButton.IsEnabled = false;
                Log("⬆️ Checking GitHub for a newer payload...");

                var release = await GitHubClient.GetAsync(
                    $"https://api.github.com/repos/{GitHubRepo}/releases/latest");
                if (!release.IsSuccessStatusCode)
                {
                    Log($"❌ GitHub API returned {(int)release.StatusCode} — is there a release with a .elf asset?");
                    await ShowMessageAsync(Loc.T("Could not query GitHub releases. Make sure a release exists with the payload .elf attached."), Loc.T("Update Check"));
                    return;
                }

                string tag = "", downloadUrl = "";
                using (var doc = JsonDocument.Parse(await release.Content.ReadAsStringAsync()))
                {
                    var root = doc.RootElement;
                    if (root.TryGetProperty("tag_name", out var t)) tag = t.GetString() ?? "";
                    if (root.TryGetProperty("assets", out var assets))
                    {
                        foreach (var a in assets.EnumerateArray())
                        {
                            var name = a.TryGetProperty("name", out var n) ? n.GetString() ?? "" : "";
                            if (name.EndsWith(".elf", StringComparison.OrdinalIgnoreCase))
                            {
                                downloadUrl = a.TryGetProperty("browser_download_url", out var u) ? u.GetString() ?? "" : "";
                                break;
                            }
                        }
                    }
                }
                if (string.IsNullOrEmpty(downloadUrl))
                {
                    Log("❌ No .elf asset found in the latest release");
                    await ShowMessageAsync(Loc.T("Latest release {0} has no .elf asset.\nAttach {1} to the release.", tag, PayloadAssetName), Loc.T("Update Check"));
                    return;
                }

                var info = await _protocol.GetSystemInfoAsync();
                string current = info?.ServerVersion ?? "0.0.0";
                Version.TryParse(tag.TrimStart('v', 'V'), out var latestVer);
                Version.TryParse(current, out var currentVer);
                if (latestVer != null && currentVer != null && latestVer <= currentVer)
                {
                    Log($"✅ Payload is up to date (v{current})");
                    await ShowMessageAsync(Loc.T("The console already runs the latest payload (v{0}).", current), Loc.T("Update Check"));
                    return;
                }

                Log($"⬇️ New payload {tag} found (console: v{current}) — downloading...");
                var elf = await GitHubClient.GetByteArrayAsync(downloadUrl);
                if (elf.Length < 32 * 1024)
                {
                    Log("❌ Downloaded asset is too small to be a payload ELF");
                    await ShowMessageAsync(Loc.T("The downloaded asset doesn't look like a payload ELF."), Loc.T("Update Check"));
                    return;
                }
                string tmp = Path.Combine(Path.GetTempPath(), "ps5_suite_server_update.elf");
                await File.WriteAllBytesAsync(tmp, elf);

                await DeployUpdateElfAsync(tmp);
            }
            catch (Exception ex) { Log($"❌ Update check failed: {ex.Message}"); await ShowMessageAsync(Loc.T("Update check failed:\n{0}", ex.Message), Loc.T("Error")); }
            finally { CheckUpdateButton.IsEnabled = true; }
        }

        // ============================================================
        // APP UPDATE CHECK — runs once at startup. Queries the latest
        // GitHub release tag; if newer than the running build, shows a
        // prompt whose Yes opens the release page. Silent on any failure
        // (offline, rate limit, malformed tag) — never nags.
        // ============================================================
        private async Task CheckForAppUpdateAsync()
        {
            try
            {
                var av = System.Reflection.Assembly.GetExecutingAssembly().GetName().Version;
                var current = new Version(av?.Major ?? 0, av?.Minor ?? 0, av?.Build ?? 0);

                using var resp = await GitHubClient.GetAsync(
                    $"https://api.github.com/repos/{GitHubRepo}/releases/latest");
                if (!resp.IsSuccessStatusCode) return;

                using var doc = JsonDocument.Parse(await resp.Content.ReadAsStringAsync());
                var root = doc.RootElement;
                string tag = root.TryGetProperty("tag_name", out var t) ? t.GetString() ?? "" : "";
                string url = root.TryGetProperty("html_url", out var u) ? u.GetString() ?? "" : "";
                if (string.IsNullOrEmpty(url)) url = $"https://github.com/{GitHubRepo}/releases/latest";
                if (!Version.TryParse(tag.TrimStart('v', 'V'), out var latest)) return;
                if (latest <= current) return;

                Log($"⬆️ New version available: v{latest} (installed: v{current})");
                bool open = await ShowConfirmAsync(
                    Loc.T("A new version of PS5 Suite is available!\n\n") +
                    Loc.T("Latest release: v{0}\nInstalled: v{1}\n\n", latest, current) +
                    Loc.T("Open the download page?"),
                    Loc.T("Update Available"));
                if (open)
                    System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo
                        { FileName = url, UseShellExecute = true });
            }
            catch { /* offline / rate-limited / whatever — never disturb startup */ }
        }

        // ============================================================
        // MOUNT GAMES
        // ============================================================
        private async void MountGamesButton_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            MountGamesButton.IsEnabled = false;
            MountGamesButton.Content = Loc.T("⏳ Mounting...");
            Log("🎮 Mount Games: Starting...");

            try
            {
                // The payload now streams RESP_PROGRESS lines (one per game);
                // show them live so long mounts never look frozen and the read
                // timeout can no longer fire mid-operation.
                int lastProgressCount = -1;
                string? result = await _protocol.MountGamesAsync(onProgress: msg =>
                {
                    int n = Interlocked.Increment(ref lastProgressCount);
                    Dispatcher.UIThread.Post(() =>
                    {
                        MountGamesButton.Content = $"⏳ {msg}";
                        if (n % 5 == 0) Log($"🎮 {msg}");
                    });
                });

                if (result != null)
                {
                    Log("🎮 Mount Games Result:");
                    foreach (var line in result.Split('\n').Where(l => !string.IsNullOrWhiteSpace(l)))
                        Log($"  {line.Trim()}");
                    await ShowMessageAsync(result, Loc.T("Mount Games - Result"));
                }
                else
                {
                    Log("❌ Mount Games: No response from PS5");
                    await ShowMessageAsync(Loc.T("No response from PS5. The connection may have been lost."), Loc.T("Mount Games - Error"));
                }
            }
            catch (Exception ex) { Log($"❌ Mount Games error: {ex.Message}"); await ShowMessageAsync(Loc.T("Error mounting games: {0}", ex.Message), Loc.T("Error")); }
            finally { MountGamesButton.Content = Loc.T("🎮 Mount Games"); MountGamesButton.IsEnabled = _protocol.IsConnected; }
        }

        // ============================================================
        // TRANSFER HISTORY
        // ============================================================
        private async void RetryFailedUpload_Click(object? sender, RoutedEventArgs e)
        {
            if (FailedTransfersListBox.SelectedItem is TransferHistoryItem failedItem)
            {
                bool isUnc = LocalIo.IsUnc(failedItem.LocalPath) && NasManager.HasSession(failedItem.LocalPath);
                bool isFile = isUnc ? NasManager.IsFile(failedItem.LocalPath) : File.Exists(failedItem.LocalPath);
                bool isDir = !isFile && (isUnc ? NasManager.IsDirectory(failedItem.LocalPath) : Directory.Exists(failedItem.LocalPath));
                if (!isFile && !isDir)
                {
                    await ShowMessageAsync(Loc.T("File or folder not found: {0}\n\n(NAS items need an active session — re-add via 🌐 NAS if it was a network path.)", failedItem.LocalPath), Loc.T("Error"));
                    return;
                }
                if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5. Please connect first."), Loc.T("Error")); return; }

                _failedTransfers.Remove(failedItem);
                if (isFile)
                {
                    _localFiles.Add(new LocalFileItem { Name = LocalIo.GetName(failedItem.LocalPath), FullPath = failedItem.LocalPath, Size = LocalIo.GetLength(failedItem.LocalPath), IsDirectory = false, Icon = "📄" });
                }
                else
                {
                    _localFiles.Add(new LocalFileItem { Name = LocalIo.GetName(failedItem.LocalPath), FullPath = failedItem.LocalPath, Size = 0, IsDirectory = true, Icon = "📁" });
                }
                Log($"🔄 Retrying upload: {failedItem.FileName}");
                await ShowMessageAsync(Loc.T("Added {0} back to upload queue. Click 'Upload to PS5' to retry.", failedItem.FileName), Loc.T("Retry Queued"));
            }
            else await ShowMessageAsync(Loc.T("Please select a failed transfer to retry."));
        }

        private async void RemoveFailedTransfer_Click(object? sender, RoutedEventArgs e)
        {
            if (FailedTransfersListBox.SelectedItem is TransferHistoryItem failedItem)
            {
                _failedTransfers.Remove(failedItem);
                Log($"🗑️ Removed from failed transfers: {failedItem.FileName}");
            }
            else await ShowMessageAsync(Loc.T("Please select a failed transfer to remove."));
        }

        private async void ClearTransferHistory_Click(object? sender, RoutedEventArgs e)
        {
            if (await ShowConfirmAsync(Loc.T("Clear all transfer history (completed and failed)?")))
            {
                _completedTransfers.Clear();
                _failedTransfers.Clear();
                Log("🗑️ Transfer history cleared");
            }
        }

        // ============================================================
        // STORAGE
        // ============================================================
        private async void RefreshStorageButton_Click(object? sender, RoutedEventArgs e)
        {
            if (_isRefreshingStorage) return;
            await RefreshStorageInfoAsync();
        }

        private async Task RefreshStorageInfoAsync()
        {
            if (_isRefreshingStorage) return;
            if (string.IsNullOrWhiteSpace(_ps5IpAddress)) { Log("⚠️ Cannot refresh storage info - PS5 IP is not set"); return; }

            try
            {
                _isRefreshingStorage = true;
                Log("💾 Fetching storage info...");
                var storageInfo = await FetchStorageInfoWithFallbackAsync();
                if (storageInfo != null)
                {
                    await Dispatcher.UIThread.InvokeAsync(() =>
                    {
                        StorageInfoPanel.IsVisible = true;
                        TotalCapacityText.Text = storageInfo.TotalGB;
                        RealFreeSpaceText.Text = storageInfo.RealFreeGB;
                        ReservedSpaceText.Text = storageInfo.ReservedGB;
                        MountedGamesText.Text = storageInfo.MountedGamesGB;
                        UserDataText.Text = storageInfo.UserDataGB;
                        ulong totalUsed = storageInfo.MountedGamesSize + storageInfo.UserDataSize;
                        TotalUsedText.Text = PS5StorageInfo.FormatBytes(totalUsed);
                        StorageBar.Set(storageInfo.MountedGamesSize, storageInfo.UserDataSize, storageInfo.ReservedBytes, storageInfo.RealFreeSpace);
                    });
                    Log($"✅ Storage: {storageInfo.RealFreeGB} free of {storageInfo.TotalGB} (path: {storageInfo.StoragePath})");
                }
                else Log("❌ Failed to get storage info");
            }
            catch (Exception ex) { Log($"❌ Storage info error: {ex.Message}"); }
            finally { _isRefreshingStorage = false; }
        }

        // ============================================================
        // KO-FI SUPPORT LINK
        // ============================================================
        private void BuyMeCoffeeButton_Click(object? sender, RoutedEventArgs e)
        {
            try
            {
                System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo { FileName = "https://ko-fi.com/manosmourtzakis", UseShellExecute = true });
                Log("☕ Thank you for your support!");
            }
            catch (Exception ex) { Log($"❌ Failed to open link: {ex.Message}"); }
        }

        // ============================================================
        // SEARCH INDEX
        // ============================================================
        private async void StartIndexButton_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            StartIndexButton.IsEnabled = false;
            IndexStatusText.Text = Loc.T("Index Status: Starting...");
            Log("🔍 Starting index...");
            bool success = await _protocol.StartIndexAsync("/");
            if (success) { Log("✅ Indexing started"); IndexStatusText.Text = Loc.T("Index Status: Indexing..."); await Task.Delay(2000); await RefreshIndexStatus(); }
            else { Log("❌ Failed to start indexing"); IndexStatusText.Text = Loc.T("Index Status: Failed to start"); }
            StartIndexButton.IsEnabled = true;
        }

        private async void RefreshIndexButton_Click(object? sender, RoutedEventArgs e) => await RefreshIndexStatus();

        private async Task RefreshIndexStatus()
        {
            try
            {
                if (!_protocol.IsConnected) { IndexStatusText.Text = Loc.T("Index Status: Not connected"); return; }
                string status = await _protocol.GetIndexStatusAsync();
                IndexStatusText.Text = Loc.T("Index Status: {0}", status);
                Log($"📊 Index status: {status}");
            }
            catch (Exception ex) { Log($"❌ Failed to get index status: {ex.Message}"); }
        }

        private async void SearchInputBox_KeyDown(object? sender, Avalonia.Input.KeyEventArgs e)
        {
            if (e.Key == Avalonia.Input.Key.Enter && sender is TextBox textBox)
            {
                string query = textBox.Text?.Trim() ?? "";
                if (!string.IsNullOrEmpty(query)) await PerformSearch(query);
            }
        }

        private void ClearIndexSearchButton_Click(object? sender, RoutedEventArgs e)
        {
            SearchInputBox.Text = "";
            SearchResultsGrid.ItemsSource = null;
        }

        private async Task PerformSearch(string query)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            Log($"🔍 Searching: {query}");
            SearchResultsGrid.ItemsSource = null;
            var results = await _protocol.SearchIndexAsync(query);
            SearchResultsGrid.ItemsSource = results;
            Log($"✅ Found {results.Length} results");
        }

        private async void SearchResultsGrid_DoubleTapped(object? sender, Avalonia.Input.TappedEventArgs e)
        {
            if (SearchResultsGrid.SelectedItem is SearchResult result)
            {
                string directoryPath = Path.GetDirectoryName(result.Path)?.Replace("\\", "/") ?? "/";
                Log($"📂 Navigating to: {directoryPath}");
                await LoadPS5DirectoryAsync(directoryPath);
                await Task.Delay(100);
                foreach (var item in _ps5FilesFiltered)
                {
                    if (item.Name == result.Name) { PS5FilesListBox.SelectedItem = item; PS5FilesListBox.ScrollIntoView(item); break; }
                }
            }
        }

        // ============================================================
        // FAN CONTROL (etaHEN/Elf Arsenal compatible)
        // ============================================================
        private async void RefreshFanThreshold_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            try
            {
                Log("🌀 Getting fan threshold...");
                var (success, threshold) = await _protocol.GetFanThresholdAsync();
                if (success && threshold > 0)
                {
                    FanCurrentThresholdText.Text = threshold.ToString();
                    // the factory value can lie outside what can be chosen here
                    if (threshold >= FanThresholdSlider.Minimum && threshold <= FanThresholdSlider.Maximum)
                        FanThresholdSlider.Value = threshold;
                    Log($"✅ Fan threshold: {threshold}°C");
                }
                else if (success)
                {
                    FanCurrentThresholdText.Text = Loc.T("auto");
                    Log("🌀 Fan threshold: the console did not report it");
                }
                else
                {
                    FanCurrentThresholdText.Text = "—";
                    Log("❌ Failed to get fan threshold");
                }
            }
            catch (Exception ex) { Log($"❌ Fan error: {ex.Message}"); }
        }

        private async void SetFanThreshold_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            try
            {
                int temp = (int)FanThresholdSlider.Value;
                Log($"🌀 Setting fan threshold to {temp}°C...");
                var (success, message) = await _protocol.SetFanThresholdAsync(temp);
                if (success)
                {
                    FanCurrentThresholdText.Text = temp.ToString();
                    Log($"✅ {message}");
                    await ShowMessageAsync(message, Loc.T("Fan Control"));
                }
                else
                {
                    Log($"❌ Failed: {message}");
                    await ShowMessageAsync(Loc.T("Failed to set fan threshold: {0}", message), Loc.T("Error"));
                }
            }
            catch (Exception ex) { Log($"❌ Fan error: {ex.Message}"); }
        }

        private void FanThresholdSlider_ValueChanged(object? sender, Avalonia.Controls.Primitives.RangeBaseValueChangedEventArgs e)
        {
            if (FanSliderValueText != null)
                FanSliderValueText.Text = $"{(int)e.NewValue}°C";
        }

        private async void FanCool_Click(object? sender, RoutedEventArgs e)
        {
            FanThresholdSlider.Value = 50;
            await SetFanThresholdInternal(50);
        }

        // Balanced is the console's own, factory setting.
        private async void FanBalanced_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            try
            {
                Log("🌀 Restoring the factory fan settings...");
                var (success, threshold, error) = await _protocol.RestoreFanDefaultAsync();
                if (success)
                {
                    FanCurrentThresholdText.Text = threshold > 0 ? threshold.ToString() : Loc.T("auto");
                    if (threshold >= FanThresholdSlider.Minimum && threshold <= FanThresholdSlider.Maximum)
                        FanThresholdSlider.Value = threshold;
                    Log("✅ Fan is back to factory settings" + (threshold > 0 ? $" ({threshold}°C)" : ""));
                }
                else
                {
                    Log($"❌ Failed: {error}");
                    await ShowMessageAsync(Loc.T("Failed to restore the factory settings: {0}", error), Loc.T("Error"));
                }
            }
            catch (Exception ex) { Log($"❌ Fan error: {ex.Message}"); }
        }

        private async void FanQuiet_Click(object? sender, RoutedEventArgs e)
        {
            FanThresholdSlider.Value = 70;
            await SetFanThresholdInternal(70);
        }

        private async Task SetFanThresholdInternal(int temp)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            try
            {
                Log($"🌀 Setting fan threshold to {temp}°C...");
                var (success, message) = await _protocol.SetFanThresholdAsync(temp);
                if (success)
                {
                    FanCurrentThresholdText.Text = temp.ToString();
                    Log($"✅ {message}");
                }
                else
                {
                    Log($"❌ Failed: {message}");
                }
            }
            catch (Exception ex) { Log($"❌ Fan error: {ex.Message}"); }
        }

        // ============================================================
        // POWER & DEVICES (reboot/shutdown, USB drives, controllers)
        // ============================================================
        private async void PowerReboot_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            if (!await ShowConfirmAsync(Loc.T("Reboot the PS5 now?\nThe connection will drop."))) return;
            try
            {
                Log("⚡ Sending reboot...");
                var (success, message) = await _protocol.PowerActionAsync("reboot");
                Log(success ? "✅ Reboot command accepted — console is restarting" : $"❌ Reboot failed: {message}");
            }
            catch (Exception ex) { Log($"❌ Power error: {ex.Message}"); }
        }

        private async void PowerShutdown_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            if (!await ShowConfirmAsync(Loc.T("Shut down the PS5 now?\nThe connection will drop."))) return;
            try
            {
                Log("⚡ Sending shutdown...");
                var (success, message) = await _protocol.PowerActionAsync("shutdown");
                Log(success ? "✅ Shutdown command accepted — console is powering off" : $"❌ Shutdown failed: {message}");
            }
            catch (Exception ex) { Log($"❌ Power error: {ex.Message}"); }
        }

        private readonly List<PS5UsbDrive> _usbDrives = new();

        private async void RefreshUsbDrives_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            try
            {
                Log("🔌 Scanning USB drives...");
                var drives = await _protocol.ListUsbDrivesAsync();
                _usbDrives.Clear();
                _usbDrives.AddRange(drives);
                var items = drives.Select(d =>
                    Loc.T("🔌 {0}   ({1}, {2})   {3} free / {4}", d.MountPath, d.FsType, d.Device, d.FreeGB, d.TotalGB)).ToList();
                UsbDrivesList.ItemsSource = items.Count > 0 ? items : new List<string> { Loc.T("No USB drives mounted") };
                Log(drives.Count > 0 ? $"✅ {drives.Count} USB drive(s)" : "ℹ️ No USB drives mounted");
            }
            catch (Exception ex) { Log($"❌ USB error: {ex.Message}"); }
        }

        private async void BrowseUsbDrive_Click(object? sender, RoutedEventArgs e)
        {
            int idx = UsbDrivesList.SelectedIndex;
            if (idx < 0 || idx >= _usbDrives.Count) { await ShowMessageAsync(Loc.T("Select a USB drive first."), Loc.T("USB")); return; }
            string path = _usbDrives[idx].MountPath;
            Log($"📂 Navigating to {path}");
            _currentPS5Path = path;
            NavFiles.IsChecked = true;
            NavButton_Click(NavFiles, e);
            await LoadPS5DirectoryAsync(path);
        }

        // ScePadControllerInformation: byte 10 connection type, 11 count, 12 connected.
        // ScePadData: 4..7 the two sticks (128 = centre), 8 and 9 the L2 / R2 travel.
        internal static string DescribePad(string infoHex, string stateHex)
        {
            static byte[] Bytes(string hex)
            {
                try { return Convert.FromHexString(hex.Trim()); }
                catch (FormatException) { return Array.Empty<byte>(); }
            }
            byte[] info = Bytes(infoHex), state = Bytes(stateHex);
            if (info.Length < 16) return Loc.T("A controller answers, but it sends no details");
            if (info[12] == 0) return Loc.T("No controller connected");

            string text = Loc.T("Controller connected");
            if (info[10] == 0) text += Loc.T(" to the console");
            else if (info[10] == 2) text += Loc.T(" through Remote Play");
            if (state.Length >= 10)
            {
                static int Tilt(byte v) => Math.Clamp((int)Math.Round((v - 127.5) / 127.5 * 100), -100, 100);
                static int Travel(byte v) => (int)Math.Round(v / 255.0 * 100);
                text += Loc.T("\nLeft stick:  X {0,4}%   Y {1,4}%", Tilt(state[4]), Tilt(state[5])) +
                        Loc.T("\nRight stick: X {0,4}%   Y {1,4}%", Tilt(state[6]), Tilt(state[7])) +
                        $"\nL2 {Travel(state[8])}%   R2 {Travel(state[9])}%";
            }
            return text;
        }

        private async void RefreshPadInfo_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            try
            {
                Log("🎮 Reading controller info...");
                string? info = await _protocol.GetPadInfoAsync();
                if (info == null) { PadInfoText.Text = "—"; Log("❌ Pad info unavailable"); return; }

                var kv = info.Split('\n', StringSplitOptions.RemoveEmptyEntries)
                             .Select(l => l.Split('=', 2))
                             .Where(p => p.Length == 2)
                             .ToDictionary(p => p[0], p => p[1]);

                if (kv.TryGetValue("error", out var err))
                {
                    PadInfoText.Text = $"⚠️ {err}";
                    Log($"🎮 Pad: {err}");
                    return;
                }

                int handle = int.TryParse(kv.GetValueOrDefault("handle", "-1"), out var h) ? h : -1;
                if (handle < 0)
                {
                    PadInfoText.Text = Loc.T("No controller connected");
                    Log($"🎮 No controller connected (handle={handle} init={kv.GetValueOrDefault("init", "?")} user={kv.GetValueOrDefault("user", "?")})");
                    if (kv.TryGetValue("tries", out var tries))
                        Log($"🎮 open attempts: {tries}");
                    return;
                }

                string summary = DescribePad(kv.GetValueOrDefault("infohex", ""),
                    kv.GetValueOrDefault("state", "") == "0" ? kv.GetValueOrDefault("statehex", "") : "");
                PadInfoText.Text = summary;
                Log($"🎮 {summary.Replace('\n', ' ')}");
                // the raw answer, for bug reports
                Log($"🎮 pad raw: info={kv.GetValueOrDefault("info", "?")} state={kv.GetValueOrDefault("state", "?")} " +
                    $"infohex={kv.GetValueOrDefault("infohex", "")} statehex={kv.GetValueOrDefault("statehex", "")}");
            }
            catch (Exception ex) { Log($"❌ Pad error: {ex.Message}"); }
        }

        // ============================================================
        // PKG INSTALL
        // ============================================================
        private async void InstallPkg_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            string pkgPath = PkgPathTextBox.Text?.Trim() ?? "";
            if (string.IsNullOrWhiteSpace(pkgPath))
            {
                await ShowMessageAsync(Loc.T("Please enter a PKG path"), Loc.T("Error"));
                return;
            }

            // Multiple pkgs may be queued: the pickers join them with ';'.
            // Entries can be PS5 paths (/user/...), HTTP URLs, or LOCAL files —
            // local files are uploaded to /user/data/pkg/ first.
            var pkgPaths = pkgPath.Split(';', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
            foreach (var path in pkgPaths) _pkgQueue.Enqueue(path);
            if (_pkgQueueRunning)
            {
                Log($"📦 Added {pkgPaths.Length} PKG(s) to the install queue");
                return;
            }
            await RunPkgQueueAsync();
        }

        // ============================================================
        // PKG INSTALL QUEUE — the console takes one install at a time,
        // so each one is followed to its end before the next starts.
        // ============================================================
        private readonly Queue<string> _pkgQueue = new();
        private bool _pkgQueueRunning;

        private sealed record PkgFailure(string Error, bool CanStage);

        private async Task RunPkgQueueAsync()
        {
            _pkgQueueRunning = true;
            var failed = new List<string>();
            int installed = 0;
            try
            {
                while (_pkgQueue.Count > 0)
                {
                    string path = _pkgQueue.Dequeue();
                    if (!_protocol.IsConnected) { failed.Add(Loc.T("{0}\n  not connected", path)); continue; }
                    PkgInstallProgressBar.Value = 0;
                    var failure = await InstallOnePkgAsync(path);
                    if (failure == null) { installed++; continue; }
                    Log($"❌ PKG install failed: {path} — {failure.Error}");
                    failed.Add($"{path}\n  {failure.Error}");
                }
            }
            catch (Exception ex)
            {
                failed.Add(ex.Message);
                Log($"❌ PKG install error: {ex.Message}");
            }
            finally { _pkgQueueRunning = false; }

            if (failed.Count == 0)
            {
                PkgInstallProgressBar.Value = 100;
                SetPkgStatus(Loc.T("Installed {0} PKG(s)", installed), "#28A745");
                return;
            }
            SetPkgStatus(Loc.T("Installed {0}, failed {1}", installed, failed.Count), "#DC3545");
            await ShowMessageAsync(Loc.T("{0} PKG(s) did not install:\n\n{1}", failed.Count, string.Join("\n\n", failed.Take(5))), Loc.T("PKG install"));
        }

        private void SetPkgStatus(string text, string color)
        {
            PkgInstallStatusText.Text = text;
            PkgInstallStatusText.Foreground = new SolidColorBrush(Avalonia.Media.Color.Parse(color));
        }

        // null = installed
        private async Task<PkgFailure?> InstallOnePkgAsync(string path)
        {
            // (a PC or phone path may start with '/' too, so what decides is
            // whether such a file exists here)
            if (path.Contains("://") || path.StartsWith("/user/") || path.StartsWith("/data/") || !File.Exists(path))
            {
                Log($"📦 Installing PKG: {path}");
                return await InstallAndWaitAsync(path);
            }

            // Local PC file — try stream-install first: we host the file on a
            // small HTTP server and the payload's localhost responder proxies
            // ranged GETs to it, so the console installs on the fly without
            // staging anything to disk. Retail pkgs (FIH magic) skip streaming:
            // the URL-based daemon call refuses their header before fetching a
            // byte, and the local-path fallbacks need a real console path.
            bool isRetail = IsRetailPkg(path);
            string? url = isRetail ? null : await TryServePkgAsync(path);
            if (url != null)
            {
                Log($"📦 Streaming install: {Path.GetFileName(path)} (no staging)");
                var streamed = await InstallAndWaitAsync(url);
                if (streamed == null || !streamed.CanStage) return streamed;
                Log($"⚠️ Stream install failed ({streamed.Error}) — uploading it to the PS5 instead");
            }
            else if (isRetail)
            {
                Log($"📦 Retail-signed PKG detected — uploading to the PS5 for path install");
                Log($"⚠️ The console's installer refuses retail pkgs under k-stuff; only debug-signed (fPKG) packages install");
            }

            string remotePath = "/user/data/pkg/" + Path.GetFileName(path);
            if (!await UploadPkgToPs5Async(path, remotePath))
                return new PkgFailure(Loc.T("upload failed (try again to continue where it stopped)"), false);

            var failure = await InstallAndWaitAsync(remotePath);
            if (failure != null)
            {
                Log($"ℹ️ The uploaded PKG is still on the PS5: {remotePath}");
                return failure;
            }
            try
            {
                if (await _protocol.DeleteFileAsync(remotePath)) Log($"🧹 Staged PKG removed: {Path.GetFileName(remotePath)}");
                else Log($"⚠️ Could not remove staged PKG: {remotePath}");
            }
            catch (Exception ex) { Log($"⚠️ Could not remove staged PKG: {ex.Message}"); }
            return null;
        }

        private async Task<PkgFailure?> InstallAndWaitAsync(string source)
        {
            SetPkgStatus(Loc.T("Starting install..."), "#FFC107");
            var (ok, result) = await _protocol.InstallPkgAsync(source);
            if (!ok && result.Contains("already running"))
            {
                Log("⏳ The PS5 is still installing something — waiting for it to finish");
                await WaitForPkgInstallAsync();
                (ok, result) = await _protocol.InstallPkgAsync(source);
            }
            if (!ok) return new PkgFailure(result, true);
            Log($"✅ PKG install started");
            return await WaitForPkgInstallAsync();
        }

        private async Task<PkgFailure?> WaitForPkgInstallAsync()
        {
            int unanswered = 0;
            while (_protocol.IsConnected)
            {
                await Task.Delay(2000);
                var status = await _protocol.GetPkgInstallStatusAsync();
                SetPkgStatus(status.StatusText, "#FFC107");
                switch (status.State)
                {
                    case PkgInstallState.InProgress:
                        unanswered = 0;
                        PkgInstallProgressBar.Value = status.Progress;
                        break;
                    case PkgInstallState.Done:
                        PkgInstallProgressBar.Value = 100;
                        Log($"✅ PKG installed: {status.ContentId}");
                        return null;
                    case PkgInstallState.Idle:
                        return new PkgFailure(Loc.T("the PS5 no longer reports this install"), false);
                    case PkgInstallState.Error when status.Error.StartsWith("0x"):
                        // 80EE0002/6/7/8: the installer stopped answering, so it
                        // is unknown whether the install is still going
                        bool unclear = status.Error.StartsWith("0x80EE000") && !status.Error.StartsWith("0x80EE0001");
                        return new PkgFailure(status.Error, !unclear);
                    default:            // the question itself went unanswered
                        if (++unanswered >= 10) return new PkgFailure(Loc.T("no status from the PS5: ") + status.Error, false);
                        break;
                }
            }
            return new PkgFailure(Loc.T("connection to the PS5 lost"), false);
        }

        // ============================================================
        // PKG STREAM-INSTALL
        // ============================================================
        private PkgHttpServer? _pkgServer;
        /// <summary>PS5 pkgs start with \x7fFIH; the signed byte at offset 5 is
        /// 0x80 for retail/submitted images and 0x00 for debug-signed (fPKG).
        /// Retail images are rejected by the stock installer daemon on k-stuff
        /// (no HEN-side patches) — fPKGs install fine. Used to warn early and
        /// to skip the streaming path the daemon would refuse anyway.</summary>
        private static bool IsRetailPkg(string path)
        {
            try
            {
                var buf = new byte[8];
                using var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
                if (fs.Read(buf, 0, 8) < 8) return false;
                return buf[0] == 0x7F && buf[1] == (byte)'F' && buf[2] == (byte)'I' &&
                       buf[3] == (byte)'H' && (buf[5] & 0x80) != 0;
            }
            catch { return false; }
        }

        /// <summary>Host a local PKG on the embedded HTTP server; returns the URL the
        /// payload can proxy (http://&lt;pc-ip&gt;:&lt;port&gt;/name.pkg), or null if the
        /// PC address can't be determined or the server fails its own self-test.</summary>
        private async Task<string?> TryServePkgAsync(string localPath)
        {
            // Over Suite Link the console cannot reach this PC: upload instead.
            if (_rpPath.Length > 0) return null;
            var pcIp = _protocol.LocalIp;
            if (string.IsNullOrEmpty(pcIp)) return null;
            _pkgServer ??= new PkgHttpServer { OnRequest = m => Log($"    [pkg-http] {m}") };
            var urlPath = _pkgServer.AddFile(localPath);

            // Self-test: ranged GET on loopback. If our own server can't serve
            // bytes, don't bother the console with the URL — fall back to staging.
            try
            {
                using var hc = new HttpClient { Timeout = TimeSpan.FromSeconds(5) };
                var req = new HttpRequestMessage(HttpMethod.Get, $"http://127.0.0.1:{_pkgServer.Port}{urlPath}");
                req.Headers.Range = new System.Net.Http.Headers.RangeHeaderValue(0, 65535);
                using var resp = await hc.SendAsync(req);
                if ((int)resp.StatusCode != 206 && (int)resp.StatusCode != 200)
                {
                    Log($"⚠️ PKG stream self-test failed ({(int)resp.StatusCode})");
                    return null;
                }
            }
            catch (Exception ex)
            {
                Log($"⚠️ PKG stream self-test failed: {ex.Message}");
                return null;
            }
            return $"http://{pcIp}:{_pkgServer.Port}{urlPath}";
        }



        private async void CheckPkgStatus_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            try
            {
                var status = await _protocol.GetPkgInstallStatusAsync();
                PkgInstallStatusText.Text = status.StatusText;
                PkgInstallProgressBar.Value = status.Progress;
                Log($"📦 PKG status: {status.StatusText}");
            }
            catch (Exception ex) { Log($"❌ PKG status error: {ex.Message}"); }
        }

        private async void BrowsePkgPath_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }

            // Modal PS5 file picker inside the Tools tab — no navigation away.
            var picker = new PkgPickerWindow(_protocol, "/user/data");
            await OverlayDialogs.ShowAsync(picker, stretch: true);
            if (picker.SelectedPaths is { Count: > 0 } paths)
            {
                PkgPathTextBox.Text = string.Join(";", paths);
                Log(paths.Count == 1
                    ? $"📦 PKG selected: {paths[0]}"
                    : $"📦 {paths.Count} PKGs selected (will install in order)");
            }
        }

        // "Browse PC" — pick local .pkg file(s); Install PKG uploads them to
        // /user/data/pkg/ automatically before installing.
        private async void BrowsePcPkg_Click(object? sender, RoutedEventArgs e)
        {
            var topLevel = TopLevel.GetTopLevel(this);
            if (topLevel == null) return;

            var files = await topLevel.StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
            {
                Title = Loc.T("Select PKG file(s) on this PC"),
                AllowMultiple = true,
                FileTypeFilter = new[]
                {
                    new FilePickerFileType(Loc.T("PS5 Packages")) { Patterns = new[] { "*.pkg" } },
                    FilePickerFileTypes.All
                }
            });

            var paths = files.Select(f => f.TryGetLocalPath()).Where(p => p != null).Cast<string>().ToList();
            if (paths.Count > 0)
            {
                PkgPathTextBox.Text = string.Join(";", paths);
                Log(paths.Count == 1
                    ? $"💻 Local PKG selected: {paths[0]} (will upload on install)"
                    : $"💻 {paths.Count} local PKGs selected (will upload + install in order)");
            }
        }

        // Upload a local pkg to the PS5 staging dir with live progress in the PKG panel.
        private async Task<bool> UploadPkgToPs5Async(string localPath, string remotePath)
        {
            try
            {
                Log($"📤 Uploading PKG for install: {Path.GetFileName(localPath)}");
                PkgInstallStatusText.Text = Loc.T("Uploading {0}...", Path.GetFileName(localPath));
                PkgInstallStatusText.Foreground = new SolidColorBrush(Avalonia.Media.Color.Parse("#FFC107"));

                try { await _protocol.CreateDirAsync("/user/data/pkg"); } catch { /* exists */ }

                // InlineProgress keeps reports off the UI thread; throttle the
                // actual UI post to ~10Hz so big PKGs don't flood the dispatcher.
                int pkgCallCount = 0;
                var progress = new InlineProgress<UploadProgress>(p =>
                {
                    if (++pkgCallCount % 8 != 0 && p.BytesSent != p.TotalBytes) return;
                    Dispatcher.UIThread.Post(() =>
                    {
                        if (p.TotalBytes > 0)
                        {
                            PkgInstallProgressBar.Value = (double)p.BytesSent / p.TotalBytes * 100;
                            PkgInstallStatusText.Text = Loc.T("Uploading: {0} / {1}", FileUtils.FormatFileSize(p.BytesSent), FileUtils.FormatFileSize(p.TotalBytes));
                        }
                    });
                });

                bool ok;
                var fileInfo = new FileInfo(localPath);
                if (fileInfo.Length > ChunkThresholdBytes)
                {
                    // Same parallel-chunked upload as the file-transfer path:
                    // N lanes each pwrite() their own byte range of the file.
                    ok = await UploadFileParallelAsync(localPath, remotePath);
                }
                else
                {
                    // Upload on a pooled lane, NOT the shared command socket —
                    // the main connection stays free so fan/status/browse keep
                    // working during the upload (and nothing can interleave bytes
                    // into the chunk stream).
                    PS5Protocol? lane = await AcquireUploadConnectionAsync();
                    ok = false;
                    try
                    {
                        ok = await lane.UploadFileAsync(localPath, remotePath, progress);
                    }
                    finally
                    {
                        if (lane.IsConnected) ReleaseUploadConnection(lane); else DestroyConnection(lane);
                    }
                }
                if (!ok)
                {
                    // large ones keep what arrived under a temporary name (resume);
                    // a small one would just sit there half written
                    if (fileInfo.Length <= ChunkThresholdBytes)
                    {
                        try { await _protocol.DeleteFileAsync(remotePath); } catch { }
                    }
                    PkgInstallStatusText.Text = Loc.T("Upload failed");
                    PkgInstallStatusText.Foreground = new SolidColorBrush(Avalonia.Media.Color.Parse("#DC3545"));
                    Log($"❌ PKG upload failed: {Path.GetFileName(localPath)}");
                    return false;
                }

                Log("✅ PKG uploaded, starting install...");
                PkgInstallProgressBar.Value = 0;
                return true;
            }
            catch (Exception ex)
            {
                PkgInstallStatusText.Text = Loc.T("Error: {0}", ex.Message);
                Log($"❌ Upload error: {ex.Message}");
                return false;
            }
        }

        // Parallel-chunked single-file upload — same worker pattern the main
        // file-transfer path uses, resumable the same way: each lane pwrite()s
        // its own byte range, so a multi-GB PKG saturates the link.
        private async Task<bool> UploadFileParallelAsync(string localPath, string remotePath)
        {
            string fileName = Path.GetFileName(localPath);
            long total = new FileInfo(localPath).Length;
            int lanes = total >= HugeFileThresholdBytes ? MaxParallelChunksForHugeFile : MaxParallelChunksForLargeFile;

            using var upload = await ResumableUpload.OpenAsync(_protocol, localPath, remotePath, total, lanes);
            var pending = Enumerable.Range(0, upload.ChunkCount).Where(i => !upload.IsDone(i)).ToList();
            int workerCount = Math.Min(pending.Count, lanes);

            var chunkBytes = new ConcurrentDictionary<long, long>();
            for (int i = 0; i < upload.ChunkCount; i++)
                if (upload.IsDone(i)) chunkBytes[upload.Chunk(i).Offset] = upload.Chunk(i).Size;
            if (upload.DoneBytes > 0)
                Log($"⏩ Resuming {fileName}: {FileUtils.FormatFileSize(upload.DoneBytes)} of {FileUtils.FormatFileSize(total)} already on the PS5");
            else
                Log($"⬆️ Uploading {fileName} chunked: {workerCount} lanes");

            long lastUiPost = 0;
            int next = -1;
            Exception? workerError = null;
            // Piece 0 creates the file; the others wait for it.
            var headSettled = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            if (pending.Count == 0 || pending[0] != 0) headSettled.TrySetResult();

            var workers = new List<Task>(workerCount);
            for (int wid = 0; wid < workerCount; wid++) workers.Add(RunWorker());
            await Task.WhenAll(workers);
            if (_protocol.SingleLink) await _protocol.ReopenAsync(onlyIfClosed: true);
            if (workerError == null && !await upload.CompleteAsync(_protocol))
                workerError = new Exception(Loc.T("it could not be renamed on the PS5"));
            if (workerError != null) { Log($"❌ {workerError.Message}"); return false; }
            return true;

            async Task RunWorker()
            {
                PS5Protocol? wConn = null;
                try
                {
                    wConn = await AcquireUploadConnectionAsync();
                    while (true)
                    {
                        int at = Interlocked.Increment(ref next);
                        if (at >= pending.Count || workerError != null) break;
                        int ci = pending[at];
                        if (ci > 0) await headSettled.Task;
                        if (workerError != null) break;
                        try
                        {
                            var (offset, size) = upload.Chunk(ci);
                            var prog = new InlineProgress<UploadProgress>(p =>
                            {
                                long sent = p.BytesSent - offset;
                                if (sent < 0) sent = 0; if (sent > size) sent = size;
                                chunkBytes[offset] = sent;
                                long now = Environment.TickCount64;
                                if (now - lastUiPost < 200 && sent != size) return;
                                Interlocked.Exchange(ref lastUiPost, now);
                                long agg = chunkBytes.Values.Sum();
                                Dispatcher.UIThread.Post(() =>
                                {
                                    PkgInstallProgressBar.Value = (double)agg / total * 100;
                                    PkgInstallStatusText.Text = Loc.T("Uploading: {0} / {1}", FileUtils.FormatFileSize(agg), FileUtils.FormatFileSize(total));
                                });
                            });
                            Action? opened = ci == 0 ? () => headSettled.TrySetResult() : null;
                            bool ok = await wConn.UploadFileAsync(localPath, upload.PartPath, prog, default, offset, size, opened);
                            if (ok) upload.MarkDone(ci);
                            else
                            {
                                Interlocked.CompareExchange(ref workerError, new Exception($"Chunk {ci + 1}/{upload.ChunkCount} failed: {wConn.LastError}"), null);
                                wConn.Disconnect();   // it may be left mid-transfer: never reuse it
                            }
                        }
                        catch (Exception ex) { Interlocked.CompareExchange(ref workerError, ex, null); throw; }
                        finally { if (ci == 0) headSettled.TrySetResult(); }
                    }
                }
                catch (Exception ex) { Interlocked.CompareExchange(ref workerError, ex, null); }
                finally { if (wConn != null) { if (wConn.IsConnected) ReleaseUploadConnection(wConn); else DestroyConnection(wConn); } }
            }
        }
        // Right-click a local .pkg in the Local Files list: uploads it to the
        // PS5 and starts the install in one shot.
        private async void InstallLocalPkgMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            if (LocalFilesListBox.SelectedItem is not LocalFileItem item) return;
            if (item.IsDirectory || !item.Name.EndsWith(".pkg", StringComparison.OrdinalIgnoreCase))
            {
                await ShowMessageAsync(Loc.T("Please select a .pkg file."), Loc.T("Install PKG"));
                return;
            }
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }

            string remotePath = "/user/data/pkg/" + item.Name;
            if (!await ShowConfirmAsync(Loc.T("Upload and install this PKG?\n\n{0}\n({1})\n\n→ {2}", item.FullPath, item.SizeFormatted, remotePath)))
                return;

            NavTools.IsChecked = true;
            NavButton_Click(NavTools, e);
            if (!await UploadPkgToPs5Async(item.FullPath, remotePath)) return;

            PkgPathTextBox.Text = remotePath;
            InstallPkg_Click(this, new RoutedEventArgs());
        }

        private void RemoveLocalFileMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            var selected = LocalFilesListBox.SelectedItems?.Cast<LocalFileItem>().ToList();
            if (selected == null) return;
            foreach (var f in selected) _localFiles.Remove(f);
        }

        /// Right-click a NAS item → close its SMB session (logoff + disconnect).
        /// Local paths just get a nudge — nothing to disconnect.
        private void DisconnectNasMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            var selected = LocalFilesListBox.SelectedItems?.Cast<LocalFileItem>().ToList();
            string? target = selected?.Select(f => f.FullPath).FirstOrDefault(LocalIo.IsUnc)
                ?? (_localBrowsePath != null && LocalIo.IsUnc(_localBrowsePath) ? _localBrowsePath : null);
            if (target == null)
            {
                Log("ℹ️ No NAS item selected — nothing to disconnect");
                return;
            }
            if (NasManager.Disconnect(target))
            {
                Log($"🔌 NAS session closed: {NasManager.ShareRoot(target)}");
                if (_localBrowsePath != null) ExitLocalBrowse();
            }
            else Log("ℹ️ No active SMB session for that share");
        }

        // ============================================================
        // FPKG CONVERSION (LibProsperoPkg)
        // ============================================================
        private string? _fpkgSourceFolder = null;

        private async void BrowseFpkgSource_Click(object? sender, RoutedEventArgs e)
        {
            var topLevel = TopLevel.GetTopLevel(this);
            if (topLevel == null) return;
            
            var folders = await topLevel.StorageProvider.OpenFolderPickerAsync(new FolderPickerOpenOptions 
            { 
                Title = Loc.T("Select decrypted game folder (must contain sce_sys/)") 
            });
            
            if (folders.Count > 0)
            {
                var path = folders[0].TryGetLocalPath();
                if (path != null)
                {
                    // Check if folder contains sce_sys
                    string sceSysPath = Path.Combine(path, "sce_sys");
                    if (!Directory.Exists(sceSysPath))
                    {
                        await ShowMessageAsync(
                            Loc.T("The selected folder does not contain 'sce_sys' directory.\n\n") +
                            Loc.T("Please select a decrypted game folder with the proper structure."),
                            Loc.T("Invalid Folder"));
                        return;
                    }
                    
                    _fpkgSourceFolder = path;
                    FpkgSourcePathTextBox.Text = path;
                    Log($"📂 FPKG source: {path}");

                    // Prefer the game's own identity from sce_sys/param.json — the CNT
                    // content-id must match it or the console installer rejects the pkg.
                    string paramPath = Path.Combine(path, "sce_sys", "param.json");
                    bool filledFromParam = false;
                    if (File.Exists(paramPath))
                    {
                        try
                        {
                            using var doc = System.Text.Json.JsonDocument.Parse(File.ReadAllText(paramPath));
                            var root = doc.RootElement;
                            if (root.TryGetProperty("contentId", out var cid) &&
                                !string.IsNullOrWhiteSpace(cid.GetString()))
                            {
                                FpkgContentIdTextBox.Text = cid.GetString();
                                filledFromParam = true;
                            }
                            if (root.TryGetProperty("titleId", out var tid) &&
                                !string.IsNullOrWhiteSpace(tid.GetString()))
                                FpkgTitleIdTextBox.Text = tid.GetString();
                            if (root.TryGetProperty("contentVersion", out var cv) &&
                                !string.IsNullOrWhiteSpace(cv.GetString()))
                                FpkgVersionTextBox.Text = cv.GetString();
                            if (root.TryGetProperty("localizedParameters", out var lp) &&
                                lp.TryGetProperty("en-US", out var en) &&
                                en.TryGetProperty("titleName", out var tn) &&
                                !string.IsNullOrWhiteSpace(tn.GetString()))
                                FpkgTitleTextBox.Text = tn.GetString();
                        }
                        catch { /* malformed param.json — fall back to folder-name guess */ }
                    }
                    if (filledFromParam)
                        Log("📋 Identity auto-filled from param.json");

                    // Fallback: title ID from folder name
                    string folderName = Path.GetFileName(path);
                    if (!filledFromParam && (folderName.StartsWith("PPSA") || folderName.StartsWith("CUSA")))
                    {
                        FpkgTitleIdTextBox.Text = folderName.Substring(0, Math.Min(9, folderName.Length));
                    }
                }
            }
        }

        private async void ConvertFpkg_Click(object? sender, RoutedEventArgs e)
        {
            if (string.IsNullOrEmpty(_fpkgSourceFolder) || !Directory.Exists(_fpkgSourceFolder))
            {
                await ShowMessageAsync(Loc.T("Please select a valid source folder first"), Loc.T("Error"));
                return;
            }

            string contentId = FpkgContentIdTextBox.Text?.Trim() ?? "";
            string titleId = FpkgTitleIdTextBox.Text?.Trim() ?? "";
            string title = FpkgTitleTextBox.Text?.Trim() ?? "Homebrew App";
            string version = FpkgVersionTextBox.Text?.Trim() ?? "01.00";
            bool fakeSign = FpkgFakeSignCheckBox.IsChecked == true;

            if (string.IsNullOrWhiteSpace(contentId) || string.IsNullOrWhiteSpace(titleId))
            {
                await ShowMessageAsync(Loc.T("Please fill in Content ID and Title ID"), Loc.T("Error"));
                return;
            }

            ConvertFpkgButton.IsEnabled = false;
            FpkgProgressBar.IsVisible = true;
            FpkgProgressBar.Value = 0;
            FpkgStatusText.Text = Loc.T("Starting conversion...");

            try
            {
                Log($"🔄 Converting to FPKG: {_fpkgSourceFolder}");
                
                // Select output folder
                var topLevel = TopLevel.GetTopLevel(this);
                if (topLevel == null) return;
                
                var outputFolder = await topLevel.StorageProvider.OpenFolderPickerAsync(new FolderPickerOpenOptions 
                { 
                    Title = Loc.T("Select output folder for PKG") 
                });
                
                if (outputFolder.Count == 0 || outputFolder[0].TryGetLocalPath() == null)
                {
                    FpkgStatusText.Text = Loc.T("Conversion cancelled");
                    return;
                }
                
                string outputPath = outputFolder[0].TryGetLocalPath()!;
                
                // Build options
                var options = new LibProsperoPkg.ProsperoBuildOptions
                {
                    Mode = LibProsperoPkg.ProsperoPackageMode.Application,
                    OutputFormat = LibProsperoPkg.ProsperoOutputFormat.DebugImage,
                    SourceFolder = _fpkgSourceFolder,
                    OutputFolder = outputPath,
                    ContentId = contentId,
                    TitleId = titleId,
                    Title = title,
                    Version = version,
                    FakeSignSelfModules = fakeSign,
                    ApplicationType = LibProsperoPkg.ProsperoApplicationType.FreemiumApp
                };

                FpkgStatusText.Text = Loc.T("Building package...");
                FpkgProgressBar.Value = 25;
                
                // Build the package
                var result = await Task.Run(() => LibProsperoPkg.ProsperoPackageBuilder.Build(options, msg => 
                {
                    Dispatcher.UIThread.Post(() => 
                    {
                        FpkgStatusText.Text = msg;
                        Log($"📦 {msg}");
                    });
                }));

                FpkgProgressBar.Value = 100;
                
                if (result != null && !string.IsNullOrEmpty(result.OutputPath))
                {
                    FpkgStatusText.Text = Loc.T("✅ Success! PKG created: {0}", result.OutputPath);
                    Log($"✅ FPKG created: {result.OutputPath}");
                    await ShowMessageAsync(Loc.T("FPKG created successfully!\n\n{0}", result.OutputPath), Loc.T("Conversion Complete"));
                }
                else
                {
                    FpkgStatusText.Text = Loc.T("❌ Conversion failed");
                    Log("❌ FPKG conversion failed");
                }
            }
            catch (Exception ex)
            {
                FpkgStatusText.Text = Loc.T("❌ Error: {0}", ex.Message);
                Log($"❌ FPKG error: {ex.Message}");
                await ShowMessageAsync(Loc.T("FPKG conversion failed: {0}", ex.Message), Loc.T("Error"));
            }
            finally
            {
                ConvertFpkgButton.IsEnabled = true;
                FpkgProgressBar.IsVisible = false;
            }
        }

        // ============================================================
        // LIGHT BAR / VIBRATION / NOTIFY / LED / BEEPER
        // ============================================================
        private async void LightBar_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            string rgb = (sender as Control)?.Tag as string ?? "0,0,255";
            try
            {
                var (success, message) = await _protocol.PadActionAsync($"lightbar|{rgb}");
                Log(success ? $"🎨 Light bar set ({rgb})" : $"❌ Light bar: {message}");
            }
            catch (Exception ex) { Log($"❌ Light bar error: {ex.Message}"); }
        }

        private async void SendNotify_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            string text = NotifyTextBox.Text?.Trim() ?? "";
            if (string.IsNullOrWhiteSpace(text)) { await ShowMessageAsync(Loc.T("Type a notification message first."), Loc.T("Notify")); return; }
            try
            {
                var (success, message) = await _protocol.NotifyAsync(text);
                Log(success ? $"🔔 Notification sent: \"{text}\"" : $"❌ Notify failed: {message}");
            }
            catch (Exception ex) { Log($"❌ Notify error: {ex.Message}"); }
        }

        private async void LedDim_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            string level = (sender as Control)?.Tag as string ?? "0";
            try
            {
                var (success, message) = await _protocol.IccControlAsync($"led|{level}");
                Log(success ? $"💡 LED brightness set" : $"❌ LED: {message}");
            }
            catch (Exception ex) { Log($"❌ LED error: {ex.Message}"); }
        }

        private async void LedColor_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            string bwo = (sender as Control)?.Tag as string ?? "0,255,0";
            try
            {
                var (success, message) = await _protocol.IccControlAsync($"ledcolor|{bwo}");
                Log(success ? $"💡 LED color set" : $"❌ LED color: {message}");
            }
            catch (Exception ex) { Log($"❌ LED color error: {ex.Message}"); }
        }

        private async void LedEffect_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            string label = ((LedEffectCombo.SelectedItem as ComboBoxItem)?.Tag as string) ?? "white";
            // ComboBox display text may carry a description suffix — take the
            // first token, which is always the preset name.
            string name = label.Split(' ')[0];
            try
            {
                var (success, message) = await _protocol.IccControlAsync($"ledeffect|{name}");
                Log(success ? $"✨ LED effect: {name}" : $"❌ LED effect: {message}");
            }
            catch (Exception ex) { Log($"❌ LED effect error: {ex.Message}"); }
        }

        private async void Buzzer_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            string type = (sender as Control)?.Tag as string ?? "1";
            try
            {
                var (success, message) = await _protocol.IccControlAsync($"buzzer|{type}");
                Log(success ? "🔊 Beep!" : $"❌ Beeper: {message}");
            }
            catch (Exception ex) { Log($"❌ Beeper error: {ex.Message}"); }
        }

        private async void BuzzerVol_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            string level = (sender as Control)?.Tag as string ?? "0";
            try
            {
                var (success, message) = await _protocol.IccControlAsync($"buzzervol|{level}");
                Log(success ? "🔊 Beeper volume set" : $"❌ Beeper volume: {message}");
            }
            catch (Exception ex) { Log($"❌ Beeper volume error: {ex.Message}"); }
        }

        private async void BuzzerMute_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { await ShowMessageAsync(Loc.T("Not connected to PS5"), Loc.T("Error")); return; }
            string mute = (sender as Control)?.Tag as string ?? "1";
            try
            {
                var (success, message) = await _protocol.IccControlAsync($"buzzermute|{mute}");
                Log(success ? (mute == "1" ? "🔇 Beeper muted" : "🔊 Beeper unmuted") : $"❌ Beeper mute: {message}");
            }
            catch (Exception ex) { Log($"❌ Beeper mute error: {ex.Message}"); }
        }

        private static readonly HttpClient _storeHttp = CreateStoreHttp();
        private static HttpClient CreateStoreHttp()
        {
            var h = new HttpClient { Timeout = TimeSpan.FromSeconds(20) };
            h.DefaultRequestHeaders.UserAgent.ParseAdd(
                "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36");
            h.DefaultRequestHeaders.Accept.ParseAdd(
                "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8");
            h.DefaultRequestHeaders.AcceptLanguage.ParseAdd("en-US,en;q=0.9");
            return h;
        }




        // Downloads carry no client timeout — 60MB+ streams would trip the
        // 20s catalog limit; we bound them with our own cancellation instead.
        private static readonly HttpClient _storeDl = CreateStoreDl();
        private static HttpClient CreateStoreDl()
        {
            var h = new HttpClient { Timeout = Timeout.InfiniteTimeSpan };
            h.DefaultRequestHeaders.UserAgent.ParseAdd(
                "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36");
            return h;
        }
    }
}
