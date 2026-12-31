using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Interactivity;
using Avalonia.Media.Imaging;
using Avalonia.Threading;

namespace PS5Suite
{
    // Trophies tab — read-only NpTrophy V2 viewer.
    // Payload ships raw tropconf.json + tropmeta_<lang>.json + TRPTITLE.DAT
    // per registered set; we parse the JSON here and lazy-load PNG icons
    // through CMD_TROPHY_ICON on a dedicated connection.
    public partial class MainWindow
    {
        private List<PS5TrophySet> _trophySets = new();

        private void TrophySetSearchBox_TextChanged(object? sender, Avalonia.Controls.TextChangedEventArgs e) => ApplyTrophySetFilter();

        private void TrophySetSortComboBox_SelectionChanged(object? sender, SelectionChangedEventArgs e) => ApplyTrophySetFilter();

        private sealed record TrophyProfile(string? User, string Label)
        {
            public override string ToString() => Loc.T(Label, User ?? "");
        }

        private void TrophyUserComboBox_SelectionChanged(object? sender, SelectionChangedEventArgs e) => ApplyTrophySetFilter();

        private void ApplyTrophySetFilter()
        {
            if (TrophySetsListBox == null || TrophySetSearchBox == null || TrophySetSortComboBox == null) return;
            var prevNpwr = (TrophySetsListBox.SelectedItem as PS5TrophySet)?.NpCommunicationId;
            var prevUid = (TrophySetsListBox.SelectedItem as PS5TrophySet)?.UserId;
            // every PS4 set carries the same id, so its title tells them apart
            var prevTitle = (TrophySetsListBox.SelectedItem as PS5TrophySet)?.TitleId;

            var filterUser = (TrophyUserComboBox?.SelectedItem as TrophyProfile)?.User;

            var q = TrophySetSearchBox.Text?.Trim() ?? "";
            IEnumerable<PS5TrophySet> view = _trophySets;

            if (filterUser != null)
                view = view.Where(s => s.IsPs4 || s.UserId == filterUser || s.UserName == filterUser);

            bool onlyPs4 = TrophyShowPs4?.IsChecked == true;
            if (onlyPs4 || TrophyShowPs5?.IsChecked == true)
                view = view.Where(s => IsPs4Set(s) == onlyPs4);

            if (!string.IsNullOrEmpty(q))
                view = view.Where(s =>
                    s.GameName.Contains(q, StringComparison.OrdinalIgnoreCase) ||
                    s.NpCommunicationId.Contains(q, StringComparison.OrdinalIgnoreCase) ||
                    s.TitleId.Contains(q, StringComparison.OrdinalIgnoreCase));

            view = TrophySetSortComboBox.SelectedIndex switch
            {
                1 => view.OrderByDescending(s => s.GameName, StringComparer.OrdinalIgnoreCase),
                2 => view.OrderBy(s => s.EarnedCount).ThenByDescending(s => s.TotalCount),
                3 => view.OrderByDescending(s => s.EarnedCount).ThenByDescending(s => s.TotalCount),
                4 => view.OrderByDescending(s => s.TotalCount),
                _ => view.OrderBy(s => s.GameName, StringComparer.OrdinalIgnoreCase),
            };

            // the running PS4 game stays on top, whatever the sort order
            var list = view.OrderByDescending(s => s.IsPs4 && !s.IsCached).ToList();
            TrophySetsListBox.ItemsSource = null;
            TrophySetsListBox.ItemsSource = list;
            TrophyStatusText.Text = onlyPs4 && list.Count == 0 && string.IsNullOrEmpty(q)
                ? Loc.T("Start a PS4 game and press 🔄 to read its trophies.")
                : list.Count == _trophySets.Count
                    ? Loc.T("({0} sets)", _trophySets.Count)
                    : Loc.T("({0}/{1} sets)", list.Count, _trophySets.Count);
            if (prevNpwr != null)
                TrophySetsListBox.SelectedItem =
                    list.FirstOrDefault(s => s.NpCommunicationId == prevNpwr && s.TitleId == prevTitle && s.UserId == prevUid)
                    ?? list.FirstOrDefault(s => s.NpCommunicationId == prevNpwr && s.TitleId == prevTitle);
            if (TrophySetsListBox.SelectedItem == null && TrophyItemsListBox != null)
                TrophyItemsListBox.ItemsSource = null;
        }

        private static bool IsPs4Set(PS5TrophySet s) =>
            s.IsPs4 || s.TitleId.StartsWith("CUSA", StringComparison.OrdinalIgnoreCase);

        private void TrophyPlatform_Changed(object? sender, RoutedEventArgs e)
        {
            // fires for the one being cleared too: filter once, on the new choice
            if (sender is RadioButton { IsChecked: true }) ApplyTrophySetFilter();
        }

        private bool _trophyLoading;
        private bool _trophyPolling;

        // Auto-load the catalog every time the Trophies tab gets focus —
        // no manual Refresh button needed.
        private async void GamesTabControl_SelectionChanged(object? sender, SelectionChangedEventArgs e)
        {
            if (e.Source is not TabControl tc) return;
            if (ReferenceEquals(tc.SelectedItem, TabTrophies) && !_trophyPolling)
                await RefreshTrophiesAsync();
            else if (ReferenceEquals(tc.SelectedItem, TabRemotePlay))
                await RpRefreshAsync();
            else if (ReferenceEquals(tc.SelectedItem, TabProspero) && !_prosperoLoadedOnce)
            {
                // Remote JSON catalog — no PS5 connection needed to browse.
                _prosperoLoadedOnce = true;
                await RefreshProsperoAsync();
            }
        }

        private async Task RefreshTrophiesAsync()
        {
            if (_trophyLoading) return;   // auto-load + unlock-refresh can overlap
            if (!_protocol.IsConnected) { Log("❌ Not connected to PS5"); return; }
            _trophyLoading = true;
            Log("🏆 Loading trophy sets...");
            TrophyStatusText.Text = Loc.T("loading…");
            try
            {
                var sets = await _protocol.GetTrophyListAsync();
                foreach (var set in sets)
                    ParseTrophySet(set);

                // Game names come from tropmeta titleMetadata — the real title,
                // not a guess. Fall back to the mounted-games list or the TID.
                var mounted = await _protocol.GetGameListAsync();
                var nameByTitle = mounted.ToDictionary(g => g.TitleId, g => g.Name, StringComparer.OrdinalIgnoreCase);
                foreach (var set in sets)
                {
                    if (string.IsNullOrEmpty(set.GameName))
                        set.GameName = !string.IsNullOrEmpty(set.TitleId)
                            ? (nameByTitle.TryGetValue(set.TitleId, out var gn) ? gn : set.TitleId)
                            : set.NpCommunicationId;
                }

                var apps = await _protocol.GetRunningAppsAsync();
                var ps4 = await LoadPs4TrophySetAsync(apps, nameByTitle);
                var disk = await LoadDiskPs4SetsAsync(sets, nameByTitle,
                    apps.Any(a => a.TitleId.StartsWith("CUSA", StringComparison.OrdinalIgnoreCase) ||
                                  a.TitleId.StartsWith("PPSA", StringComparison.OrdinalIgnoreCase)));
                if (ps4 != null)
                {
                    // what the running game says replaces what its file says
                    var files = disk.Where(s => s.TitleId == ps4.TitleId).ToList();
                    ps4.IconPack = files.FirstOrDefault()?.IconPack ?? "";
                    // with several profiles there is no telling whose game this is
                    if (files.Count == 1)
                    {
                        ps4.FileUser = files[0].FileUser;
                        foreach (var t in ps4.Trophies) t.HasFile = true;
                    }
                    disk.RemoveAll(s => s.TitleId == ps4.TitleId);
                    sets.Add(ps4);
                }
                sets.AddRange(disk);
                // games read once whose files are no longer on the console
                sets.AddRange(LoadCachedPs4Sets(ps4?.TitleId)
                    .Where(c => !disk.Any(d => d.TitleId == c.TitleId)));

                _trophySets = sets;

                var users = sets.Where(s => !string.IsNullOrEmpty(s.UserId))
                    .GroupBy(s => s.UserId)
                    .Select(g => g.First().UserName.Length > 0 ? g.First().UserName : g.Key)
                    .OrderBy(u => u)
                    .ToList();
                await Dispatcher.UIThread.InvokeAsync(() =>
                {
                    var prevSel = TrophyUserComboBox.SelectedItem as TrophyProfile;
                    var items = new List<TrophyProfile>();
                    if (users.Count > 1)
                        items.Add(new TrophyProfile(null, "All Profiles"));
                    foreach (var u in users)
                        items.Add(new TrophyProfile(u, "Profile {0}"));
                    if (items.Count == 0)
                        items.Add(new TrophyProfile(null, "No profiles"));
                    TrophyUserComboBox.ItemsSource = items;
                    int idx = prevSel != null ? items.IndexOf(prevSel) : -1;
                    TrophyUserComboBox.SelectedIndex = idx >= 0 ? idx : 0;
                });

                await Dispatcher.UIThread.InvokeAsync(() => ApplyTrophySetFilter());
                Log($"🏆 {sets.Count} trophy sets, {sets.Sum(s => s.TotalCount)} trophies total");

                // Lazy-load set icons + trophy icons on a side connection so the
                // main command channel stays responsive.
                _ = Task.Run(async () =>
                {
                    await LoadTrophyIconsAsync(sets);
                    await LoadPs4IconsAsync(sets, trophies: false);
                });
            }
            catch (Exception ex)
            {
                TrophyStatusText.Text = Loc.T("error");
                Log($"❌ Trophy load failed: {ex.Message}");
            }
            finally { _trophyLoading = false; }
        }

        // The running PS4 game is asked directly: it is the only source of the
        // trophy names. Closed games are read from their files (TrophiesPs4.cs).
        private async Task<PS5TrophySet?> LoadPs4TrophySetAsync(List<PS5RunningApp> apps, Dictionary<string, string> nameByTitle)
        {
            var app = apps.FirstOrDefault(a => a.TitleId.StartsWith("CUSA", StringComparison.OrdinalIgnoreCase));
            if (app == null) return null;

            var (ok, text) = await _protocol.TrophyPs4Async("list");
            if (!ok)
            {
                // the game is still running, so keep what was already read
                // rather than let it vanish from the list
                Log($"⚠️ PS4 trophies: {text}");
                var kept = _trophySets.FirstOrDefault(s => s.IsPs4 && s.TitleId == app.TitleId);
                if (kept == null)
                    await ShowMessageAsync(Loc.T("The PS4 game did not answer. Bring it to the screen and press 🔄.\n\n{0}", text), "PS4");
                return kept;
            }

            var lines = text.Split('\n', StringSplitOptions.RemoveEmptyEntries);
            var head = lines.Length > 0 ? lines[0].Split('\t') : Array.Empty<string>();
            if (head.Length < 5 || head[0] != "PS4") return null;

            var name = head[2].Length > 0 ? head[2]
                : nameByTitle.TryGetValue(app.TitleId, out var known) ? known : app.TitleId;
            var set = new PS5TrophySet
            {
                IsPs4 = true,
                NpCommunicationId = "PS4",
                TitleId = app.TitleId,
                GameName = $"{name} (PS4)",
                StateKnown = true
            };

            foreach (var line in lines.Skip(1))
            {
                var f = line.Split('\t');
                if (f.Length < 7 || !int.TryParse(f[0], out int id)) continue;
                long.TryParse(f[4], out long unix);
                set.Trophies.Add(new PS5Trophy
                {
                    Id = id,
                    IsPs4 = true,
                    Grade = f[1] switch { "1" => "P", "2" => "G", "3" => "S", "4" => "B", _ => "" },
                    IsUnlocked = f[2] == "1",
                    Hidden = f[3] == "1",
                    UnlockedTime = unix > 0 ? DateTimeOffset.FromUnixTimeSeconds(unix).LocalDateTime : null,
                    Name = f[5].Length > 0 ? f[5] : Loc.T("Trophy {0}", id),
                    Detail = f[6],
                    StateKnown = true
                });
            }
            SaveCachedPs4Set(set);
            return set;
        }

        // ---- PS4 sets already read ------------------------------------------
        // Kept on this device so they stay listed after the game is closed.

        private static string Ps4TrophyCacheFile => OperatingSystem.IsAndroid()
            ? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "PS5Suite", "ps5suite_ps4_trophies.json")
            : "ps5suite_ps4_trophies.json";

        private static JsonObject ReadPs4Cache()
        {
            try
            {
                if (File.Exists(Ps4TrophyCacheFile))
                    return JsonNode.Parse(File.ReadAllText(Ps4TrophyCacheFile)) as JsonObject ?? new JsonObject();
            }
            catch (Exception ex) { Console.WriteLine($"[Trophy] PS4 cache unreadable: {ex.Message}"); }
            return new JsonObject();
        }

        private void SaveCachedPs4Set(PS5TrophySet set)
        {
            try
            {
                var trophies = new JsonArray();
                foreach (var t in set.Trophies)
                    trophies.Add(new JsonObject
                    {
                        ["id"] = t.Id, ["grade"] = t.Grade, ["unlocked"] = t.IsUnlocked, ["hidden"] = t.Hidden,
                        ["time"] = t.UnlockedTime is { } w ? new DateTimeOffset(w).ToUnixTimeSeconds() : 0L,
                        ["name"] = t.Name, ["detail"] = t.Detail
                    });
                var all = ReadPs4Cache();
                all[set.TitleId] = new JsonObject
                {
                    ["name"] = set.GameName,
                    ["read"] = DateTimeOffset.Now.ToUnixTimeSeconds(),
                    ["trophies"] = trophies
                };
                var dir = Path.GetDirectoryName(Ps4TrophyCacheFile);
                if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
                File.WriteAllText(Ps4TrophyCacheFile, all.ToJsonString());
            }
            catch (Exception ex) { Log($"⚠️ PS4 trophies not remembered: {ex.Message}"); }
        }

        private List<PS5TrophySet> LoadCachedPs4Sets(string? liveTitle)
        {
            var sets = new List<PS5TrophySet>();
            try
            {
                foreach (var entry in ReadPs4Cache())
                {
                    if (entry.Key == liveTitle || entry.Value is not JsonObject game) continue;
                    var read = DateTimeOffset.FromUnixTimeSeconds((long)game["read"]!).LocalDateTime;
                    var set = new PS5TrophySet
                    {
                        IsPs4 = true, IsCached = true, NpCommunicationId = "PS4", TitleId = entry.Key,
                        GameName = (string)game["name"]!, StateKnown = true,
                        Note = Loc.T("Last read {0}", read.ToString("yyyy-MM-dd HH:mm"))
                    };
                    foreach (var node in (JsonArray)game["trophies"]!)
                    {
                        long unix = (long)node!["time"]!;
                        set.Trophies.Add(new PS5Trophy
                        {
                            IsPs4 = true, StateKnown = true,
                            Id = (int)node["id"]!, Grade = (string)node["grade"]!,
                            IsUnlocked = (bool)node["unlocked"]!, Hidden = (bool)node["hidden"]!,
                            UnlockedTime = unix > 0 ? DateTimeOffset.FromUnixTimeSeconds(unix).LocalDateTime : null,
                            Name = (string)node["name"]!, Detail = (string)node["detail"]!
                        });
                    }
                    sets.Add(set);
                }
            }
            catch (Exception ex) { Console.WriteLine($"[Trophy] PS4 cache skipped: {ex.Message}"); }
            return sets;
        }

        // ---- unlock all -----------------------------------------------------

        private bool _unlockAllRunning;
        private bool _unlockAllStop;
        private bool _unlockAllAsking;

        // One trophy at a time, the way a single unlock works; a click while it
        // runs stops it after the trophy in progress.
        private async void TrophyUnlockAll_Click(object? sender, RoutedEventArgs e)
        {
            if (_unlockAllRunning) { _unlockAllStop = true; return; }
            if (_unlockAllAsking) return;   // a double click would ask twice
            _unlockAllAsking = true;
            try { await UnlockAllAsync(); }
            finally { _unlockAllAsking = false; }
        }

        private async Task UnlockAllAsync()
        {
            if (TrophySetsListBox.SelectedItem is not PS5TrophySet set) { Log("⚠️ Select a game set first"); return; }
            if (!_protocol.IsConnected) { Log("❌ Not connected to PS5"); return; }

            // the platinum is not asked for: the console awards it itself
            var locked = set.Trophies.Where(t => t.CanUnlock).ToList();
            if (locked.Count == 0) { await ShowMessageAsync(Loc.T("No locked trophies to unlock in this game."), "🏆"); return; }
            if (!await EnsureTrophyGameRunningAsync(set)) return;

            var question = Loc.T("Unlock all {0} locked trophies of \"{1}\"?\n\n", locked.Count, set.GameName)
                + (set.IsPs4
                    ? Loc.T("To be able to undo this you need a 💾 Backup made earlier with the game closed.")
                    : Loc.T("A snapshot is saved first, so ↩ Restore can roll this back on the console."))
                + "\n\n" + Loc.T("If these trophies are synced with PSN, this can get your account banned. You use this at your own risk.");
            if (!await ShowConfirmAsync(question)) return;

            bool snapshotted = false;
            if (!set.IsPs4)
            {
                var (saved, why) = await _protocol.TrophyBackupAsync($"snap:{set.NpCommunicationId}");
                snapshotted = saved;
                if (saved) Log($"💾 Backup: {why}");
                else if (!await ShowConfirmAsync(Loc.T("The snapshot could not be saved ({0}). Unlock anyway?", why))) return;
            }

            bool ps4 = set.IsPs4;
            string title = set.TitleId, npwr = set.NpCommunicationId, uid = set.UserId;
            int done = 0, confirmed = 0;
            var ids = locked.Select(t => t.Id).ToHashSet();
            bool cutShort = false;
            _unlockAllRunning = true;
            _unlockAllStop = false;
            _trophyPolling = true;
            TrophyUnlockAllButton.Content = Loc.T("⏹ Stop");
            try
            {
                int failedInARow = 0;
                for (int i = 0; i < locked.Count; i++)
                {
                    // never let an unlock land on a game launched in the meantime
                    if (_unlockAllStop || !_protocol.IsConnected ||
                        !(await _protocol.GetRunningAppsAsync()).Any(a => string.Equals(a.TitleId, title, StringComparison.OrdinalIgnoreCase)))
                    {
                        cutShort = true;
                        break;
                    }
                    TrophyStatusText.Text = Loc.T("Unlocking {0}/{1}…", i + 1, locked.Count);
                    var spec = $"unlock:{locked[i].Id}";
                    var (ok, msg) = ps4
                        ? await _protocol.TrophyPs4Async(spec)
                        : await _protocol.TrophyUnlockAsync(snapshotted ? spec + ":batch" : spec);
                    if (msg.Contains("dead=1"))
                    {
                        Log($"❌ The game stopped answering: {msg}");
                        cutShort = true;
                        break;
                    }
                    if (ok && (ps4 || System.Text.RegularExpressions.Regex.IsMatch(msg, @"\bok=[1-9]")))
                    {
                        done++;
                        failedInARow = 0;
                        Log($"🏆 {msg}");
                    }
                    else
                    {
                        Log($"❌ Trophy {locked[i].Id} unlock failed: {msg}");
                        if (++failedInARow >= 3) { cutShort = true; break; }
                    }
                    await Task.Delay(1000);
                }

                // the console writes a PS5 game's trophy state late
                foreach (var ms in ps4 ? new[] { 1000 } : new[] { 3000, 12000, 25000 })
                {
                    if (done == 0 || !_protocol.IsConnected) break;
                    await Task.Delay(ms);
                    await RefreshTrophiesAsync();
                    // count what the list shows now, not what was only sent
                    confirmed = _trophySets
                        // a running PS4 game is listed under another id than its file
                        .FirstOrDefault(s => s.TitleId == title && (ps4 ? s.IsPs4 : s.NpCommunicationId == npwr && s.UserId == uid))?
                        .Trophies.Count(t => ids.Contains(t.Id) && t.IsUnlocked) ?? 0;
                    if (confirmed >= done) break;
                }
            }
            catch (Exception ex)
            {
                cutShort = true;
                Log($"❌ Unlock all failed: {ex.Message}");
            }
            finally
            {
                _trophyPolling = false;
                _unlockAllRunning = false;
                TrophyUnlockAllButton.Content = Loc.T("🔓 Unlock All");
            }

            await ShowMessageAsync(Loc.T("{0} of {1} trophies unlocked.", confirmed, locked.Count)
                + (done > confirmed ? "\n\n" + Loc.T("{0} more were sent but do not show as unlocked yet. Press 🔄 in a moment and check the PS5.", done - confirmed) : "")
                + (cutShort || done < locked.Count ? "\n\n" + Loc.T("Stopped before the end. See the log for details.") : ""), "🏆");
        }

        private async Task<bool> RefusePs4Async(PS5TrophySet set)
        {
            if (!set.IsPs4) return false;
            await ShowMessageAsync(Loc.T("Not available for this PS4 game."), "PS4");
            return true;
        }

        private async Task UnlockPs4TrophyAsync(PS5TrophySet set, PS5Trophy trophy)
        {
            if (!await ShowConfirmAsync(
                Loc.T("Unlock trophy \"{0}\" ({1}) on the PS5?\n\n", trophy.Name, trophy.GradeDisplay) +
                Loc.T("To be able to undo this you need a 💾 Backup made earlier with the game closed."))) return;

            var (ok, msg) = await _protocol.TrophyPs4Async($"unlock:{trophy.Id}");
            if (!ok)
            {
                Log($"❌ Trophy unlock failed: {msg}");
                await ShowMessageAsync(
                    Loc.T("\"{0}\" could not be unlocked. See the log for details.", trophy.Name), Loc.T("Unlock failed"));
                return;
            }
            Log($"🏆 {msg}");
            await RefreshTrophiesAsync();
        }

        // tropconf.json → ids/grades/hidden/groups; tropmeta_<lang>.json →
        // title name + per-trophy name/detail. Id strings ("0000") map to
        // icon files trop0000.png.
        private void ParseTrophySet(PS5TrophySet set)
        {
            try
            {
                var confGrades = new Dictionary<string, (string grade, bool hidden, string group)>();
                using (var doc = JsonDocument.Parse(set.TropConfJson))
                {
                    var root = doc.RootElement;
                    if (root.TryGetProperty("trophies", out var trs))
                        foreach (var t in trs.EnumerateArray())
                        {
                            string id = t.TryGetProperty("id", out var idp) ? idp.GetString() ?? "" : "";
                            if (id.Length == 0) continue;
                            string grade = t.TryGetProperty("grade", out var g) ? g.GetString() ?? "" : "";
                            bool hidden = t.TryGetProperty("hidden", out var h) && h.GetBoolean();
                            string group = t.TryGetProperty("groupId", out var gr) ? gr.GetString() ?? "" : "";
                            // Normalize numeric ids so "7"/"007"/"0007" collapse
                            // to one entry — mixed formats would list (and
                            // count) the same trophy twice.
                            string key = int.TryParse(id, out int idNum) ? idNum.ToString() : id;
                            confGrades[key] = (grade, hidden, group);
                        }
                }

                var names = new Dictionary<string, (string name, string detail)>();
                var groupNames = new Dictionary<string, string>();
                string? titleName = null;
                if (set.TropMetaJson.Length > 0)
                {
                    using var doc = JsonDocument.Parse(set.TropMetaJson);
                    if (doc.RootElement.TryGetProperty("metadata", out var meta))
                    {
                        if (meta.TryGetProperty("titleMetadata", out var tm) &&
                            tm.TryGetProperty("name", out var tn))
                            titleName = tn.GetString();
                        if (meta.TryGetProperty("groupMetadata", out var gms))
                            foreach (var g in gms.EnumerateArray())
                            {
                                string id = g.TryGetProperty("id", out var i) ? i.GetString() ?? "" : "";
                                string name = g.TryGetProperty("name", out var n) ? n.GetString() ?? "" : "";
                                if (id.Length > 0)
                                    groupNames[int.TryParse(id, out int gnum) ? gnum.ToString() : id] = name;
                            }
                        if (meta.TryGetProperty("trophyMetadata", out var tms))
                            foreach (var t in tms.EnumerateArray())
                            {
                                string id = t.TryGetProperty("id", out var i) ? i.GetString() ?? "" : "";
                                string name = t.TryGetProperty("name", out var n) ? n.GetString() ?? "" : "";
                                string det = t.TryGetProperty("detail", out var d) ? d.GetString() ?? "" : "";
                                if (id.Length > 0)
                                    names[int.TryParse(id, out int tnum) ? tnum.ToString() : id] = (name, det);
                            }
                    }
                }

                if (!string.IsNullOrEmpty(titleName)) set.GameName = titleName;

                set.Trophies.Clear();
                foreach (var kv in confGrades.OrderBy(k => int.TryParse(k.Key, out int n) ? n : int.MaxValue))
                {
                    var (grade, hidden, group) = kv.Value;
                    names.TryGetValue(kv.Key, out var nd);
                    set.Trophies.Add(new PS5Trophy
                    {
                        Id = int.TryParse(kv.Key, out int idNum) ? idNum : 0,
                        Name = string.IsNullOrEmpty(nd.name) ? Loc.T("Trophy {0}", kv.Key) : nd.name,
                        Detail = nd.detail ?? "",
                        Grade = grade,
                        Hidden = hidden,
                        GroupId = groupNames.TryGetValue(
                            int.TryParse(group, out int gnum) ? gnum.ToString() : group,
                            out var gn) ? gn : group,
                        StateKnown = false   // TRPTITLE.DAT parse decides below — honest "—" if unknown
                    });
                }

                ApplyTrpTitleState(set);
            }
            catch (Exception ex)
            {
                Console.WriteLine($"[Trophy] parse failed for {set.NpCommunicationId}: {ex.Message}");
            }
        }

        // TRPTITLE.DAT (T2PD) — per-trophy unlock state, reversed from a real
        // user dump (verified: Witcher 3 set, 76/79 unlocked, missing trophies
        // 0=P/9=S/10=G match PSN progress exactly).
        //
        // Layout essentials:
        //   record stream of typed entries: u32be type | u32be size | 8B | body[size]
        //   type 0x500 (size 0xC0): trophy def record — body+0x00 u32be trophy id
        //   type 0x700 (size 0xB0): group state record — body+0x00 u32be group idx,
        //                           body+0x30 unlock bitmask for that group
        //   A global unlock bitmask (bit i = trophy id i, LSB-first) exists
        //   elsewhere in the file; we locate it by scanning for a zero-padded
        //   window whose set bits ⊆ [0,total) and whose popcount equals the
        //   union of the group masks (self-validating — no trust without match).
        private void ApplyTrpTitleState(PS5TrophySet set)
        {
            var d = set.TrpTitleData;
            if (d.Length < 0x200 || d[0] != 'T' || d[1] != '2' || d[2] != 'P' || d[3] != 'D')
                return;

            static bool IsRec(byte[] d, int o, byte typeHi, byte szLo)
                => o + 8 <= d.Length && d[o] == 0 && d[o + 1] == 0 &&
                   d[o + 2] == typeHi && d[o + 3] == 0 &&
                   d[o + 4] == 0 && d[o + 5] == 0 && d[o + 6] == 0 && d[o + 7] == szLo;

            // 1) trophy range from the 0x500 definition records (max id + 1).
            // Some sets drop the def record for a trophy that exists elsewhere
            // (seen live: conf lists id 49, def records stop at 48, and its
            // 0x800 row still carries the real state — it would display "-"
            // forever). Take the max over defs AND conf AND rows below.
            int maxId = -1;
            for (int o = 0x200; o + 0x14 <= d.Length; o += 4)
            {
                if (!IsRec(d, o, 5, 0xC0)) continue;
                int id = (d[o + 0x10] << 24) | (d[o + 0x11] << 16) | (d[o + 0x12] << 8) | d[o + 0x13];
                if (id < 512 && id > maxId) maxId = id;
            }
            // 1.5) per-trophy state rows (0x800 records) — parsed before the
            // mask stage because a row id can out-range the def records too:
            //   body+0x00 u32be trophy id, +0x04 u32be unlocked flag,
            //   +0x10 u64be unlock time — microseconds since 0001-01-01 UTC
            //   (verified against trophy_tracker.db: rec with ts 0xE31C37B254CD80
            //    decodes to 2026-09-24T11:14:14Z, the file's last_update).
            //   Custom-protocol rows instead store a 32-byte signature block at
            //   +0x10..+0x2F and move the real time to +0x30/+0x40 (verified on
            //   GoW NPWR22392 id14/46, NPWR24170 id31, Onimusha id9/41 — the
            //   +0x30 value decodes to the correct unlock date).
            var rowState = new Dictionary<int, (bool unlocked, DateTime when)>();
            var epoch = new DateTime(1, 1, 1, 0, 0, 0, DateTimeKind.Utc);
            DateTime? DecTs(long v)
            {
                if (v <= 0) return null;
                try
                {
                    var t = (epoch + TimeSpan.FromTicks(v * 10)).ToLocalTime();
                    return (t.Year >= 2001 && t.Year <= 2100) ? t : null;
                }
                catch { return null; }
            }
            int rowMax = -1;
            for (int o = 0x800; o + 0x10 + 0x18 <= d.Length; o += 4)
            {
                if (!IsRec(d, o, 8, 0x50)) continue;
                int id = (d[o + 0x10] << 24) | (d[o + 0x11] << 16) | (d[o + 0x12] << 8) | d[o + 0x13];
                if (id < 0 || id >= 512) continue;
                if (id > rowMax) rowMax = id;
                int fl = (d[o + 0x14] << 24) | (d[o + 0x15] << 16) | (d[o + 0x16] << 8) | d[o + 0x17];
                long ts = 0, ts2 = 0, ts3 = 0;
                for (int j = 0; j < 8; j++) ts = (ts << 8) | d[o + 0x20 + j];
                if (o + 0x58 <= d.Length)
                {
                    for (int j = 0; j < 8; j++) ts2 = (ts2 << 8) | d[o + 0x40 + j];
                    for (int j = 0; j < 8; j++) ts3 = (ts3 << 8) | d[o + 0x50 + j];
                }
                // bit0 = earned; upper bits are per-game flags (LNEE rows use
                // 0x11 = earned|notified — a bare "== 1" misses them entirely).
                // NOTE: nonzero ts is NOT an earn marker — locked rows carry
                // signature/custom-protocol data in that field on some titles.
                bool unlocked = (fl & 1) != 0;
                DateTime when = default;
                if (unlocked)
                    when = DecTs(ts) ?? DecTs(ts2) ?? DecTs(ts3) ?? default;
                rowState[id] = (unlocked, when);
            }
            if (rowMax > maxId) maxId = rowMax;
            int nbits = maxId + 1, nb = (nbits + 7) / 8;

            // 2) union of the per-group unlock masks (0x700 records, past headers)
            var unionMask = new byte[nb];
            int groupRecs = 0;
            for (int o = 0x800; o + 0x10 + 0x30 + nb <= d.Length; o += 4)
            {
                if (!IsRec(d, o, 7, 0xB0)) continue;
                groupRecs++;
                int mo = o + 0x10 + 0x30;
                for (int j = 0; j < nb; j++) unionMask[j] |= d[mo + j];
            }
            if (groupRecs == 0) return;

            int unionPop = 0;
            bool strayBits = false;
            for (int i = 0; i < nb * 8; i++)
            {
                if (((unionMask[i >> 3] >> (i & 7)) & 1) == 0) continue;
                if (i >= nbits) { strayBits = true; break; }
                unionPop++;
            }

            byte[] mask;
            string maskSrc;
            if (strayBits)
            {
                // Newer titles (e.g. Onimusha NPWR49248_00) keep hash/random
                // bytes in the group record's mask field — it is NOT an unlock
                // bitmask there. Fall back to the per-trophy state rows, which
                // carry the real earned flag at body+0x04.
                if (rowState.Count == 0) return;
                maskSrc = "rows(stray-mask)";
                mask = new byte[nb];
                foreach (var kv in rowState)
                    if (kv.Value.unlocked)
                        mask[kv.Key >> 3] |= (byte)(1 << (kv.Key & 7));
            }
            else if (unionPop == 0)
            {
                maskSrc = "empty";
                mask = new byte[nb];             // state records exist → truly all locked
            }
            else
            {
                // 3) global mask: bits ⊆ [0,nbits), popcount == unionPop, zero tail
                byte[]? found = null;
                for (int o = 0x200; o + nb + 4 <= d.Length && found == null; o += 8)
                {
                    int pop = 0; bool ok = true;
                    for (int j = 0; j < nb; j++)
                    {
                        int b = d[o + j];
                        for (int bit = 0; bit < 8; bit++)
                            if (((b >> bit) & 1) != 0)
                            {
                                if (j * 8 + bit >= nbits) { ok = false; break; }
                                pop++;
                            }
                        if (!ok) break;
                    }
                    if (!ok || pop != unionPop) continue;
                    if (d[o + nb] != 0 || d[o + nb + 1] != 0 || d[o + nb + 2] != 0 || d[o + nb + 3] != 0)
                        continue;
                    found = new byte[nb];
                    Array.Copy(d, o, found, 0, nb);
                }
                if (found == null)
                {
                    // Multi-group sets: no single window carries the union, so
                    // the popcount scan misses. The union of the 0x700 group
                    // masks IS the authoritative per-trophy state (it is what
                    // the console reads) — apply it directly instead of
                    // falling back to rows-only, which made the list disagree
                    // with the sidebar count (sidebar=unionPop, list=rows).
                    maskSrc = "union";
                    mask = unionMask;
                }
                else
                {
                    maskSrc = "global";
                    mask = found;
                }
            }

            set.UnlockMask = mask;
            set.StateKnown = true;
            // When every configured trophy has a state row, the rows are the
            // complete truth — mask bits that land on locked rows are seen/
            // progress markers, not earns (FF Resonance NPWR58353 / MGSΔ
            // NPWR36763: disjoint mask+row sets doubled the count 4→8, 2→4).
            // With incomplete row coverage the mask still fills the gaps
            // (platted sets keep unlocks whose rows are absent).
            bool fullRows = set.Trophies.Count > 0 &&
                set.Trophies.All(t => t.Id >= 0 && t.Id < nbits && rowState.ContainsKey(t.Id));
            var maskOnlyIds = new List<int>();
            var rowOnlyIds = new List<int>();
            foreach (var t in set.Trophies)
            {
                if (t.Id < 0 || t.Id >= nbits) continue;
                bool maskBit = ((mask[t.Id >> 3] >> (t.Id & 7)) & 1) != 0;
                bool unlocked = maskBit;
                DateTime? when = null;
                if (rowState.TryGetValue(t.Id, out var rs))
                {
                    // When a state row exists, the row's earned flag is
                    // authoritative — mask bits can be seen/progress markers
                    // (false unlocks: daemon sets the mask but never
                    // completes the award, leaving no timestamp).
                    unlocked = rs.unlocked && (rs.when != default || maskBit);
                    if (!maskBit && rs.unlocked) rowOnlyIds.Add(t.Id);
                    if (maskBit && !rs.unlocked) maskOnlyIds.Add(t.Id);
                    if (rs.when != default) when = rs.when;
                }
                else if (maskBit)
                {
                    maskOnlyIds.Add(t.Id);
                }
                t.StateKnown = true;
                t.IsUnlocked = unlocked;
                t.UnlockedTime = when;
            }
            string diff = "";
            if (maskOnlyIds.Count > 0) diff += $" maskOnly=[{string.Join(",", maskOnlyIds)}]";
            if (rowOnlyIds.Count > 0) diff += $" rowOnly=[{string.Join(",", rowOnlyIds)}]";
            if (fullRows && maskOnlyIds.Count > 0) diff += " veto";
            Log($"🏆 {(set.GameName.Length > 0 ? set.GameName : set.NpCommunicationId)} ({set.NpCommunicationId}, uid {(set.UserId.Length > 0 ? set.UserId : "-")}):" +
                $" {set.Trophies.Count(t => t.IsUnlocked)}/{set.Trophies.Count}" +
                $" [conf={set.Trophies.Count} maxId={maxId} rows={rowState.Count}" +
                $" groups={groupRecs} union={unionPop}{(strayBits ? " stray" : "")} mask={maskSrc}{diff}]");
        }

        // Debug-unlock path: the daemon binds the trophy commId from the RUNNING
        // game process, so we verify the matching title is actually running first.
        private async Task<bool> EnsureTrophyGameRunningAsync(PS5TrophySet set)
        {
            var apps = await _protocol.GetRunningAppsAsync();
            if (!string.IsNullOrEmpty(set.TitleId) &&
                apps.Any(a => string.Equals(a.TitleId, set.TitleId, StringComparison.OrdinalIgnoreCase)))
                return true;
            if (apps.Count == 0)
            {
                Log($"⚠️ No game running on the PS5 — launch '{set.GameName}' first (the trophy API binds to the running game).");
                await ShowMessageAsync(
                    Loc.T("The game is not running on the PS5.\n\nLaunch \"{0}\" first — trophies can only be unlocked while the matching game is running (the unlock goes through the game's own trophy pipeline).", set.GameName),
                    Loc.T("Launch the game first"));
            }
            else
            {
                Log($"⚠️ Running title is '{apps[0].Name}' but the selected set belongs to '{set.TitleId}'. Launch the matching game first.");
                await ShowMessageAsync(
                    Loc.T("A different title is running: \"{0}\".\n\nLaunch \"{1}\" ({2}) first — trophies can only be unlocked while the matching game is running.", apps[0].Name, set.GameName, set.TitleId),
                    Loc.T("Launch the game first"));
            }
            return false;
        }

        private async Task RunTrophyUnlockAsync(PS5TrophySet set, PS5Trophy trophy)
        {
            var sw = Stopwatch.StartNew();
            var (ok, msg) = await _protocol.TrophyUnlockAsync($"unlock:{trophy.Id}");
            // The payload also answers with data when the event post failed —
            // the outcome is in the "ok=N fail=N" counters of the message.
            if (!ok || !System.Text.RegularExpressions.Regex.IsMatch(msg, @"\bok=[1-9]"))
            {
                Log($"❌ Trophy unlock failed: {msg}");
                await ShowMessageAsync(
                    Loc.T("\"{0}\" could not be unlocked. See the log for details.", trophy.Name), Loc.T("Unlock failed"));
                return;
            }
            Log($"🏆 {msg} ({sw.ElapsedMilliseconds} ms)");

            // Every refresh builds new set and trophy objects, so the trophy
            // has to be looked up again by id each time.
            string npwr = set.NpCommunicationId, uid = set.UserId;
            int id = trophy.Id;
            bool IsNowUnlocked() => _trophySets.Any(s =>
                s.NpCommunicationId == npwr && (uid.Length == 0 || s.UserId == uid) &&
                s.Trophies.Any(t => t.Id == id && t.IsUnlocked));

            // The daemon holds trophy state in memory and flushes
            // TRPTITLE.DAT lazily (observed ~10-30s after the award).
            // Poll until the trophy flips to unlocked, or give up after the
            // last interval. _trophyPolling suppresses the tab-switch
            // auto-load so it doesn't pile extra refreshes on these polls.
            bool unlocked = false;
            _trophyPolling = true;
            try
            {
                foreach (var ms in new[] { 1500, 6000, 15000, 30000 })
                {
                    await Task.Delay(ms);
                    if (!_protocol.IsConnected) return;
                    await RefreshTrophiesAsync();
                    unlocked = IsNowUnlocked();
                    if (unlocked) break;
                }
            }
            finally { _trophyPolling = false; }

            if (unlocked)
                Log($"✅ Trophy \"{trophy.Name}\" is unlocked");
            else
            {
                Log($"⚠️ Trophy \"{trophy.Name}\" still shows as locked after {sw.Elapsed.TotalSeconds:0}s");
                await ShowMessageAsync(
                    Loc.T("The request was sent, but \"{0}\" still shows as locked.\n\n", trophy.Name) +
                    Loc.T("Check the trophy list on the PS5. It is credited to the profile that is signed in to the running game."),
                    Loc.T("Not confirmed"));
            }
        }

        private async void TrophyUnlock_Click(object? sender, RoutedEventArgs e)
        {
            if (sender is not Button { DataContext: PS5Trophy t }) return;
            if (t.IsUnlocked) { Log("⚠️ Trophy is already unlocked"); return; }
            if (TrophySetsListBox.SelectedItem is not PS5TrophySet set) return;
            if (!await EnsureTrophyGameRunningAsync(set)) return;
            if (set.IsPs4) { await UnlockPs4TrophyAsync(set, t); return; }
            if (!await ShowConfirmAsync(
                Loc.T("Unlock trophy \"{0}\" ({1}) on the PS5?\n\n", t.Name, t.GradeDisplay) +
                Loc.T("The unlock goes through the running game's own UDS event pipeline — it is permanent and fires a real trophy notification."))) return;
            await RunTrophyUnlockAsync(set, t);
        }


        private async void TrophyRefresh_Click(object? sender, RoutedEventArgs e)
        {
            if (!_protocol.IsConnected) { Log("❌ Not connected to PS5"); return; }
            Log("🔄 Refreshing trophies...");
            await RefreshTrophiesAsync();
        }

        private async void TrophyBackup_Click(object? sender, RoutedEventArgs e)
        {
            if (TrophySetsListBox.SelectedItem is not PS5TrophySet set) { Log("⚠️ Select a game set first"); return; }
            if (!_protocol.IsConnected) { Log("❌ Not connected to PS5"); return; }
            if (set.IsPs4)
            {
                if (set.FileUser.Length == 0) await RefusePs4Async(set);
                else await BackupPs4Async(set);
                return;
            }
            var (ok, msg) = await _protocol.TrophyBackupAsync($"snap:{set.NpCommunicationId}");
            Log(ok ? $"💾 Backup: {msg}" : $"❌ Backup failed: {msg}");
            if (ok)
                await ShowMessageAsync(
                    Loc.T("Snapshot saved for \"{0}\" ({1}).\n\n", set.GameName, msg) +
                    Loc.T("Stats + events + TRPTITLE.DAT are stored on the console at\n") +
                    "/user/data/ps5suite/trophy_backup/ — last 10 kept per game.\n" +
                    Loc.T("Use ↩ Restore to roll back any bad unlock/reset."),
                    Loc.T("💾 Backup saved"));
            else
                await ShowMessageAsync(Loc.T("Backup failed:\n{0}", msg), Loc.T("Error"));
        }

        private async void TrophyRestore_Click(object? sender, RoutedEventArgs e)
        {
            if (TrophySetsListBox.SelectedItem is not PS5TrophySet set) { Log("⚠️ Select a game set first"); return; }
            if (!_protocol.IsConnected) { Log("❌ Not connected to PS5"); return; }
            if (set.IsPs4)
            {
                if (set.FileUser.Length == 0) await RefusePs4Async(set);
                else await RestorePs4Async(set);
                return;
            }

            var (ok, msg) = await _protocol.TrophyBackupAsync($"list:{set.NpCommunicationId}");
            if (!ok) { Log($"❌ Restore failed: {msg}"); return; }

            // Lines "uid|unixts" — newest wins, prefer the set's own profile.
            long bestTs = -1; string? bestUid = null;
            foreach (var line in msg.Split('\n', StringSplitOptions.RemoveEmptyEntries))
            {
                var parts = line.Split('|');
                if (parts.Length != 2 || !long.TryParse(parts[1], out long ts)) continue;
                if (parts[0] != set.UserId) continue;
                if (ts > bestTs) { bestTs = ts; bestUid = parts[0]; }
            }
            if (bestUid == null)
            {
                // Fallback: any profile's snapshot (multi-user console).
                foreach (var line in msg.Split('\n', StringSplitOptions.RemoveEmptyEntries))
                {
                    var parts = line.Split('|');
                    if (parts.Length != 2 || !long.TryParse(parts[1], out long ts)) continue;
                    if (ts > bestTs) { bestTs = ts; bestUid = parts[0]; }
                }
            }
            if (bestUid == null) { Log("💾 No backups found for this set — press 💾 Backup first"); return; }

            var stamp = DateTimeOffset.FromUnixTimeSeconds(bestTs).LocalDateTime;
            if (!await ShowConfirmAsync(
                Loc.T("Restore \"{0}\" trophy state for profile {1} from snapshot {2}?\n\n", set.GameName, bestUid, stamp) +
                Loc.T("The current state is snapshotted first, then stats.dat + events.dat + TRPTITLE.DAT are overwritten with the backup. Reopen the game afterwards."))) return;

            var (rok, rmsg) = await _protocol.TrophyBackupAsync($"restore:{set.NpCommunicationId}:{bestUid}:{bestTs}");
            if (rok)
            {
                Log($"↩ {rmsg}");
                await Task.Delay(600);
                await RefreshTrophiesAsync();
                await ShowMessageAsync(Loc.T("{0}.\n\nReopen the game on the console so the daemon re-reads the restored state.", rmsg), Loc.T("↩ Restore complete"));
            }
            else { Log($"❌ Restore failed: {rmsg}"); await ShowMessageAsync(Loc.T("Restore failed:\n{0}", rmsg), Loc.T("Error")); }
        }

        // ---- unlock dates ---------------------------------------------------

        private async void TrophyDate_Click(object? sender, RoutedEventArgs e)
        {
            if (sender is not Button { DataContext: PS5Trophy t }) return;
            if (TrophySetsListBox.SelectedItem is not PS5TrophySet set) return;
            if (!await EnsureNoGameRunningAsync()) return;

            var picked = await ShowTrophyDateDialogAsync(
                Loc.T("New date for \"{0}\"", t.Name), t.UnlockedTime ?? DateTime.Now, null);
            if (picked == null) return;
            await ApplyTrophyDatesAsync(set, new[] { (t.Id, picked.Value.from) });
        }

        private async void TrophyDateAll_Click(object? sender, RoutedEventArgs e)
        {
            if (TrophySetsListBox.SelectedItem is not PS5TrophySet set) { Log("⚠️ Select a game set first"); return; }
            if (set.IsPs4 && set.FileUser.Length == 0) { await RefusePs4Async(set); return; }
            // the order they were earned in, the platinum last
            var earned = set.Trophies.Where(t => t.CanSetDate)
                .OrderBy(t => t.Grade == "P" ? 1 : 0)
                .ThenBy(t => t.UnlockedTime ?? DateTime.MaxValue)
                .ThenBy(t => t.Id)
                .ToList();
            if (earned.Count == 0) { await ShowMessageAsync(Loc.T("No unlocked trophies in this game."), "📅"); return; }
            if (!await EnsureNoGameRunningAsync()) return;

            var dated = earned.Where(t => t.UnlockedTime != null).Select(t => t.UnlockedTime!.Value).ToList();
            var picked = await ShowTrophyDateDialogAsync(
                Loc.T("New dates for {0} unlocked trophies of \"{1}\"", earned.Count, set.GameName),
                dated.Count > 0 ? dated.Min() : DateTime.Now.AddDays(-7),
                dated.Count > 0 ? dated.Max() : DateTime.Now);
            if (picked == null) return;

            var (from, to) = picked.Value;
            long span = (long)(to - from).TotalSeconds;
            var offsets = earned.Select(_ => span > 0 ? Random.Shared.NextInt64(span + 1) : 0).OrderBy(s => s).ToList();
            await ApplyTrophyDatesAsync(set, earned.Select((t, i) => (t.Id, from.AddSeconds(offsets[i]))).ToArray());
        }

        private async Task<bool> EnsureNoGameRunningAsync()
        {
            if (!_protocol.IsConnected) { Log("❌ Not connected to PS5"); return false; }
            var apps = await _protocol.GetRunningAppsAsync();
            if (apps.Count == 0) return true;
            await ShowMessageAsync(
                Loc.T("Close the game on the PS5 first — dates can only be changed while no game is running."), "📅");
            return false;
        }

        private async Task<(DateTime from, DateTime to)?> ShowTrophyDateDialogAsync(string heading, DateTime start, DateTime? end)
        {
            (DateTime, DateTime)? result = null;
            await OverlayDialogs.ShowAsync(close =>
            {
                TextBlock Line(string text, double size = 12, string colour = "#FFFFFF") => new()
                {
                    Text = text, FontSize = size, TextWrapping = Avalonia.Media.TextWrapping.Wrap,
                    Foreground = Avalonia.Media.Brush.Parse(colour), Margin = new Avalonia.Thickness(0, 0, 0, 8)
                };
                // a calendar for the day and a 24-hour picker for the time
                (Control view, Func<DateTime?> read) Picker(DateTime value)
                {
                    var day = new CalendarDatePicker
                    {
                        SelectedDate = value.Date,
                        DisplayDate = value.Date,
                        DisplayDateStart = new DateTime(2013, 1, 1),
                        DisplayDateEnd = DateTime.Today,
                        FirstDayOfWeek = CultureInfo.CurrentCulture.DateTimeFormat.FirstDayOfWeek,
                        HorizontalAlignment = Avalonia.Layout.HorizontalAlignment.Stretch
                    };
                    var time = new TimePicker
                    {
                        ClockIdentifier = "24HourClock",
                        SelectedTime = new TimeSpan(value.Hour, value.Minute, 0),
                        HorizontalAlignment = Avalonia.Layout.HorizontalAlignment.Stretch
                    };
                    var row = new StackPanel { Spacing = 6, Margin = new Avalonia.Thickness(0, 0, 0, 12) };
                    row.Children.Add(day);
                    row.Children.Add(time);
                    return (row, () => day.SelectedDate is { } d && time.SelectedTime is { } h
                        ? DateTime.SpecifyKind(d.Date + h, DateTimeKind.Local) : null);
                }

                var panel = new StackPanel();
                panel.Children.Add(Line(heading, 16));
                var from = Picker(start);
                (Control view, Func<DateTime?> read)? to = end == null ? null : Picker(end.Value);
                panel.Children.Add(Line(Loc.T(to == null ? "Date and time" : "From date")));
                panel.Children.Add(from.view);
                if (to != null)
                {
                    panel.Children.Add(Line(Loc.T("To date")));
                    panel.Children.Add(to.Value.view);
                    panel.Children.Add(Line(Loc.T("The times are spread at random between the two, keeping the order you earned them in."), 11, "#AAAAAA"));
                }
                panel.Children.Add(Line(Loc.T("If these trophies are synced with PSN, changing their dates can get your account banned. You use this at your own risk."), 11, "#E5C07B"));
                var error = Line("", 11, "#F48771");
                error.IsVisible = false;
                panel.Children.Add(error);

                static bool Valid(DateTime? v) => v is { } d && d.Year >= 2013 && d <= DateTime.Now;

                var buttons = new StackPanel { Orientation = Avalonia.Layout.Orientation.Horizontal, HorizontalAlignment = Avalonia.Layout.HorizontalAlignment.Right, Spacing = 10 };
                var ok = new Button { Content = Loc.T("Set date") };
                ok.Click += (_, _) =>
                {
                    var a = from.read();
                    var b = to == null ? a : to.Value.read();
                    string? problem = !Valid(a) || !Valid(b) ? Loc.T("Pick a date and time between 2013 and now.")
                        : a > b ? Loc.T("\"From\" must not be after \"To\".") : null;
                    if (problem != null) { error.Text = problem; error.IsVisible = true; return; }
                    result = (a!.Value, b!.Value);
                    close();
                };
                var cancel = new Button { Content = Loc.T("Cancel") };
                cancel.Click += (_, _) => close();
                buttons.Children.Add(ok);
                buttons.Children.Add(cancel);
                panel.Children.Add(buttons);
                return panel;
            }, maxWidth: 440);
            return result;
        }

        private async Task ApplyTrophyDatesAsync(PS5TrophySet set, (int id, DateTime when)[] dates)
        {
            if (set.IsPs4) { await ApplyPs4DatesAsync(set, dates); return; }
            var list = string.Join(",", dates.Select(d => $"{d.id}={new DateTimeOffset(d.when).ToUnixTimeSeconds()}"));
            var (ok, msg) = await _protocol.TrophyDateAsync($"{set.NpCommunicationId}:{set.UserId}:{list}");
            if (!ok)
            {
                Log($"❌ Date change failed: {msg}");
                await ShowMessageAsync(Loc.T("Date change failed:\n{0}", msg), Loc.T("Error"));
                return;
            }
            Log($"📅 {msg}");
            await RefreshTrophiesAsync();
            await ShowMessageAsync(Loc.T("Dates changed. Check them in the Trophies app on the PS5. ↩ Restore undoes the change."), "📅");
        }

        private async void TrophySetsListBox_SelectionChanged(object? sender, SelectionChangedEventArgs e)
        {
            if (TrophySetsListBox.SelectedItem is not PS5TrophySet set) return;
            TrophyItemsListBox.ItemsSource = null;
            TrophyItemsListBox.ItemsSource = set.Trophies;
            TrophyStatusText.Text = Loc.T("{0} — {1} trophies", set.GameName, set.TotalCount);

            // Load this set's trophy icons if not already fetched.
            if (set.Trophies.Any(t => t.Icon == null))
                _ = Task.Run(() => set.IsPs4
                    ? LoadPs4IconsAsync(new List<PS5TrophySet> { set }, trophies: true)
                    : LoadTrophyItemIconsAsync(set));
        }

        private async Task LoadTrophyIconsAsync(List<PS5TrophySet> sets)
        {
            try
            {
                using var side = await OpenSideLinkAsync();
                if (side == null) return;
                var proto = side.Link;
                foreach (var set in sets.Where(s => !s.IsPs4))
                {
                    // icon0_<lang>.png is the set cover; fall back to plain icon0.png.
                    foreach (var cand in new[] { "icon0_en-US.png", "icon0.png" })
                    {
                        var bytes = await proto.GetTrophyIconAsync(set.NpCommunicationId, cand);
                        if (bytes == null || bytes.Length == 0) continue;
                        await Dispatcher.UIThread.InvokeAsync(() =>
                        {
                            try { set.Icon = new Bitmap(new MemoryStream(bytes)); } catch { }
                        });
                        break;
                    }
                }
            }
            catch { }
        }

        private async Task LoadTrophyItemIconsAsync(PS5TrophySet set)
        {
            try
            {
                using var side = await OpenSideLinkAsync();
                if (side == null) return;
                var proto = side.Link;
                foreach (var t in set.Trophies)
                {
                    if (t.Icon != null) continue;
                    var bytes = await proto.GetTrophyIconAsync(set.NpCommunicationId, $"trop{t.Id:0000}.png");
                    if (bytes == null || bytes.Length == 0) continue;
                    await Dispatcher.UIThread.InvokeAsync(() =>
                    {
                        try { t.Icon = new Bitmap(new MemoryStream(bytes)); } catch { }
                    });
                    if (!_protocol.IsConnected) break;
                }
            }
            catch { }
        }
    }
}
