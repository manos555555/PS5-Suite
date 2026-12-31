using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Threading.Tasks;

namespace PS5Suite
{
    /// <summary>
    /// Resume for large uploads. The file goes to a temporary name on the PS5 and
    /// is renamed when every piece has arrived; which pieces have arrived is kept
    /// in a small journal on this device, so sending the same file to the same
    /// place again continues where it stopped.
    ///
    /// Piece 0 is a small head at offset 0: opening at offset 0 is what creates
    /// (and truncates) the file on the console, so it is sent once and every
    /// other piece starts further in.
    /// </summary>
    internal sealed class ResumableUpload : IDisposable
    {
        private const string PartSuffix = ".ps5part";
        private const long HeadBytes = 1024 * 1024;
        private const long MinChunk = 64L * 1024 * 1024;
        private const long MaxChunk = 128L * 1024 * 1024;   // what an interruption can cost, per lane
        private const int MaxNameLength = 230;

        public sealed class Entry
        {
            public string Remote { get; set; } = "";
            public string Part { get; set; } = "";      // carries a random token: only this attempt's file
            public string Local { get; set; } = "";
            public long Length { get; set; }
            public long Modified { get; set; }
            public long ChunkSize { get; set; }
            public HashSet<int> Done { get; set; } = new();
            public DateTime Touched { get; set; }
        }

        private static readonly object Gate = new();
        private static List<Entry>? _entries;
        private static readonly HashSet<string> InUse = new();   // part files being written right now

        /// <summary>Where the journal is kept (the tests point it elsewhere).</summary>
        internal static string StorePath { get; set; } = Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "PS5Suite", "upload_resume.json");

        private readonly Entry _entry;

        private ResumableUpload(Entry entry) => _entry = entry;

        /// <summary>The path the pieces are written to.</summary>
        public string PartPath => _entry.Part;

        public int ChunkCount => 1 + (int)((_entry.Length - HeadBytes + _entry.ChunkSize - 1) / _entry.ChunkSize);

        public (long Offset, long Size) Chunk(int index)
        {
            if (index == 0) return (0, HeadBytes);
            long offset = HeadBytes + (index - 1) * _entry.ChunkSize;
            return (offset, Math.Min(_entry.ChunkSize, _entry.Length - offset));
        }

        public bool IsDone(int index) { lock (Gate) return _entry.Done.Contains(index); }

        /// <summary>Bytes already on the console.</summary>
        public long DoneBytes
        {
            get { lock (Gate) return _entry.Done.Sum(i => Chunk(i).Size); }
        }

        /// <summary>Call once the console has confirmed the piece.</summary>
        public void MarkDone(int index)
        {
            lock (Gate)
            {
                _entry.Done.Add(index);
                _entry.Touched = DateTime.UtcNow;
                Save();
            }
        }

        /// <summary>
        /// Continue the unfinished attempt at this file if the console still has
        /// it, otherwise start a new one. Dispose when the attempt is over. <paramref name="length"/> must be larger
        /// than the head (the callers only use this for files over 100 MB).
        /// </summary>
        public static async Task<ResumableUpload> OpenAsync(PS5Protocol link, string localPath, string remotePath, long length, int lanes)
        {
            long modified = 0;
            try { modified = LocalIo.GetModifiedTicks(localPath); } catch { }

            List<Entry> mine;
            lock (Gate)
                mine = Load().Where(e => e.Remote == remotePath && e.Local == localPath && !InUse.Contains(e.Part)).ToList();

            if (mine.Count > 0)
            {
                int slash = remotePath.LastIndexOf('/');
                string parent = slash > 0 ? remotePath.Substring(0, slash) : "/";
                var listing = await link.ListDirAsync(parent);
                foreach (var e in mine)
                {
                    string leaf = e.Part.Substring(e.Part.LastIndexOf('/') + 1);
                    var found = listing.FirstOrDefault(f => !f.IsDirectory && f.Name == leaf);
                    if (found == null) continue;       // another console, or removed by hand

                    // modified == 0: the time is unknown, so nothing proves the
                    // file is still the one that was started
                    if (e.Length == length && e.Modified == modified && modified != 0 &&
                        found.Size == length && e.ChunkSize > 0 && e.Done.Contains(0))
                    {
                        lock (Gate)
                            if (InUse.Add(e.Part)) return new ResumableUpload(e);
                        continue;
                    }

                    // the file on this device changed since: that attempt is useless now
                    await link.DeleteFileAsync(e.Part);
                    lock (Gate) { Load().Remove(e); Save(); }
                }
            }

            long chunk = Math.Clamp(length / Math.Max(1, lanes * 8), MinChunk, MaxChunk);
            var fresh = new Entry
            {
                Remote = remotePath,
                Part = PartName(remotePath),
                Local = localPath,
                Length = length,
                Modified = modified,
                ChunkSize = chunk,
                Touched = DateTime.UtcNow
            };
            lock (Gate) { Load().Add(fresh); InUse.Add(fresh.Part); Save(); }
            return new ResumableUpload(fresh);
        }

        private static string PartName(string remotePath)
        {
            string token = "." + Guid.NewGuid().ToString("N").Substring(0, 8) + PartSuffix;
            int slash = remotePath.LastIndexOf('/');
            string dir = remotePath.Substring(0, slash + 1);
            string name = remotePath.Substring(slash + 1);
            while (name.Length > 1 && System.Text.Encoding.UTF8.GetByteCount(name) + token.Length > MaxNameLength)
                name = name.Substring(0, name.Length - 1);
            return dir + name + token;
        }

        /// <summary>Every piece is there: give the file its real name.</summary>
        public async Task<bool> CompleteAsync(PS5Protocol link)
        {
            if (!await link.RenameAsync(_entry.Part, _entry.Remote)) return false;
            lock (Gate) { Load().Remove(_entry); Save(); }
            return true;
        }

        public void Dispose() { lock (Gate) InUse.Remove(_entry.Part); }

        private static List<Entry> Load()
        {
            if (_entries != null) return _entries;
            try
            {
                if (File.Exists(StorePath))
                    _entries = JsonSerializer.Deserialize<List<Entry>>(File.ReadAllText(StorePath));
            }
            catch { /* unreadable journal: uploads simply start over */ }
            _entries ??= new List<Entry>();
            _entries.RemoveAll(e => DateTime.UtcNow - e.Touched > TimeSpan.FromDays(30));
            return _entries;
        }

        private static void Save()
        {
            if (_entries == null) return;
            try
            {
                if (_entries.Count > 200)
                    _entries.RemoveRange(0, _entries.Count - 200);
                Directory.CreateDirectory(Path.GetDirectoryName(StorePath)!);
                string tmp = StorePath + ".tmp";
                File.WriteAllText(tmp, JsonSerializer.Serialize(_entries));
                File.Move(tmp, StorePath, overwrite: true);
            }
            catch { /* without a journal the upload still works, it just cannot resume */ }
        }

        /// <summary>Forget what was read, so the journal is read again (tests).</summary>
        internal static void Reload() { lock (Gate) _entries = null; }
    }
}
