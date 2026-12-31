using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Media;
using Avalonia.Platform.Storage;
using Avalonia.Threading;

namespace PS5Suite
{
    public partial class MainWindow
    {
        // ============================================================
        // SETTINGS
        // ============================================================
        // Android has no writable working folder.
        private static string SettingsFile => OperatingSystem.IsAndroid()
            ? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "PS5Suite", "ps5suite_settings.json")
            : "ps5suite_settings.json";

        private void LoadSettings()
        {
            try
            {
                string settingsFile = SettingsFile;
                if (File.Exists(settingsFile))
                {
                    string json = File.ReadAllText(settingsFile);
                    var settings = System.Text.Json.JsonSerializer.Deserialize<Dictionary<string, object>>(json);
                    if (settings != null)
                    {
                        if (settings.ContainsKey("AutoSendPayload"))
                            _autoSendPayload = settings["AutoSendPayload"].ToString() == "True";
                        if (settings.ContainsKey("PayloadPath"))
                            _payloadPath = settings["PayloadPath"].ToString() ?? "";
                        if (settings.ContainsKey("PayloadPort"))
                            int.TryParse(settings["PayloadPort"].ToString(), out _payloadPort);
                        if (settings.ContainsKey("ClassicUi"))
                            _classicUi = settings["ClassicUi"].ToString() == "True";
                        if (settings.ContainsKey("Language"))
                            _language = settings["Language"].ToString() ?? "";
                        if (settings.ContainsKey("RpQuality"))
                            ChiakiStreamSession.Quality = settings["RpQuality"].ToString() ?? "auto";
                        if (settings.ContainsKey("RpHevc"))
                            ChiakiStreamSession.PreferHevc = settings["RpHevc"].ToString() == "True";
                        if (settings.ContainsKey("RpVibration"))
                            ChiakiStreamSession.Vibration = settings["RpVibration"].ToString() == "True";
                    }
                }
            }
            catch (Exception ex) { Log($"⚠️ Failed to load settings: {ex.Message}"); }
        }

        private void SaveSettings()
        {
            try
            {
                string settingsFile = SettingsFile;
                if (Path.GetDirectoryName(settingsFile) is { Length: > 0 } folder) Directory.CreateDirectory(folder);
                var settings = new Dictionary<string, object>
                {
                    ["AutoSendPayload"] = _autoSendPayload,
                    ["PayloadPath"] = _payloadPath,
                    ["PayloadPort"] = _payloadPort,
                    ["ClassicUi"] = _classicUi,
                    ["Language"] = _language,
                    ["RpQuality"] = ChiakiStreamSession.Quality,
                    ["RpHevc"] = ChiakiStreamSession.PreferHevc,
                    ["RpVibration"] = ChiakiStreamSession.Vibration
                };
                string json = System.Text.Json.JsonSerializer.Serialize(settings, new System.Text.Json.JsonSerializerOptions { WriteIndented = true });
                File.WriteAllText(settingsFile, json);
            }
            catch (Exception ex) { Log($"⚠️ Failed to save settings: {ex.Message}"); }
        }

        // ============================================================
        // CONNECTION
        // ============================================================
        private async Task AutoSendPayloadOnStartup()
        {
            await Task.Delay(1000);
            if (string.IsNullOrEmpty(_ps5IpAddress)) { Log("⚠️ Auto-send payload: No PS5 IP address configured"); return; }
            if (string.IsNullOrEmpty(_payloadPath) || !File.Exists(_payloadPath)) { Log("⚠️ Auto-send payload: Payload file not found"); return; }

            Log($"📤 Auto-sending payload to {_ps5IpAddress}:{_payloadPort}...");
            var progress = new InlineProgress<long>(bytes => { });
            bool success = await PS5Protocol.SendPayloadAsync(_ps5IpAddress, _payloadPath, _payloadPort, progress);
            if (success)
            {
                Log($"✅ Payload sent successfully ({new FileInfo(_payloadPath).Length} bytes)");
                await Task.Delay(2000);
                await ConnectToPS5Async();
            }
            else
                Log("❌ Failed to send payload");
        }

        // The dot and caption at the top of the sidebar (and in the 3D header) follow the
        // real link, however it was opened or lost.
        private void InitConnectionStatus()
        {
            bool shown = false;
            var timer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
            timer.Tick += (_, _) =>
            {
                bool connected = _protocol.IsConnected;
                if (connected == shown) return;
                shown = connected;
                ConnectionStatusText.Text = connected ? Loc.T("Connected") : Loc.T("Disconnected");
                ConnectionIndicator.Fill = new SolidColorBrush(Color.Parse(connected ? "#28C76F" : "#DC3545"));
            };
            timer.Start();
        }

        private async Task ConnectToPS5Async()
        {
            if (await _protocol.ConnectAsync(_ps5IpAddress, _ps5Port))
            {
                Log("✅ Connected to PS5 successfully");
                await Dispatcher.UIThread.InvokeAsync(() =>
                {
                    ConnectButton.Content = Loc.T("🟢 Disconnect");
                    ConnectButton.Background = new SolidColorBrush(Colors.Green);
                    UploadButton.IsEnabled = true;
                    MountGamesButton.IsEnabled = true;
                });
                await LoadPS5DirectoryAsync(_currentPS5Path);
                await RpSyncLinkKeyAsync();
            }
            else
                Log("❌ Failed to connect to PS5");
        }

        private CancellationTokenSource? _connectCts;
        private bool _connecting;

        private async void AutoDetectButton_Click(object? sender, RoutedEventArgs e)
        {
            Log("🔍 Auto-discovering PS5 on the network...");
            AutoDetectButton.IsEnabled = false;
            try
            {
                var found = await PS5Protocol.DiscoverPS5Async(3000);
                if (found == null)
                {
                    Log("❌ No PS5 answered — is the payload running?");
                    await ShowMessageAsync(Loc.T("No PS5 found on the network.\nMake sure the payload is running."), Loc.T("Auto-Discovery"));
                    return;
                }
                IpAddressTextBox.Text = found.Value.ip;
                _ps5Port = found.Value.port;
                Log($"🔍 Found PS5 at {found.Value.ip}:{found.Value.port}");
            }
            catch (Exception ex) { Log($"❌ Discovery failed: {ex.Message}"); }
            finally { AutoDetectButton.IsEnabled = true; }
        }

        private async void ConnectButton_Click(object? sender, RoutedEventArgs e)
        {
            // While a connect attempt is running the button becomes Cancel
            if (_connecting)
            {
                Log("⏹ Connect cancelled by user");
                _connectCts?.Cancel();
                return;
            }

            string ipAddress = IpAddressTextBox.Text?.Trim() ?? "";

            // Empty IP => auto-discover: broadcast a UDP probe; the running
            // payload answers with its IP + actual bound port.
            if (string.IsNullOrEmpty(ipAddress) && !_protocol.IsConnected)
            {
                Log("🔍 Auto-discovering PS5 on the network...");
                try
                {
                    var found = await PS5Protocol.DiscoverPS5Async(2500);
                    if (found == null)
                    {
                        Log("❌ No PS5 answered the discovery probe");
                        await ShowMessageAsync(Loc.T("No PS5 found on the network.\nMake sure the payload is running, or enter the IP manually."), Loc.T("Auto-Discovery"));
                        return;
                    }
                    ipAddress = found.Value.ip;
                    _ps5Port = found.Value.port;
                    Log($"🔍 Found PS5 at {ipAddress}:{found.Value.port}");
                    await Dispatcher.UIThread.InvokeAsync(() => IpAddressTextBox.Text = ipAddress);
                }
                catch (Exception ex)
                {
                    Log($"❌ Discovery failed: {ex.Message}");
                    await ShowMessageAsync(Loc.T("Discovery failed:\n{0}", ex.Message), Loc.T("Auto-Discovery"));
                    return;
                }
            }

            _ps5IpAddress = ipAddress;

            if (_protocol.IsConnected)
            {
                ConnectButton.IsEnabled = false;
                Log("🔌 Disconnecting from PS5...");
                StopHwAutoRefresh();
                _protocol.Disconnect();
                RpClosePaths();
                _shellActive = false;
                _shellCurrentDir = "/data";

                await Dispatcher.UIThread.InvokeAsync(() =>
                {
                    ConnectButton.Content = Loc.T("🔴 Disconnected");
                    ConnectButton.Background = new SolidColorBrush(Colors.DarkRed);
                    UploadButton.IsEnabled = false;
                    MountGamesButton.IsEnabled = false;
                    _ps5Files.Clear();
                });
                Log("✅ Disconnected from PS5");

                await Task.Delay(1000);
                await Dispatcher.UIThread.InvokeAsync(() =>
                {
                    ConnectButton.Content = Loc.T("🔵 Connect");
                    ConnectButton.Background = new SolidColorBrush(Color.FromRgb(0, 122, 204));
                });
                ConnectButton.IsEnabled = true;
            }
            else
            {
                Log($"Connecting to PS5 at {ipAddress}...");
                RpClosePaths();   // a direct connect replaces any Suite Link path
                _connecting = true;
                _connectCts = new CancellationTokenSource();
                await Dispatcher.UIThread.InvokeAsync(() =>
                {
                    ConnectButton.Content = Loc.T("⏹ Cancel");
                    ConnectButton.Background = new SolidColorBrush(Colors.DarkOrange);
                });
                try
                {
                    if (await _protocol.ConnectAsync(ipAddress, _ps5Port, _connectCts.Token))
                    {
                        Log("✅ Connected to PS5 successfully");
                        await Dispatcher.UIThread.InvokeAsync(() =>
                        {
                            ConnectButton.Content = Loc.T("🟢 Disconnect");
                            ConnectButton.Background = new SolidColorBrush(Colors.DarkGreen);
                            UploadButton.IsEnabled = true;
                            MountGamesButton.IsEnabled = true;
                        });
                        await OpenShellAsync();
                        await LoadPS5DirectoryAsync(_currentPS5Path);
                        await RefreshStorageInfoAsync();
                        await RpSyncLinkKeyAsync();
                    }
                    else
                    {
                        Log("❌ Failed to connect to PS5");
                        await ShowMessageAsync(Loc.T("Failed to connect to PS5. Make sure the payload is running."), Loc.T("Connection Error"));
                    }
                }
                catch (OperationCanceledException)
                {
                    Log("⏹ Connect cancelled");
                }
                finally
                {
                    _connecting = false;
                    _connectCts?.Dispose();
                    _connectCts = null;
                    bool stillConnected = _protocol.IsConnected;
                    await Dispatcher.UIThread.InvokeAsync(() =>
                    {
                        if (!stillConnected)
                        {
                            ConnectButton.Content = Loc.T("🔵 Connect");
                            ConnectButton.Background = new SolidColorBrush(Color.FromRgb(0, 122, 204));
                        }
                    });
                }
            }
        }

        // ============================================================
        // PS5 DIRECTORY BROWSING
        // ============================================================
        private async Task LoadPS5DirectoryAsync(string path)
        {
            try
            {
                if (!_protocol.IsConnected)
                {
                    Log($"⚠️ Connection lost (LastError: {_protocol.LastError}), reconnecting...");
                    if (!await ReconnectMainAsync())
                    {
                        await ShowMessageAsync(Loc.T("Failed to reconnect to PS5"), Loc.T("Connection Error"));
                        return;
                    }
                    Log("✅ Reconnected successfully");
                }
                var sw = System.Diagnostics.Stopwatch.StartNew();
                _currentPS5Path = path;
                CurrentPathTextBox.Text = path;

                var entries = await _protocol.ListDirAsync(path);
                Log($"🔍 DEBUG: ListDir returned {entries.Count()} entries for path: {path}");
                foreach (var entry in entries.Take(5))
                    Log($"  - {(entry.IsDirectory ? "📁" : "📄")} {entry.Name} ({entry.Size} bytes)");
                if (entries.Count() > 5)
                    Log($"  ... and {entries.Count() - 5} more");

                var items = new List<PS5FileItem>();
                if (path != "/")
                {
                    string? parentPath = Path.GetDirectoryName(path);
                    if (string.IsNullOrEmpty(parentPath)) parentPath = "/";
                    else parentPath = parentPath.Replace("\\", "/");
                    items.Add(new PS5FileItem { Name = "..", FullPath = parentPath, Icon = "📁", IsDirectory = true, Size = 0 });
                }

                foreach (var entry in entries)
                {
                    items.Add(new PS5FileItem
                    {
                        Name = entry.Name,
                        IsDirectory = entry.IsDirectory,
                        Size = entry.Size,
                        Timestamp = entry.Timestamp,
                        Permissions = entry.Permissions,
                        FullPath = $"{path}/{entry.Name}".Replace("//", "/"),
                        Icon = entry.IsDirectory ? "📁" : "📄"
                    });
                }

                // Sort: directories first, then by selected sort mode
                IOrderedEnumerable<PS5FileItem> sortedItems;
                switch (_currentSortMode)
                {
                    case SortMode.Size:
                        sortedItems = items.OrderBy(i => i.Name == ".." ? -1 : 0)
                            .ThenBy(i => i.IsDirectory ? 0 : 1)
                            .ThenByDescending(i => i.Size);
                        break;
                    case SortMode.Date:
                        sortedItems = items.OrderBy(i => i.Name == ".." ? -1 : 0)
                            .ThenBy(i => i.IsDirectory ? 0 : 1)
                            .ThenByDescending(i => i.Timestamp);
                        break;
                    default:
                        sortedItems = items.OrderBy(i => i.Name == ".." ? -1 : 0)
                            .ThenBy(i => i.IsDirectory ? 0 : 1)
                            .ThenBy(i => i.Name, StringComparer.OrdinalIgnoreCase);
                        break;
                }

                _ps5Files.Clear();
                foreach (var item in sortedItems) _ps5Files.Add(item);

                var t4 = sw.ElapsedMilliseconds;
                Log("📂 Loaded " + entries.Count().ToString() + " items (Total: " + t4.ToString() + "ms)");
                ApplySearchFilter();
            }
            catch (Exception ex)
            {
                if (_protocol.IsConnected)
                {
                    Log($"❌ Failed to load directory: {ex.Message}");
                    await ShowMessageAsync(Loc.T("Failed to load directory: {0}", ex.Message), Loc.T("Error"));
                }
            }
        }

        private void ApplySearchFilter()
        {
            _ps5FilesFiltered.Clear();
            if (string.IsNullOrWhiteSpace(_searchQuery))
            {
                foreach (var file in _ps5Files) _ps5FilesFiltered.Add(file);
            }
            else
            {
                string query = _searchQuery.ToLower();
                foreach (var file in _ps5Files)
                    if (file.Name.ToLower().Contains(query))
                        _ps5FilesFiltered.Add(file);
            }
        }

        // ============================================================
        // LOCAL FILES
        // ============================================================
        private async void BrowseFilesButton_Click(object? sender, RoutedEventArgs e)
        {
            var topLevel = TopLevel.GetTopLevel(this);
            if (topLevel == null) return;
            var files = await topLevel.StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions { Title = Loc.T("Select files to upload"), AllowMultiple = true });
            foreach (var file in files)
            {
                var path = file.TryGetLocalPath();
                if (path != null)
                {
                    FileInfo info = new FileInfo(path);
                    
                    // Check if it's a ZIP file - extract and add contents
                    if (info.Extension.Equals(".zip", StringComparison.OrdinalIgnoreCase))
                    {
                        await ExtractAndAddZipContents(path, info.Name);
                    }
                    else
                    {
                        _localFiles.Add(new LocalFileItem { Name = info.Name, FullPath = path, Icon = "📄", IsDirectory = false, Size = info.Length });
                    }
                }
            }
            // Files were queued while browsing a folder — surface the queue.
            if (_localBrowsePath != null) ExitLocalBrowse();
        }

        private async void BrowseFolderButton_Click(object? sender, RoutedEventArgs e)
        {
            var topLevel = TopLevel.GetTopLevel(this);
            if (topLevel == null) return;
            var folders = await topLevel.StorageProvider.OpenFolderPickerAsync(new FolderPickerOpenOptions { Title = Loc.T("Select folder to upload"), AllowMultiple = false });
            if (folders.Count > 0)
            {
                var path = folders[0].TryGetLocalPath();
                if (path != null)
                {
                    DirectoryInfo dirInfo = new DirectoryInfo(path);
                    _localFiles.Add(new LocalFileItem { Name = dirInfo.Name, FullPath = path, Icon = "📁", IsDirectory = true, Size = 0 });
                }
            }
            if (_localBrowsePath != null) ExitLocalBrowse();
        }

        // ============================================================
        // LOCAL PANE BROWSE MODE — double-click a folder in the queue
        // to navigate into it (local + NAS); files double-clicked in
        // browse mode are added to the upload queue.
        // ============================================================
        private string? _localBrowsePath;   // null = queue view
        private readonly ObservableCollection<LocalFileItem> _localBrowse = new();
        private const string BrowseBackSentinel = "\0back";

        private void LocalFilesListBox_DoubleTapped(object? sender, TappedEventArgs e)
        {
            if (LocalFilesListBox.SelectedItem is not LocalFileItem item) return;
            if (_localBrowsePath == null)
            {
                if (item.IsDirectory) EnterLocalBrowse(item.FullPath);
            }
            else
            {
                if (item.FullPath == BrowseBackSentinel) { LocalBrowseUp(); return; }
                if (item.IsDirectory) EnterLocalBrowse(item.FullPath);
                else
                {
                    // Queue the file — keep the browse view so more can be picked.
                    _localFiles.Add(new LocalFileItem { Name = item.Name, FullPath = item.FullPath, Icon = "📄", IsDirectory = false, Size = item.Size });
                    Log($"➕ Queued from browse: {item.Name} ({FormatFileSize(item.Size)})");
                }
            }
        }

        private void EnterLocalBrowse(string path)
        {
            try
            {
                var entries = LocalIo.Enumerate(path);
                _localBrowse.Clear();
                _localBrowse.Add(new LocalFileItem { Name = Loc.T("⬆ .. (Back)"), FullPath = BrowseBackSentinel, Icon = "⬆", IsDirectory = false });
                foreach (var en in entries.OrderByDescending(x => x.IsDirectory).ThenBy(x => x.Name, StringComparer.OrdinalIgnoreCase))
                    _localBrowse.Add(new LocalFileItem { Name = en.Name, FullPath = en.FullPath, IsDirectory = en.IsDirectory, Size = en.Size, Icon = en.IsDirectory ? "📁" : "📄" });
                _localBrowsePath = path;
                LocalFilesListBox.ItemsSource = _localBrowse;
                LocalFilesHeader.Text = "📂 " + path;
                LocalBrowseBackBtn.IsVisible = true;
            }
            catch (Exception ex)
            {
                Log($"❌ Cannot browse {path}: {ex.Message}");
            }
        }

        private void LocalBrowseUp()
        {
            if (_localBrowsePath == null) { ExitLocalBrowse(); return; }
            string? parent = GetLocalParentPath(_localBrowsePath);
            if (parent == null) ExitLocalBrowse();
            else EnterLocalBrowse(parent);
        }

        private void ExitLocalBrowse()
        {
            _localBrowsePath = null;
            LocalFilesListBox.ItemsSource = _localFiles;
            LocalFilesHeader.Text = Loc.T("📁 Local Files");
            LocalBrowseBackBtn.IsVisible = false;
        }

        private void LocalBrowseBack_Click(object? sender, RoutedEventArgs e) => LocalBrowseUp();

        private static string? GetLocalParentPath(string path)
        {
            if (LocalIo.IsUnc(path))
            {
                string p = NasManager.Normalize(path).TrimEnd('\\');
                string root = NasManager.ShareRoot(p);
                if (p.Length <= root.Length) return null;      // at share root → exit
                return p.Substring(0, p.LastIndexOf('\\'));
            }
            string? parent = Path.GetDirectoryName(path.TrimEnd('\\', '/'));
            return string.IsNullOrEmpty(parent) ? null : parent;
        }

        private void ClearLocalFiles_Click(object? sender, RoutedEventArgs e)
        {
            _localFiles.Clear();
            if (_localBrowsePath != null) ExitLocalBrowse();
        }

        private void LocalFilesListBox_DragOver(object? sender, DragEventArgs e) => e.DragEffects = DragDropEffects.Copy;

        private void LocalFilesListBox_Drop(object? sender, DragEventArgs e)
        {
            // Avalonia 12: Use TryGetFiles() on DataTransfer
            if (e.DataTransfer.TryGetFiles() is { } files)
            {
                foreach (var item in files)
                {
                    var path = item.Path.LocalPath;
                    if (path == null) continue;
                    
                    if (File.Exists(path))
                    {
                        FileInfo info = new FileInfo(path);
                        
                        // Check if it's a ZIP file - extract and add contents
                        if (info.Extension.Equals(".zip", StringComparison.OrdinalIgnoreCase))
                        {
                            _ = ExtractAndAddZipContents(path, info.Name);
                        }
                        else
                        {
                            _localFiles.Add(new LocalFileItem { Name = info.Name, FullPath = path, Icon = "📄", IsDirectory = false, Size = info.Length });
                        }
                    }
                    else if (Directory.Exists(path))
                    {
                        DirectoryInfo dirInfo = new DirectoryInfo(path);
                        _localFiles.Add(new LocalFileItem { Name = dirInfo.Name, FullPath = path, Icon = "📁", IsDirectory = true, Size = 0 });
                    }
                }
            }
            if (_localBrowsePath != null) ExitLocalBrowse();
        }

        // ============================================================
        // ZIP ARCHIVE SUPPORT
        // Extracts .zip files and adds contents to upload queue
        // ============================================================
        private async Task ExtractAndAddZipContents(string zipPath, string zipName)
        {
            try
            {
                Log($"📦 Extracting ZIP: {zipName}");
                
                // Create temp extraction directory
                string tempDir = Path.Combine(Path.GetTempPath(), "ps5suite_" + Guid.NewGuid().ToString("N"));
                Directory.CreateDirectory(tempDir);
                
                // Extract ZIP — stream-based so NAS-sourced archives work too
                await Task.Run(() =>
                {
                    if (LocalIo.IsUnc(zipPath) && NasManager.HasSession(zipPath))
                    {
                        using var zs = LocalIo.OpenRead(zipPath);
                        using var za = new System.IO.Compression.ZipArchive(zs, System.IO.Compression.ZipArchiveMode.Read);
                        za.ExtractToDirectory(tempDir);
                    }
                    else
                    {
                        System.IO.Compression.ZipFile.ExtractToDirectory(zipPath, tempDir);
                    }
                });
                
                // Add all extracted files
                var files = Directory.GetFiles(tempDir, "*", SearchOption.AllDirectories);
                var dirs = Directory.GetDirectories(tempDir, "*", SearchOption.AllDirectories);
                
                Log($"📦 Found {files.Length} files, {dirs.Length} folders in ZIP");
                
                // Add root directory as a folder item
                string zipBaseName = Path.GetFileNameWithoutExtension(zipName);
                _localFiles.Add(new LocalFileItem { 
                    Name = zipBaseName, 
                    FullPath = tempDir, 
                    Icon = "📁", 
                    IsDirectory = true, 
                    Size = 0 
                });
                
                Log($"✅ ZIP extracted to temp folder - added '{zipBaseName}' to upload queue");
                Log($"⚠️ Will upload extracted contents, not the .zip file");
            }
            catch (Exception ex)
            {
                Log($"❌ Failed to extract ZIP: {ex.Message}");
                // Fall back to adding the zip file itself
                long sz = LocalIo.GetLength(zipPath);
                _localFiles.Add(new LocalFileItem { Name = LocalIo.GetName(zipPath), FullPath = zipPath, Icon = "📄", IsDirectory = false, Size = sz });
            }
        }

        // ============================================================
        // PS5 FILE OPERATIONS
        // ============================================================
        private void PS5FilesListBox_DoubleTapped(object? sender, TappedEventArgs e)
        {
            if (PS5FilesListBox.SelectedItem is PS5FileItem item && item.IsDirectory)
                _ = LoadPS5DirectoryAsync(item.FullPath);
        }

        private void ClearSearchButton_Click(object? sender, RoutedEventArgs e)
        {
            SearchTextBox.Text = "";
            _searchQuery = "";
            ApplySearchFilter();
        }

        private void GoButton_Click(object? sender, RoutedEventArgs e)
        {
            string path = CurrentPathTextBox.Text?.Trim() ?? "";
            if (!string.IsNullOrEmpty(path)) _ = LoadPS5DirectoryAsync(path);
        }

        // ============================================================
        // NAS/SMB SUPPORT (managed SMB via SMBLibrary — works on
        // Windows/Linux/macOS/Android with explicit credentials)
        // ============================================================
        private async void AddNasPath_Click(object? sender, RoutedEventArgs e)
        {
            try
            {
                // Saved connections → quick picker (or "New" for the full dialog).
                if (_nasSaved.Count > 0)
                {
                    var pick = await ShowNasPickerAsync();
                    if (pick == null) return;
                    if (!ReferenceEquals(pick, _nasNewSentinel))
                    {
                        try
                        {
                            if (!NasManager.HasSession(pick.Path))
                            {
                                Log($"🔐 Reconnecting to \\\\{pick.Server}\\{pick.Share}...");
                                string pass = NasManager.DecodePass(pick.PassEnc);
                                await Task.Run(() => NasManager.Connect(pick.Server, pick.Share, pick.User, pass));
                                Log($"✅ Connected to \\\\{pick.Server}\\{pick.Share}");
                            }
                            AddNasItem(NasManager.Normalize(pick.Path));
                        }
                        catch (Exception ex)
                        {
                            Log($"❌ Saved NAS connection failed: {ex.Message}");
                            await ShowMessageAsync(Loc.T("Saved connection failed:\n{0}\n\nUse ➕ New to enter different credentials.", ex.Message), Loc.T("Connection Failed"));
                        }
                        return;
                    }
                }

                var input = await ShowNasDialogAsync();
                if (input == null || string.IsNullOrWhiteSpace(input.Value.path)) return;

                string nasPath = NasManager.Normalize(input.Value.path);

                if (!NasManager.TrySplit(nasPath, out string server, out string share, out _))
                {
                    // "\\host" with no share — try to list the host's shares
                    // via OS tools so the user sees what's available.
                    string bare = nasPath.TrimEnd('\\');
                    if (NasManager.IsUncPath(bare) && bare.Count(c => c == '\\') == 2)
                    {
                        string host = bare.TrimStart('\\');
                        Log($"🌐 Querying shares on \\\\{host}...");
                        var shares = await Task.Run(() => NasManager.EnumerateSharesOs(host, input.Value.user, input.Value.pass));
                        if (shares != null)
                        {
                            await ShowMessageAsync(
                                Loc.T("\\\\{0} is reachable — pick a share and add it to the path.\n\n", host) +
                                Loc.T("Shares found:\n  ") + string.Join("\n  ", shares.Select(s => $"\\\\{host}\\{s}")) +
                                Loc.T("\n\nExample: \\\\") + host + "\\" + shares[0],
                                Loc.T("Select a Share"));
                        }
                        else
                        {
                            await ShowMessageAsync(
                                Loc.T("The path \\\\{0} is missing the share name.\n\n", host) +
                                Loc.T("SMB connects to a share, not a host:\n") +
                                Loc.T("  \\\\host\\share\\folder\n\n") +
                                Loc.T("Couldn't enumerate shares automatically — check your NAS admin page for share names."),
                                Loc.T("Share Name Required"));
                        }
                        return;
                    }
                    await ShowMessageAsync(
                        Loc.T("Invalid path format.\n\n") +
                        Loc.T("Use UNC format: \\\\server\\share\\folder\n") +
                        Loc.T("Example: \\\\NAS\\games\\PS4\\MyGame"),
                        Loc.T("Invalid Path"));
                    return;
                }

                // Establish/reuse the authenticated session for this share.
                if (!NasManager.HasSession(nasPath))
                {
                    // No creds entered → a Windows-authenticated share may work
                    // via System.IO; otherwise try guest, then ask to retry.
                    if (string.IsNullOrEmpty(input.Value.user))
                    {
                        if (Directory.Exists(nasPath) || File.Exists(nasPath))
                        {
                            Log($"🌐 NAS path accessible via OS session (no SMB login needed)");
                            AddNasItem(nasPath);
                            return;
                        }
                    }

                    Log($"🔐 Connecting to \\\\{server}\\{share}...");
                    try
                    {
                        await Task.Run(() => NasManager.Connect(server, share, input.Value.user, input.Value.pass));
                        Log(input.Value.user.Length > 0
                            ? $"✅ Connected to \\\\{server}\\{share} as {input.Value.user}"
                            : $"✅ Connected to \\\\{server}\\{share} (guest)");

                        // Optional persistence — path + creds for next launch.
                        if (input.Value.remember)
                        {
                            var existing = _nasSaved.FindIndex(c => c.Path.Equals(nasPath, StringComparison.OrdinalIgnoreCase));
                            var saved = new NasManager.SavedConnection
                            {
                                Path = nasPath, Server = server, Share = share,
                                User = input.Value.user, PassEnc = NasManager.EncodePass(input.Value.pass)
                            };
                            if (existing >= 0) _nasSaved[existing] = saved; else _nasSaved.Add(saved);
                            SaveNasConnections();
                            Log($"💾 Saved NAS connection: {nasPath}");
                        }
                    }
                    catch (NasManager.NasAuthException ex)
                    {
                        Log($"🔒 NAS auth failed: {ex.Message}");
                        await ShowMessageAsync(Loc.T("{0}\n\nRe-open the NAS dialog and enter the share's username/password.", ex.Message), Loc.T("Authentication Failed"));
                        return;
                    }
                    catch (Exception ex)
                    {
                        Log($"❌ NAS connect failed: {ex.Message}");
                        await ShowMessageAsync(Loc.T("Cannot connect to \\\\{0}\\{1}:\n{2}", server, share, ex.Message), Loc.T("Connection Failed"));
                        return;
                    }
                }

                Log($"🌐 Checking NAS path: {nasPath}");
                AddNasItem(nasPath);
            }
            catch (Exception ex)
            {
                Log($"❌ NAS error: {ex.Message}");
                await ShowMessageAsync(Loc.T("Error accessing NAS path: {0}", ex.Message), Loc.T("Error"));
            }
        }

        /// Adds the NAS path (file or folder) to the upload queue — works via
        /// the SMB session when present, or the OS's own share session.
        private async void AddNasItem(string nasPath)
        {
            try
            {
                bool isDir, isFile;
                long size = 0;
                if (NasManager.HasSession(nasPath))
                {
                    var kind = NasManager.ExistsAsDir(nasPath);
                    isDir = kind == true; isFile = kind == false;
                    if (isFile) size = NasManager.GetLength(nasPath);
                }
                else
                {
                    isDir = Directory.Exists(nasPath); isFile = File.Exists(nasPath);
                    if (isFile) size = new FileInfo(nasPath).Length;
                }

                string name = LocalIo.GetName(nasPath);
                if (isDir)
                {
                    _localFiles.Add(new LocalFileItem { Name = name, FullPath = nasPath, Icon = "🌐", IsDirectory = true, Size = 0 });
                    Log($"✅ Added NAS folder: {name} ({nasPath})");
                }
                else if (isFile)
                {
                    if (name.EndsWith(".zip", StringComparison.OrdinalIgnoreCase))
                    {
                        await ExtractAndAddZipContents(nasPath, name);
                    }
                    else
                    {
                        _localFiles.Add(new LocalFileItem { Name = name, FullPath = nasPath, Icon = "🌐", IsDirectory = false, Size = size });
                        Log($"✅ Added NAS file: {name} ({FormatFileSize(size)})");
                    }
                }
                else
                {
                    Log($"❌ NAS path not found: {nasPath}");
                    await ShowMessageAsync(
                        Loc.T("Cannot access: {0}\n\n", nasPath) +
                        Loc.T("Make sure:\n") +
                        Loc.T("• The network share is accessible\n") +
                        Loc.T("• You have permission to read it\n") +
                        Loc.T("• The path is correct"),
                        Loc.T("NAS Path Not Found"));
                }
            }
            catch (Exception ex)
            {
                Log($"❌ NAS error: {ex.Message}");
                await ShowMessageAsync(Loc.T("Error accessing NAS path: {0}", ex.Message), Loc.T("Error"));
            }
        }

        private async void RenameMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            if (PS5FilesListBox.SelectedItem is PS5FileItem item)
            {
                string? newName = await ShowInputDialogAsync(Loc.T("Rename"), Loc.T("New name:"), item.Name);
                if (!string.IsNullOrWhiteSpace(newName))
                {
                    try
                    {
                        string newPath = Path.Combine(Path.GetDirectoryName(item.FullPath)?.Replace("\\", "/") ?? "", newName).Replace("\\", "/");
                        await _protocol.RenameAsync(item.FullPath, newPath);
                        Log($"✅ Renamed {item.Name} to {newName}");
                        await LoadPS5DirectoryAsync(_currentPS5Path);
                    }
                    catch (Exception ex) { await ShowMessageAsync(Loc.T("Rename failed: {0}", ex.Message), Loc.T("Error")); Log($"❌ Rename failed: {ex.Message}"); }
                }
            }
        }

        private async void CopyMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            if (PS5FilesListBox.SelectedItem is PS5FileItem item)
            {
                string? destPath = await ShowFolderPickerDialogAsync(Loc.T("Copy \"{0}\" to…", item.Name), _currentPS5Path, item.Name);
                if (destPath != null)
                {
                    ResetFileOpStatus();
                    try { bool ok = await _protocol.CopyFileAsync(item.FullPath, destPath); Log(ok ? $"✅ Copied {item.Name} to {destPath}" : $"❌ Copy failed: {item.Name}"); }
                    catch (Exception ex) { await ShowMessageAsync(Loc.T("Copy failed: {0}", ex.Message), Loc.T("Error")); Log($"❌ Copy failed: {ex.Message}"); }
                    finally { ResetFileOpStatus(); await LoadPS5DirectoryAsync(_currentPS5Path); }
                }
            }
        }

        private async void MoveMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            if (PS5FilesListBox.SelectedItem is PS5FileItem item)
            {
                string? destPath = await ShowFolderPickerDialogAsync(Loc.T("Move \"{0}\" to…", item.Name), _currentPS5Path, item.Name);
                if (destPath != null)
                {
                    ResetFileOpStatus();
                    try { bool ok = await _protocol.MoveFileAsync(item.FullPath, destPath); Log(ok ? $"✅ Moved {item.Name} to {destPath}" : $"❌ Move failed: {item.Name}"); }
                    catch (Exception ex) { await ShowMessageAsync(Loc.T("Move failed: {0}", ex.Message), Loc.T("Error")); Log($"❌ Move failed: {ex.Message}"); }
                    finally { ResetFileOpStatus(); await LoadPS5DirectoryAsync(_currentPS5Path); }
                }
            }
        }

        private async void DeleteMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            if (_isDeleting) return;
            if (PS5FilesListBox.SelectedItem is PS5FileItem item)
            {
                if (await ShowConfirmAsync(Loc.T("Delete {0}?", item.Name)))
                {
                    _isDeleting = true;
                    try
                    {
                        if (item.IsDirectory) { Log($"🗑️ Deleting folder: {item.Name}"); bool ok = await _protocol.DeleteDirAsync(item.FullPath); Log(ok ? $"✅ Folder deletion complete: {item.Name}" : $"❌ Folder deletion failed: {item.Name}"); }
                        else { Log($"🗑️ Deleting file: {item.Name}"); bool ok = await _protocol.DeleteFileAsync(item.FullPath); Log(ok ? $"✅ File deletion complete: {item.Name}" : $"❌ File deletion failed: {item.Name}"); if (!ok) await ShowMessageAsync(Loc.T("Could not delete {0}", item.Name), Loc.T("Error")); }
                        await Task.Delay(1500);
                        await LoadPS5DirectoryAsync(_currentPS5Path);
                    }
                    catch (Exception ex) { await ShowMessageAsync(Loc.T("Delete failed: {0}", ex.Message), Loc.T("Error")); Log($"❌ Delete failed: {ex.Message}"); }
                    finally { _isDeleting = false; }
                }
            }
        }

        private async void DeleteSelectedMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            if (_isDeleting) return;
            var selectedItems = (PS5FilesListBox.SelectedItems ?? Array.Empty<object>()).Cast<PS5FileItem>().ToList();
            if (selectedItems.Count == 0) { await ShowMessageAsync(Loc.T("No items selected.")); return; }

            int folderCount = selectedItems.Count(i => i.IsDirectory);
            int fileCount = selectedItems.Count(i => !i.IsDirectory);
            string message = Loc.T("Delete {0} items?\n\n", selectedItems.Count);
            if (folderCount > 0) message += Loc.T("📁 {0} folders\n", folderCount);
            if (fileCount > 0) message += Loc.T("📄 {0} files", fileCount);

            if (!await ShowConfirmAsync(message, Loc.T("Confirm Bulk Delete"))) return;

            _isDeleting = true;
            try
            {
                Log($"🗑️ Starting bulk delete of {selectedItems.Count} items...");
                int successCount = 0, failCount = 0;
                foreach (var item in selectedItems)
                {
                    try
                    {
                        bool ok;
                        if (item.IsDirectory) ok = await _protocol.DeleteDirAsync(item.FullPath);
                        else ok = await _protocol.DeleteFileAsync(item.FullPath);
                        if (ok) { successCount++; Log($"✅ Deleted: {item.Name}"); }
                        else { failCount++; Log($"❌ Failed to delete {item.Name}: server error"); }
                        await Task.Delay(300);
                    }
                    catch (Exception ex) { Log($"❌ Failed to delete {item.Name}: {ex.Message}"); failCount++; }
                }
                Log($"🗑️ Bulk delete complete: {successCount} succeeded, {failCount} failed");
                await Task.Delay(500);
                await LoadPS5DirectoryAsync(_currentPS5Path);
                await ShowMessageAsync(Loc.T("Bulk delete complete!\n\n✅ {0} deleted\n❌ {1} failed", successCount, failCount));
            }
            finally { _isDeleting = false; }
        }

        // ==================== NEW FEATURES ====================

        // Create Folder
        private async void CreateFolderMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            string? folderName = await ShowInputDialogAsync(Loc.T("Create Folder"), Loc.T("Folder name:"), "New Folder");
            if (!string.IsNullOrWhiteSpace(folderName))
            {
                string newDirPath = $"{_currentPS5Path}/{folderName.Trim()}".Replace("//", "/");
                try
                {
                    Log($"📁 Creating folder: {newDirPath}");
                    bool success = await _protocol.CreateDirAsync(newDirPath);
                    if (success) { Log($"✅ Folder created: {folderName.Trim()}"); await LoadPS5DirectoryAsync(_currentPS5Path); }
                    else { Log($"❌ Failed to create folder"); await ShowMessageAsync(Loc.T("Failed to create folder"), Loc.T("Error")); }
                }
                catch (Exception ex) { Log($"❌ Create folder error: {ex.Message}"); await ShowMessageAsync(Loc.T("Create folder failed: {0}", ex.Message), Loc.T("Error")); }
            }
        }

        // Change Permissions (chmod)
        private async void ChmodMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            if (PS5FilesListBox.SelectedItem is PS5FileItem item && item.Name != "..")
            {
                int currentMode = 0x1FF; // 0777
                try
                {
                    var info = await _protocol.GetFileInfoAsync(item.FullPath);
                    if (info != null) currentMode = info.Permissions & 0x1FF;
                }
                catch { }

                uint? newMode = await ShowChmodDialogAsync(item.Name, currentMode);
                if (newMode.HasValue)
                {
                    try
                    {
                        string octal = Convert.ToString(newMode.Value, 8).PadLeft(4, '0');
                        Log($"🔐 Changing permissions of {item.Name} to {octal}");
                        bool success = await _protocol.ChmodAsync(item.FullPath, newMode.Value);
                        if (success) Log($"✅ Permissions changed: {item.Name} -> {octal} ({ModeToRwx((int)newMode.Value)})");
                        else { Log($"❌ Failed to change permissions"); await ShowMessageAsync(Loc.T("Failed to change permissions"), Loc.T("Error")); }
                    }
                    catch (Exception ex) { Log($"❌ Chmod error: {ex.Message}"); await ShowMessageAsync(Loc.T("Change permissions failed: {0}", ex.Message), Loc.T("Error")); }
                }
            }
        }

        // Properties / Get Info
        private async void PropertiesMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            if (PS5FilesListBox.SelectedItem is PS5FileItem item && item.Name != "..")
            {
                try
                {
                    Log($"ℹ️ Getting properties of {item.Name}...");
                    var info = await _protocol.GetFileInfoAsync(item.FullPath);
                    if (info != null)
                    {
                        string props = Loc.T("Name: {0}\n", item.Name) +
                                       Loc.T("Path: {0}\n", item.FullPath) +
                                       Loc.T("Type: {0}\n", info.TypeName) +
                                       Loc.T("Size: {0} ({1:N0} bytes)\n", info.SizeFormatted, info.Size) +
                                       Loc.T("Permissions: {0} ({1})\n", info.ModeOctal, info.ModeString) +
                                       Loc.T("Modified: {0:yyyy-MM-dd HH:mm:ss}\n", info.ModifiedTime) +
                                       Loc.T("Accessed: {0:yyyy-MM-dd HH:mm:ss}", info.AccessTime);
                        await ShowMessageAsync(props, Loc.T("Properties - {0}", item.Name));
                        Log($"ℹ️ {item.Name}: {info.TypeName}, {info.SizeFormatted}, {info.ModeOctal} ({info.ModeString})");
                    }
                    else await ShowMessageAsync(Loc.T("Could not retrieve file properties"), Loc.T("Error"));
                }
                catch (Exception ex) { Log($"❌ Properties error: {ex.Message}"); await ShowMessageAsync(Loc.T("Failed to get properties: {0}", ex.Message), Loc.T("Error")); }
            }
        }

        // Copy Path to Clipboard
        private async void CopyPathMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            string pathToCopy = PS5FilesListBox.SelectedItem is PS5FileItem item ? item.FullPath : _currentPS5Path;
            try
            {
                var cb = TopLevel.GetTopLevel(this)?.Clipboard;
                if (cb != null)
                {
                    var dataItem = new Avalonia.Input.DataTransferItem();
                    dataItem.Set(Avalonia.Input.DataFormat.Text, pathToCopy);
                    var data = new Avalonia.Input.DataTransfer();
                    data.Add(dataItem);
                    await cb.SetDataAsync(data);
                    Log($"📋 Copied path: {pathToCopy}");
                }
            }
            catch (Exception ex) { Log($"❌ Clipboard: {ex.Message}"); }
        }

        // Open Terminal Here
        private async void OpenTerminalHereMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            string targetPath = _currentPS5Path;
            if (PS5FilesListBox.SelectedItem is PS5FileItem item && item.IsDirectory && item.Name != "..")
                targetPath = item.FullPath;

            try
            {
                if (!_shellActive)
                {
                    bool success = await _protocol.OpenShellAsync();
                    if (success) { _shellActive = true; _shellCurrentDir = "/data"; }
                    else { await ShowMessageAsync(Loc.T("Failed to open shell session"), Loc.T("Error")); return; }
                }

                await _protocol.ExecuteShellCommandAsync($"cd {targetPath}");
                _shellCurrentDir = targetPath;
                Log($"💻 Terminal opened at: {targetPath}");

                // Navigate to Tools page where Shell tab lives
                NavTools.IsChecked = true;
                NavButton_Click(NavTools, e);
                ToolsTabControl.SelectedItem = TabShell;
            }
            catch (Exception ex) { Log($"❌ Open terminal error: {ex.Message}"); await ShowMessageAsync(Loc.T("Failed to open terminal: {0}", ex.Message), Loc.T("Error")); }
        }

        // Refresh
        private async void RefreshMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            Log($"🔄 Refreshing {_currentPS5Path}...");
            await LoadPS5DirectoryAsync(_currentPS5Path);
        }

        // Sort options
        private async void SortByNameMenuItem_Click(object? sender, RoutedEventArgs e)
        { _currentSortMode = SortMode.Name; Log("📝 Sort by: Name"); await LoadPS5DirectoryAsync(_currentPS5Path); }

        private async void SortBySizeMenuItem_Click(object? sender, RoutedEventArgs e)
        { _currentSortMode = SortMode.Size; Log("📏 Sort by: Size"); await LoadPS5DirectoryAsync(_currentPS5Path); }

        private async void SortByDateMenuItem_Click(object? sender, RoutedEventArgs e)
        { _currentSortMode = SortMode.Date; Log("📅 Sort by: Date"); await LoadPS5DirectoryAsync(_currentPS5Path); }

        // Multi-select Download
        private async void DownloadSelectedMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            var selectedItems = (PS5FilesListBox.SelectedItems ?? Array.Empty<object>()).Cast<PS5FileItem>()
                .Where(i => !i.IsDirectory && i.Name != "..").ToList();

            if (selectedItems.Count == 0) { await ShowMessageAsync(Loc.T("No files selected (folders are skipped).")); return; }

            var topLevel = TopLevel.GetTopLevel(this);
            if (topLevel == null) return;

            var folders = await topLevel.StorageProvider.OpenFolderPickerAsync(
                new FolderPickerOpenOptions { Title = Loc.T("Select folder to download {0} file(s)", selectedItems.Count) });
            if (folders.Count == 0) return;
            var destFolder = folders[0].TryGetLocalPath();
            if (destFolder == null) return;

            Log($"⬇️ Downloading {selectedItems.Count} files to {destFolder}...");
            int successCount = 0, failCount = 0;
            _uploadCancellation = new CancellationTokenSource();
            var batchCt = _uploadCancellation.Token;
            CancelButton.IsEnabled = true;
            ProgressPanel.IsVisible = true;
            try
            {
                int fileIdx = 0;
                foreach (var item in selectedItems)
                {
                    if (batchCt.IsCancellationRequested) { Log("⏹ Download cancelled"); break; }
                    fileIdx++;
                    try
                    {
                        string destPath = Path.Combine(destFolder, item.Name);
                        Log($"⬇️ Downloading: {item.Name} ({FormatFileSize(item.Size)})");
                        int idx = fileIdx;
                        var progress = new InlineProgress<UploadProgress>(p =>
                        {
                            Dispatcher.UIThread.Post(() =>
                            {
                                double percent = p.TotalBytes > 0 ? (double)p.BytesSent / p.TotalBytes * 100 : 0;
                                TotalProgressBar.Value = percent;
                                TotalProgressText.Text = Loc.T("Downloading {0}/{1}: {2}/{3} ({4:F1}%)", idx, selectedItems.Count, FormatFileSize(p.BytesSent), FormatFileSize(p.TotalBytes), percent);
                                UploadFileNameText.Text = $"⬇️ {item.Name}";
                            });
                        });
                        bool success = await _protocol.DownloadFileAsync(item.FullPath, destPath, progress, batchCt);
                        if (success) { Log($"✅ Downloaded: {item.Name}"); successCount++; }
                        else { Log($"❌ Download failed: {item.Name}"); failCount++; }
                    }
                    catch (OperationCanceledException) { Log("⏹ Download cancelled"); break; }
                    catch (Exception ex) { Log($"❌ Download error {item.Name}: {ex.Message}"); failCount++; }
                }
            }
            finally { _uploadCancellation = null; CancelButton.IsEnabled = false; ProgressPanel.IsVisible = false; TotalProgressBar.Value = 0; TotalProgressText.Text = ""; UploadFileNameText.Text = ""; }

            Log($"⬇️ Batch download complete: {successCount} succeeded, {failCount} failed");
            await ShowMessageAsync(Loc.T("Download complete!\n\n✅ {0} downloaded\n❌ {1} failed\n\nSaved to: {2}", successCount, failCount, destFolder));
        }

        // ==================== END NEW FEATURES ====================

        private async void DownloadMenuItem_Click(object? sender, RoutedEventArgs e)
        {
            if (PS5FilesListBox.SelectedItem is PS5FileItem item)
            {
                var topLevel = TopLevel.GetTopLevel(this);
                if (topLevel == null) return;

                if (item.IsDirectory)
                {
                    var folders = await topLevel.StorageProvider.OpenFolderPickerAsync(new FolderPickerOpenOptions { Title = Loc.T("Select destination for '{0}' folder", item.Name) });
                    if (folders.Count == 0) return;
                    var folderPath = folders[0].TryGetLocalPath();
                    if (folderPath == null) return;
                    string localBasePath = Path.Combine(folderPath, item.Name);

                    try
                    {
                        Log($"⬇️ Downloading folder: {item.FullPath} → {localBasePath}");
                        _uploadCancellation = new CancellationTokenSource();
                        var ct = _uploadCancellation.Token;
                        CancelButton.IsEnabled = true;
                        ProgressPanel.IsVisible = true;
                        int dlCallCount = 0;
                        var progress = new InlineProgress<DownloadFolderProgress>(p =>
                        {
                            if (++dlCallCount % 8 != 0 && p.Phase != "Complete") return;
                            Dispatcher.UIThread.Post(() =>
                            {
                                if (p.Phase == "Scanning")
                                    TotalProgressText.Text = Loc.T("Scanning: {0} files found... ({1})", p.FilesCompleted, p.CurrentFile);
                                else if (p.Phase == "Downloading")
                                {
                                    double percent = p.TotalBytes > 0 ? (double)p.BytesDownloaded / p.TotalBytes * 100 : 0;
                                    TotalProgressBar.Value = percent;
                                    TotalProgressText.Text = Loc.T("Downloading: {0}/{1} files ({2}/{3}) [{4:F1}%]", p.FilesCompleted, p.TotalFiles, FormatFileSize(p.BytesDownloaded), FormatFileSize(p.TotalBytes), percent);
                                    if (!string.IsNullOrEmpty(p.CurrentFile)) UploadFileNameText.Text = $"⬇️ {p.CurrentFile}";
                                }
                                else if (p.Phase == "Complete")
                                {
                                    TotalProgressBar.Value = 100;
                                    TotalProgressText.Text = Loc.T("Complete: {0}/{1} files ({2})", p.FilesCompleted, p.TotalFiles, FormatFileSize(p.BytesDownloaded));
                                }
                            });
                        });
                        var (downloaded, failed, totalBytes) = await _protocol.DownloadFolderAsync(item.FullPath, localBasePath, _ps5IpAddress, progress, ct);
                        Log($"✅ Folder download complete: {downloaded} files ({FormatFileSize(totalBytes)}), {failed} failed");
                        await ShowMessageAsync(Loc.T("Folder downloaded!\n\nFiles: {0} downloaded, {1} failed\nSize: {2}\nSaved to: {3}", downloaded, failed, FormatFileSize(totalBytes), localBasePath), Loc.T("Download Complete"));
                    }
                    catch (OperationCanceledException) { Log("⏹ Folder download cancelled"); }
                    catch (Exception ex) { Log($"❌ Folder download error: {ex.Message}"); await ShowMessageAsync(Loc.T("Folder download error: {0}", ex.Message), Loc.T("Error")); }
                    finally { _uploadCancellation = null; CancelButton.IsEnabled = false; ProgressPanel.IsVisible = false; TotalProgressBar.Value = 0; TotalProgressText.Text = ""; UploadFileNameText.Text = ""; }
                    return;
                }

                // Single file download
                var saveFile = await topLevel.StorageProvider.SaveFilePickerAsync(new FilePickerSaveOptions { Title = Loc.T("Save Downloaded File"), SuggestedFileName = item.Name });
                if (saveFile != null)
                {
                    var savePath = saveFile.TryGetLocalPath();
                    if (savePath == null) return;
                    try
                    {
                        Log($"⬇️ Downloading: {item.Name} ({FormatFileSize(item.Size)})");
                        _uploadCancellation = new CancellationTokenSource();
                        var ct = _uploadCancellation.Token;
                        CancelButton.IsEnabled = true;
                        ProgressPanel.IsVisible = true;
                        UploadFileNameText.Text = $"⬇️ {item.Name}";
                        int sfCallCount = 0;
                        var progress = new InlineProgress<UploadProgress>(p =>
                        {
                            if (++sfCallCount % 8 != 0 && p.BytesSent != p.TotalBytes) return;
                            Dispatcher.UIThread.Post(() =>
                            {
                                double percent = p.TotalBytes > 0 ? (double)p.BytesSent / p.TotalBytes * 100 : 0;
                                TotalProgressBar.Value = percent;
                                TotalProgressText.Text = Loc.T("Downloading: {0}/{1} ({2:F1}%) @ {3}/s", FormatFileSize(p.BytesSent), FormatFileSize(p.TotalBytes), percent, FormatFileSize((long)p.SpeedBytesPerSecond));
                            });
                        });
                        bool success = await _protocol.DownloadFileAsync(item.FullPath, savePath, progress, ct);
                        if (success) { Log($"✅ Downloaded: {item.Name} → {savePath}"); await ShowMessageAsync(Loc.T("File downloaded successfully!\n\nSaved to: {0}", savePath), Loc.T("Success")); }
                        else { Log($"❌ Download failed: {item.Name}"); await ShowMessageAsync(Loc.T("Download failed"), Loc.T("Error")); }
                    }
                    catch (OperationCanceledException) { Log("⏹ Download cancelled"); }
                    catch (Exception ex) { Log($"❌ Download error: {ex.Message}"); await ShowMessageAsync(Loc.T("Download error: {0}", ex.Message), Loc.T("Error")); }
                    finally { _uploadCancellation = null; CancelButton.IsEnabled = false; ProgressPanel.IsVisible = false; TotalProgressBar.Value = 0; TotalProgressText.Text = ""; UploadFileNameText.Text = ""; }
                }
            }
        }

        // ============================================================
        // LOG BUTTONS
        // ============================================================
        private void ClearLogButton_Click(object? sender, RoutedEventArgs e) { LogTextBox.Text = ""; Log("Log cleared"); }

        private async void CopyLogButton_Click(object? sender, RoutedEventArgs e)
        {
            try
            {
                var clipboard = TopLevel.GetTopLevel(this)?.Clipboard;
                if (clipboard != null)
                {
                    var item = new Avalonia.Input.DataTransferItem();
                    item.Set(Avalonia.Input.DataFormat.Text, LogTextBox.Text ?? "");
                    var data = new Avalonia.Input.DataTransfer();
                    data.Add(item);
                    await clipboard.SetDataAsync(data);
                    Log("📋 Log copied to clipboard!");
                }
            }
            catch (Exception ex) { Log($"⚠️ Clipboard error: {ex.Message}"); }
        }

        private async Task<PS5StorageInfo?> FetchStorageInfoWithFallbackAsync()
        {
            bool uploadsIdle = (_uploadCancellation == null || _uploadCancellation.IsCancellationRequested) && _activeTaskCount == 0;
            if (_protocol.IsConnected && uploadsIdle)
                return await _protocol.ListStorageAsync();

            var tempProtocol = new PS5Protocol();
            try
            {
                if (!await tempProtocol.ConnectAsync(_ps5IpAddress, _ps5Port)) { Log("❌ Storage refresh: failed to open temporary connection"); return null; }
                return await tempProtocol.ListStorageAsync();
            }
            finally { tempProtocol.Dispose(); }
        }
    }
}
