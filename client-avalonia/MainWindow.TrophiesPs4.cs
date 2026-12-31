using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using Avalonia.Media.Imaging;
using Avalonia.Threading;

namespace PS5Suite
{
    // PS4 trophy sets read from the console's own files, so that they are
    // listed without the game running.
    //
    // Each set is a sealed image (trophy.img + sealedkey). A COPY of it is opened
    // with the mount the save manager uses, TRPTITLE.DAT is read out of it and
    // the session is discarded: the original is never opened. Names are stored
    // encrypted, so they come from the last time the game itself was asked.
    public partial class MainWindow
    {
        private const string Ps4ProbeDir = "/data/ps5suite/trophy_probe";
        private const string Ps4ProbeImage = Ps4ProbeDir + "/trophy.img";

        private static string Ps4DataDir => OperatingSystem.IsAndroid()
            ? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "PS5Suite")
            : ".";

        private static string Ps4DiskCacheFile => Path.Combine(Ps4DataDir, "ps5suite_ps4_disk.json");

        private static string Ps4PackFile(string npwr) => Path.Combine(Ps4DataDir, "ps4_trophy_icons", npwr + ".trp");

        private static JsonObject ReadPs4DiskCache()
        {
            try
            {
                if (File.Exists(Ps4DiskCacheFile))
                    return JsonNode.Parse(File.ReadAllText(Ps4DiskCacheFile)) as JsonObject ?? new JsonObject();
            }
            catch (Exception ex) { Console.WriteLine($"[Trophy] PS4 disk cache unreadable: {ex.Message}"); }
            return new JsonObject();
        }

        private async Task<List<PS5TrophySet>> LoadDiskPs4SetsAsync(
            List<PS5TrophySet> ps5Sets, Dictionary<string, string> nameByTitle, bool gameRunning)
        {
            var result = new List<PS5TrophySet>();
            var cache = ReadPs4DiskCache();
            var fresh = new JsonObject();
            var named = ReadPs4Cache();
            bool canRead = !gameRunning, skipped = false;

            foreach (var user in await _protocol.ListDirAsync("/user/home"))
            {
                if (!user.IsDirectory || user.Name.StartsWith('.')) continue;
                var root = $"/user/home/{user.Name}/trophy/data";
                foreach (var folder in await _protocol.ListDirAsync(root))
                {
                    if (!folder.IsDirectory || !folder.Name.StartsWith("NPWR", StringComparison.Ordinal)) continue;
                    var files = await _protocol.ListDirAsync($"{root}/{folder.Name}");
                    var image = files.FirstOrDefault(f => f.Name == "trophy.img");
                    if (image == null || !files.Any(f => f.Name == "sealedkey")) continue;

                    var key = $"{user.Name}/{folder.Name}";
                    var stamp = $"{image.Size}:{image.Timestamp.Ticks}";
                    var known = cache[key] as JsonObject;

                    if (known == null || (string?)known["stamp"] != stamp)
                    {
                        if (canRead)
                        {
                            if ((await _protocol.SaveMountStatusAsync()) is { mounted: true } open && open.src != Ps4ProbeImage)
                            {
                                Log("⚠️ PS4 trophies not read: a save is mounted. Unmount it and press 🔄.");
                                canRead = false;
                            }
                            else
                            {
                                TrophyStatusText.Text = Loc.T("Reading PS4 trophies…");
                                var read = await ReadPs4ImageAsync($"{root}/{folder.Name}");
                                if (read != null)
                                {
                                    read["stamp"] = stamp;
                                    known = read;
                                }
                            }
                        }
                        else skipped = true;
                    }
                    if (known == null) continue;
                    fresh[key] = known.DeepClone();

                    var owner = ps5Sets.FirstOrDefault(s => s.UserId == user.Name)?.UserName ?? "";
                    result.Add(BuildPs4Set(known, folder.Name, user.Name, owner, named, nameByTitle));
                }
            }

            if (skipped) Log("ℹ️ PS4 trophies changed since they were last read are read again when no game is running.");
            try
            {
                Directory.CreateDirectory(Ps4DataDir);
                File.WriteAllText(Ps4DiskCacheFile, fresh.ToJsonString());
            }
            catch (Exception ex) { Log($"⚠️ PS4 trophies not remembered: {ex.Message}"); }
            return result;
        }

        private async Task<JsonObject?> ReadPs4ImageAsync(string setDir)
        {
            var temp = Path.GetTempFileName();
            try
            {
                await _protocol.CreateDirAsync("/data/ps5suite");
                await _protocol.CreateDirAsync(Ps4ProbeDir);

                // left open by a session that was cut off
                if ((await _protocol.SaveMountStatusAsync()).mounted)
                    await _protocol.SaveUnmountAsync(discard: true);

                if (!await _protocol.CopyFileAsync($"{setDir}/trophy.img", Ps4ProbeImage) ||
                    !await _protocol.CopyFileAsync($"{setDir}/sealedkey", Ps4ProbeImage + ".bin"))
                {
                    Log($"⚠️ PS4 trophies: could not copy {setDir}");
                    return null;
                }

                var (mounted, message) = await _protocol.SaveMountAsync(Ps4ProbeImage);
                if (!mounted || !message.StartsWith("MOUNTED|"))
                {
                    Log($"⚠️ PS4 trophies: {message}");
                    return null;
                }
                try
                {
                    var parts = message.Split('|');
                    var local = parts.Length > 2 ? parts[2] : "/data/save_mnt";
                    if (!await _protocol.DownloadFileAsync($"{local}/TRPTITLE.DAT", temp)) return null;
                }
                finally { await _protocol.SaveUnmountAsync(discard: true); }

                return ParsePs4Title(await File.ReadAllBytesAsync(temp));
            }
            catch (Exception ex)
            {
                Log($"⚠️ PS4 trophies: {ex.Message}");
                return null;
            }
            finally
            {
                try { File.Delete(temp); } catch { }
            }
        }

        // TRPTITLE.DAT and TRPTRANS.DAT: from 0x30 a table of
        // {type, size, -, count, -, offset}; every record has a 16 byte header of
        // its own. The offsets used below are from the start of that header.
        //   TRPTITLE 0x200 title ids, 0x500 definitions, 0x800 state,
        //            0x700/0x600 latest unlock of a group / of the set
        //   TRPTRANS 0x200 one entry per event (kind 2 = a trophy was earned)
        private static List<int> Ps4Records(byte[] d, uint type, int need)
        {
            var records = new List<int>();
            for (int o = 0x30; o + 0x20 <= d.Length; o += 0x20)
            {
                uint found = U32(d, o);
                if (found == 0) break;
                if (found != type) continue;
                long size = U32(d, o + 4), count = U32(d, o + 12), at = U32(d, o + 20);
                if (size + 16 < need || count > 1024 || at + count * (size + 16) > d.Length) break;
                for (int i = 0; i < count; i++) records.Add((int)(at + i * (size + 16)));
                break;
            }
            return records;
        }

        private static uint U32(byte[] d, int at) => BinaryPrimitives.ReadUInt32BigEndian(d.AsSpan(at, 4));
        private static ulong U64(byte[] d, int at) => BinaryPrimitives.ReadUInt64BigEndian(d.AsSpan(at, 8));

        // times are microseconds since 0001-01-01
        private const long Ps4Epoch = 62135596800L;

        private static JsonObject? ParsePs4Title(byte[] d)
        {
            var def = Ps4Records(d, 0x500, 0x28);
            var state = Ps4Records(d, 0x800, 0x30);
            if (def.Count == 0 || state.Count != def.Count) return null;

            string title = "";
            foreach (var at in Ps4Records(d, 0x200, 0x19))
            {
                var text = Encoding.ASCII.GetString(d, at + 16, 9);
                if (text.StartsWith("CUSA", StringComparison.Ordinal)) { title = text; break; }
            }

            var trophies = new JsonArray();
            for (int i = 0; i < def.Count; i++)
            {
                int a = def[i], b = state[i];
                bool unlocked = (U32(d, b + 0x14) & 1) != 0;
                long unix = unlocked ? (long)(U64(d, b + 0x20) / 1_000_000UL) - Ps4Epoch : 0;
                trophies.Add(new JsonObject
                {
                    ["id"] = (int)U32(d, a + 0x10),
                    ["grade"] = U32(d, a + 0x14) switch { 1 => "P", 2 => "G", 3 => "S", 4 => "B", _ => "" },
                    ["hidden"] = U32(d, a + 0x18) != 0,
                    ["unlocked"] = unlocked,
                    ["time"] = Math.Max(0, unix)
                });
            }
            return new JsonObject { ["title"] = title, ["trophies"] = trophies };
        }

        // Puts new unlock times (unix seconds by trophy id) into both files.
        // False, with nothing to be saved, unless every trophy was found in both.
        private static bool EditPs4Dates(byte[] title, byte[] trans, IReadOnlyDictionary<int, long> times)
        {
            var def = Ps4Records(title, 0x500, 0x28);
            var state = Ps4Records(title, 0x800, 0x30);
            var events = Ps4Records(trans, 0x200, 0x60);
            if (def.Count == 0 || state.Count != def.Count || events.Count == 0) return false;

            void Put(byte[] d, int at, ulong value) => BinaryPrimitives.WriteUInt64BigEndian(d.AsSpan(at, 8), value);

            foreach (var (id, unix) in times)
            {
                var s = state.Where(at => U32(title, at + 0x10) == id && (U32(title, at + 0x14) & 1) != 0).ToList();
                var e = events.Where(at => U32(trans, at + 0x14) == 2 && U32(trans, at + 0x40) == id).ToList();
                if (s.Count != 1 || e.Count != 1) return false;
                ulong ticks = (ulong)(unix + Ps4Epoch) * 1_000_000UL;
                Put(title, s[0] + 0x20, ticks); Put(title, s[0] + 0x28, ticks);
                Put(trans, e[0] + 0x50, ticks); Put(trans, e[0] + 0x58, ticks);
            }

            // "latest trophy" of each group and of the whole set follows along
            var group = def.ToDictionary(at => U32(title, at + 0x10), at => U32(title, at + 0x24));
            void Latest(int target, Func<uint, bool> belongs)
            {
                if (U64(title, target) == 0) return;
                var newest = state.Where(at => (U32(title, at + 0x14) & 1) != 0 &&
                        group.TryGetValue(U32(title, at + 0x10), out var g) && belongs(g))
                    .OrderByDescending(at => U64(title, at + 0x20)).FirstOrDefault();
                if (newest > 0) title.AsSpan(newest + 0x20, 16).CopyTo(title.AsSpan(target, 16));
            }
            foreach (var at in Ps4Records(title, 0x700, 0x30))
            {
                uint mine = U32(title, at + 0x10);
                Latest(at + 0x20, g => g == mine);
            }
            foreach (var at in Ps4Records(title, 0x600, 0x50))
                Latest(at + 0x40, _ => true);
            return true;
        }

        // ---- new unlock dates -------------------------------------------------
        // The only PS4 path that writes a real trophy image. The change is made
        // in a copy, read back, and only then put in place of the original; the
        // image as it was stays on the console.
        private const string Ps4KeepDir = "/data/ps5suite/trophy_before_date";

        // null when done, otherwise why not
        private async Task<string?> WritePs4DatesAsync(PS5TrophySet set, (int id, DateTime when)[] dates)
        {
            var dir = $"/user/home/{set.FileUser}/trophy/data/{set.IconPack}";
            var live = dir + "/trophy.img";
            var kept = $"{Ps4KeepDir}/{set.FileUser}_{set.IconPack}.img";
            var temp = Path.GetTempFileName();

            async Task<byte[]> Fetch(string remote) =>
                await _protocol.DownloadFileAsync(remote, temp)
                    ? await File.ReadAllBytesAsync(temp)
                    : throw new IOException($"could not read {remote}");
            async Task Copy(string from, string to)
            {
                if (!await _protocol.CopyFileAsync(from, to)) throw new IOException($"could not copy {from}");
            }
            async Task<string> Mount()
            {
                var (ok, message) = await _protocol.SaveMountAsync(Ps4ProbeImage);
                if (!ok || !message.StartsWith("MOUNTED|")) throw new IOException($"mount failed: {message}");
                var parts = message.Split('|');
                return parts.Length > 2 ? parts[2] : "/data/save_mnt";
            }

            try
            {
                if ((await _protocol.SaveMountStatusAsync()) is { mounted: true } open)
                {
                    if (open.src != Ps4ProbeImage) return "a save is mounted: unmount it first";
                    await _protocol.SaveUnmountAsync(discard: true);
                }
                await _protocol.CreateDirAsync("/data/ps5suite");
                await _protocol.CreateDirAsync(Ps4ProbeDir);
                await _protocol.CreateDirAsync(Ps4KeepDir);

                var before = await Fetch(live);
                await Copy(live, kept);
                await Copy(dir + "/sealedkey", kept + ".bin");
                await Copy(live, Ps4ProbeImage);
                await Copy(dir + "/sealedkey", Ps4ProbeImage + ".bin");

                byte[] title, trans;
                var mount = await Mount();
                bool commit = false;
                try
                {
                    title = await Fetch(mount + "/TRPTITLE.DAT");
                    trans = await Fetch(mount + "/TRPTRANS.DAT");
                    var times = dates.ToDictionary(d => d.id, d => new DateTimeOffset(d.when).ToUnixTimeSeconds());
                    if (!EditPs4Dates(title, trans, times)) return "the trophy files do not look as expected";
                    foreach (var (name, data) in new[] { ("TRPTITLE.DAT", title), ("TRPTRANS.DAT", trans) })
                    {
                        await File.WriteAllBytesAsync(temp, data);
                        if (!await _protocol.UploadFileAsync(temp, $"{mount}/{name}")) return $"could not write {name}";
                    }
                    commit = true;
                }
                finally
                {
                    var (ok, message) = await _protocol.SaveUnmountAsync(discard: !commit);
                    if (commit && !ok) throw new IOException($"the copy could not be saved: {message}");
                }

                mount = await Mount();
                try
                {
                    if (!(await Fetch(mount + "/TRPTITLE.DAT")).AsSpan().SequenceEqual(title) ||
                        !(await Fetch(mount + "/TRPTRANS.DAT")).AsSpan().SequenceEqual(trans))
                        return "the copy did not keep the change";
                }
                finally { await _protocol.SaveUnmountAsync(discard: true); }

                var prepared = await Fetch(Ps4ProbeImage);
                if ((await _protocol.GetRunningAppsAsync()).Count > 0) return "a game was started";
                if (!(await Fetch(live)).AsSpan().SequenceEqual(before)) return "the console changed the file meanwhile";

                bool placed = false;
                try
                {
                    await Copy(Ps4ProbeImage, live);
                    placed = (await Fetch(live)).AsSpan().SequenceEqual(prepared);
                }
                finally
                {
                    if (!placed) await _protocol.CopyFileAsync(kept, live);
                }
                return placed ? null : "writing failed, the previous file was put back";
            }
            catch (Exception ex) { return ex.Message; }
            finally
            {
                try { File.Delete(temp); } catch { }
            }
        }

        private PS5TrophySet BuildPs4Set(JsonObject disk, string npwr, string uid, string owner,
            JsonObject named, Dictionary<string, string> nameByTitle)
        {
            var title = (string?)disk["title"] ?? "";
            var game = named[title] as JsonObject;
            var names = new Dictionary<int, (string name, string detail)>();
            if (game?["trophies"] is JsonArray known)
                foreach (var n in known)
                    names[(int)n!["id"]!] = ((string?)n["name"] ?? "", (string?)n["detail"] ?? "");

            var set = new PS5TrophySet
            {
                IsPs4 = true, IsCached = true, StateKnown = true,
                NpCommunicationId = npwr, TitleId = title, UserId = uid, UserName = owner,
                IconPack = npwr, FileUser = uid,
                GameName = (string?)game?["name"]
                    ?? (nameByTitle.TryGetValue(title, out var mine) ? $"{mine} (PS4)"
                        : $"{(title.Length > 0 ? title : npwr)} (PS4)")
            };
            if (names.Count == 0) set.Note = Loc.T("Run the game once to see the trophy names");

            foreach (var node in (JsonArray)disk["trophies"]!)
            {
                int id = (int)node!["id"]!;
                long unix = (long)node["time"]!;
                names.TryGetValue(id, out var text);
                set.Trophies.Add(new PS5Trophy
                {
                    Id = id, IsPs4 = true, HasFile = true, StateKnown = true,
                    Grade = (string)node["grade"]!,
                    Hidden = (bool)node["hidden"]!,
                    IsUnlocked = (bool)node["unlocked"]!,
                    UnlockedTime = unix > 0 ? DateTimeOffset.FromUnixTimeSeconds(unix).LocalDateTime : null,
                    Name = string.IsNullOrEmpty(text.name) ? Loc.T("Trophy {0}", id) : text.name,
                    Detail = text.detail ?? ""
                });
            }
            return set;
        }

        private bool _ps4DatesRunning;

        private async Task ApplyPs4DatesAsync(PS5TrophySet set, (int id, DateTime when)[] dates)
        {
            if (_ps4DatesRunning) return;
            _ps4DatesRunning = true;
            string? problem;
            try
            {
                TrophyStatusText.Text = Loc.T("Changing the dates…");
                problem = await WritePs4DatesAsync(set, dates);
            }
            finally { _ps4DatesRunning = false; }

            if (problem != null)
            {
                Log($"❌ Date change failed: {problem}");
                await ShowMessageAsync(Loc.T("Date change failed:\n{0}", problem), Loc.T("Error"));
                return;
            }
            Log($"📅 {dates.Length} PS4 trophy date(s) changed; the previous file is in {Ps4KeepDir}");
            await RefreshTrophiesAsync();
            await ShowMessageAsync(Loc.T("Dates changed. Check them in the Trophies app on the PS5."), "📅");
        }

        // ---- backup and restore ----------------------------------------------
        // A backup is the game's image plus the index of the PS4 trophy list
        // (sce_trop), which all PS4 games of a profile share. The index is only
        // put back when the unlocked trophies differ: dates are not in it.
        private const string Ps4BackupDir = "/data/ps5suite/trophy_backup_ps4";
        private const int Ps4BackupsKept = 10;

        private static string Ps4DataRoot(PS5TrophySet set) => $"/user/home/{set.FileUser}/trophy/data";
        private static string Ps4BackupRoot(PS5TrophySet set) => $"{Ps4BackupDir}/{set.FileUser}_{set.IconPack}";

        private async Task CopyPs4FolderAsync(string from, string to)
        {
            var files = (await _protocol.ListDirAsync(from)).Where(f => !f.IsDirectory).ToList();
            if (!files.Any(f => f.Name == "trophy.img") || !files.Any(f => f.Name == "sealedkey"))
                throw new IOException($"no trophy image in {from}");
            foreach (var f in files)
                if (!await _protocol.CopyFileAsync($"{from}/{f.Name}", $"{to}/{f.Name}"))
                    throw new IOException($"could not copy {from}/{f.Name}");
        }

        private async Task SavePs4BackupAsync(PS5TrophySet set, string dir)
        {
            foreach (var d in new[] { "/data/ps5suite", Ps4BackupDir, Ps4BackupRoot(set), dir, dir + "/set", dir + "/index" })
                await _protocol.CreateDirAsync(d);
            await _protocol.DeleteFileAsync(dir + "/complete");
            await CopyPs4FolderAsync($"{Ps4DataRoot(set)}/{set.IconPack}", dir + "/set");
            await CopyPs4FolderAsync($"{Ps4DataRoot(set)}/sce_trop", dir + "/index");
            // written last: half a backup is never offered
            if (!await _protocol.CopyFileAsync(dir + "/set/sealedkey", dir + "/complete"))
                throw new IOException("the backup could not be completed");
        }

        // newest first
        private async Task<List<long>> ListPs4BackupsAsync(PS5TrophySet set)
        {
            var found = new List<long>();
            foreach (var d in await _protocol.ListDirAsync(Ps4BackupRoot(set)))
                if (d.IsDirectory && long.TryParse(d.Name, out long stamp) &&
                    (await _protocol.ListDirAsync($"{Ps4BackupRoot(set)}/{d.Name}")).Any(f => f.Name == "complete"))
                    found.Add(stamp);
            return found.OrderByDescending(s => s).ToList();
        }

        private async Task BackupPs4Async(PS5TrophySet set)
        {
            if (!await EnsurePs4FilesIdleAsync()) return;
            try
            {
                var stamp = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
                await SavePs4BackupAsync(set, $"{Ps4BackupRoot(set)}/{stamp}");
                foreach (var old in (await ListPs4BackupsAsync(set)).Skip(Ps4BackupsKept))
                {
                    var dir = $"{Ps4BackupRoot(set)}/{old}";
                    foreach (var sub in new[] { dir + "/set", dir + "/index", dir })
                    {
                        foreach (var f in (await _protocol.ListDirAsync(sub)).Where(f => !f.IsDirectory))
                            await _protocol.DeleteFileAsync($"{sub}/{f.Name}");
                        await _protocol.DeleteDirAsync(sub);
                    }
                }
                Log($"💾 PS4 trophy backup saved in {Ps4BackupRoot(set)}/{stamp}");
                await ShowMessageAsync(Loc.T("Backup saved for \"{0}\".", set.GameName), Loc.T("💾 Backup saved"));
            }
            catch (Exception ex)
            {
                Log($"❌ Backup failed: {ex.Message}");
                await ShowMessageAsync(Loc.T("Backup failed:\n{0}", ex.Message), Loc.T("Error"));
            }
        }

        // no game running and no save mounted: the images are then at rest
        private async Task<bool> EnsurePs4FilesIdleAsync()
        {
            if ((await _protocol.GetRunningAppsAsync()).Count > 0)
            {
                await ShowMessageAsync(Loc.T("Close the game on the PS5 first."), "PS4");
                return false;
            }
            if ((await _protocol.SaveMountStatusAsync()) is { mounted: true } open && open.src != Ps4ProbeImage)
            {
                await ShowMessageAsync(Loc.T("A save is mounted. Unmount it first."), "PS4");
                return false;
            }
            return true;
        }

        private static HashSet<int> Ps4Unlocked(JsonObject read) => ((JsonArray)read["trophies"]!)
            .Where(t => (bool)t!["unlocked"]!).Select(t => (int)t!["id"]!).ToHashSet();

        private async Task RestorePs4Async(PS5TrophySet set)
        {
            if (!await EnsurePs4FilesIdleAsync()) return;
            try
            {
                var backups = await ListPs4BackupsAsync(set);
                if (backups.Count == 0)
                {
                    await ShowMessageAsync(Loc.T("No backup found for this game. Press 💾 Backup first."), "PS4");
                    return;
                }
                var dir = $"{Ps4BackupRoot(set)}/{backups[0]}";
                var taken = DateTimeOffset.FromUnixTimeSeconds(backups[0]).LocalDateTime;
                var saved = await ReadPs4ImageAsync(dir + "/set");
                var now = await ReadPs4ImageAsync($"{Ps4DataRoot(set)}/{set.IconPack}");
                if (saved == null || now == null) throw new IOException("the trophy image could not be read");
                bool relock = !Ps4Unlocked(saved).SetEquals(Ps4Unlocked(now));

                var question = Loc.T("Restore the trophy backup of \"{0}\" from {1}?\n\nThe current state is kept on the console first.",
                    set.GameName, taken.ToString("yyyy-MM-dd HH:mm"));
                if (relock)
                {
                    question += Loc.T("\n\nTrophies unlocked after that backup will be locked again.");
                    var others = new List<string>();
                    foreach (var folder in await _protocol.ListDirAsync(Ps4DataRoot(set)))
                    {
                        if (!folder.IsDirectory || folder.Name == set.IconPack ||
                            !folder.Name.StartsWith("NPWR", StringComparison.Ordinal)) continue;
                        var image = (await _protocol.ListDirAsync($"{Ps4DataRoot(set)}/{folder.Name}"))
                            .FirstOrDefault(f => f.Name == "trophy.img");
                        if (image != null && image.Timestamp > DateTimeOffset.FromUnixTimeSeconds(backups[0]).UtcDateTime)
                            others.Add(_trophySets.FirstOrDefault(s => s.IconPack == folder.Name)?.GameName ?? folder.Name);
                    }
                    if (others.Count > 0)
                        question += Loc.T("\n\nThe PS4 trophy list is shared by all games and goes back to that time too. Other PS4 games changed since then: {0}.",
                            string.Join(", ", others));
                }
                if (!await ShowConfirmAsync(question)) return;
                if (!await EnsurePs4FilesIdleAsync()) return;

                var undo = $"{Ps4BackupRoot(set)}/before_restore";
                await SavePs4BackupAsync(set, undo);
                var parts = new List<(string part, string live)> { ("set", $"{Ps4DataRoot(set)}/{set.IconPack}") };
                if (relock) parts.Add(("index", $"{Ps4DataRoot(set)}/sce_trop"));
                bool placed = false;
                try
                {
                    foreach (var (part, live) in parts)
                    {
                        await CopyPs4FolderAsync($"{dir}/{part}", live);
                        if (!await SamePs4FileAsync($"{dir}/{part}/trophy.img", live + "/trophy.img"))
                            throw new IOException($"{live} differs after writing");
                    }
                    placed = true;
                }
                finally
                {
                    if (!placed)
                        foreach (var (part, live) in parts)
                            await CopyPs4FolderAsync($"{undo}/{part}", live);
                }
                Log($"↩ PS4 trophy backup of {taken:yyyy-MM-dd HH:mm} restored ({(relock ? "trophies and list" : "dates only")})");
                await RefreshTrophiesAsync();
                await ShowMessageAsync(Loc.T("Restored. Check it in the Trophies app on the PS5."), Loc.T("↩ Restore complete"));
            }
            catch (Exception ex)
            {
                Log($"❌ Restore failed: {ex.Message}");
                await ShowMessageAsync(Loc.T("Restore failed:\n{0}", ex.Message), Loc.T("Error"));
            }
        }

        private async Task<bool> SamePs4FileAsync(string one, string two)
        {
            var temp = Path.GetTempFileName();
            try
            {
                if (!await _protocol.DownloadFileAsync(one, temp)) return false;
                var first = await File.ReadAllBytesAsync(temp);
                if (!await _protocol.DownloadFileAsync(two, temp)) return false;
                var second = await File.ReadAllBytesAsync(temp);
                return first.AsSpan().SequenceEqual(second);
            }
            finally
            {
                try { File.Delete(temp); } catch { }
            }
        }

        // ---- icons ----------------------------------------------------------
        // TROPHY.TRP in the set's conf folder carries the PNGs unencrypted.

        private static Dictionary<string, (long at, long size)> ReadTrpIndex(byte[] d)
        {
            var index = new Dictionary<string, (long, long)>(StringComparer.OrdinalIgnoreCase);
            if (d.Length < 0x60 || BinaryPrimitives.ReadUInt32BigEndian(d) != 0xDCA24D00) return index;
            long count = BinaryPrimitives.ReadUInt32BigEndian(d.AsSpan(16));
            long entry = BinaryPrimitives.ReadUInt32BigEndian(d.AsSpan(20));
            for (long i = 0; i < count && entry >= 48 && 0x60 + (i + 1) * entry <= d.Length; i++)
            {
                var e = d.AsSpan((int)(0x60 + i * entry), (int)entry);
                int end = e[..32].IndexOf((byte)0);
                long at = (long)BinaryPrimitives.ReadUInt64BigEndian(e[32..]);
                long size = (long)BinaryPrimitives.ReadUInt64BigEndian(e[40..]);
                if (at > 0 && size > 0 && at <= d.Length - size)
                    index[Encoding.ASCII.GetString(e[..(end < 0 ? 32 : end)])] = (at, size);
            }
            return index;
        }

        private async Task<byte[]?> GetPs4PackAsync(PS5Protocol link, string npwr)
        {
            var file = Ps4PackFile(npwr);
            if (File.Exists(file)) return await File.ReadAllBytesAsync(file);

            Directory.CreateDirectory(Path.GetDirectoryName(file)!);
            var part = file + "." + Guid.NewGuid().ToString("N");
            try
            {
                if (!await link.DownloadFileAsync($"/user/trophy/conf/{npwr}/TROPHY.TRP", part)) return null;
                File.Move(part, file, true);
                return await File.ReadAllBytesAsync(file);
            }
            finally
            {
                try { File.Delete(part); } catch { }
            }
        }

        private static async Task SetIconAsync(byte[] pack, Dictionary<string, (long at, long size)> index,
            string name, Action<Bitmap> set)
        {
            if (!index.TryGetValue(name, out var e)) return;
            var png = pack.AsSpan((int)e.at, (int)e.size).ToArray();
            await Dispatcher.UIThread.InvokeAsync(() =>
            {
                try { set(new Bitmap(new MemoryStream(png))); }
                catch (Exception ex) { Console.WriteLine($"[Trophy] icon {name}: {ex.Message}"); }
            });
        }

        // the covers of all PS4 sets, or the trophy pictures of one of them
        private async Task LoadPs4IconsAsync(List<PS5TrophySet> sets, bool trophies)
        {
            try
            {
                using var side = await OpenSideLinkAsync();
                if (side == null) return;
                foreach (var set in sets.Where(s => s.IsPs4 && s.IconPack.Length > 0))
                {
                    var pack = await GetPs4PackAsync(side.Link, set.IconPack);
                    if (pack == null) continue;
                    var index = ReadTrpIndex(pack);
                    if (!trophies)
                    {
                        await SetIconAsync(pack, index, "ICON0.PNG", b => set.Icon = b);
                        continue;
                    }
                    foreach (var t in set.Trophies.Where(t => t.Icon == null))
                        await SetIconAsync(pack, index, $"TROP{t.Id:000}.PNG", b => t.Icon = b);
                }
            }
            catch (Exception ex) { Console.WriteLine($"[Trophy] PS4 icons: {ex.Message}"); }
        }
    }
}
