// SPDX-License-Identifier: MIT
// The frozen effective inputs of a boot mod (chapter 08 §4.4): what a later runtime load of the mod compares against the boot generation
// that holds its content.
//
// Files: every file of the mod's folder, at any depth, except what is never an input or is written while the game runs:
//   - names starting with "." at any depth (.disabled, .kiln-source.json, the launcher's .kiln-cooked-prev-* and other markers and
//     temporary files) and "*.kiln-tmp";
//   - at the top of the folder: *.deps.json and *.runtimeconfig.json (no loader reads them; a deploy leaves them out), Kiln.Api.dll,
//     a Kiln.*.dll that Kiln.Host has beside it and the other files of those (Kiln.*.pdb, .xml): the loader takes Kiln's assemblies
//     from the host, never from the mod, and a deploy leaves them out; unless the manifest names one as its entry assembly or an export;
//   - the mod's data folder and kiln/config, should they lie inside the mod's folder (what the mod and Kiln write while they run).
// Everything else counts, so a file OnBoot reads itself is covered wherever it is in the folder. Each file counts by its content. A JSON
// file (*.json) counts by its parsed value with key order kept: a tool that re-writes it with other white space, comments, line endings or
// a byte-order mark changes nothing, any other edit does. A file that does not parse counts by its bytes. A link is not followed: its
// target counts as its content.
//
// Speed: a file's digest is kept in this process by its full path, size and last write time, so a second reading (the check at the
// commit, every later load of the mod) hashes only the files whose size or time changed. The first reading of a start hashes all. A file
// written in the last two seconds is not kept (a coarse file time could hide a second edit of the same size).
//
// Configuration: Config.Register works in OnBoot (read only). Each config the mod's OnBoot registered is frozen by its effective values
// (Config.BootValues: the file's values validated and clamped, else the defaults), not by the file's bytes: the runtime registration's
// canonical rewrite of the file changes nothing. A later load compares them with the values the file gives now (BootConfigs.Changed).
using System.Buffers;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace Kiln.Host;

/// <summary>A boot mod's frozen inputs: each input file's digest by its path in the mod folder (with "/"), one hash over all of them, and
/// the configs its OnBoot read.</summary>
internal sealed class BootInputs
{
    /// <summary>A JSON file larger than this counts by its bytes (it is not parsed to be compared).</summary>
    internal const int MaxParsed = 16 << 20;

    private readonly SortedDictionary<string, string> _files;

    private BootInputs(SortedDictionary<string, string> files, string hash, bool changedDuringBoot)
    {
        _files = files;
        Hash = hash;
        ChangedDuringBoot = changedDuringBoot;
    }

    /// <summary>Each input's digest (lower-case hex SHA-256 of its counted content), by path.</summary>
    public IReadOnlyDictionary<string, string> Files => _files;

    /// <summary>One SHA-256 over every path and digest, in ordinal path order: the fingerprint the IR envelope carries.</summary>
    public string Hash { get; }

    /// <summary>The inputs differed between the author's OnBoot and the commit: what the generation holds matches neither, so no
    /// later load matches it.</summary>
    public bool ChangedDuringBoot { get; }

    /// <summary>Why the inputs could not be read (they then match no later reading), or null.</summary>
    public string? Error { get; private init; }

    /// <summary>The configs the mod's OnBoot registered, with the effective values it read.</summary>
    public IReadOnlyList<Config.BootValues> Configs { get; private init; } = [];

    /// <summary>The direct non-optional dependents that <c>OnBoot</c> observed through <see cref="ModContext.Dependents"/>,
    /// and the files it read through them; null when <c>OnBoot</c> never read <c>Dependents</c>.</summary>
    public BootDependentInputs? Dependents { get; private init; }

    /// <summary>How the reading went: files, bytes, how many were hashed (the others came from the digest cache), milliseconds.</summary>
    public (int Files, long Bytes, int Hashed, long Milliseconds) Cost { get; private init; }

    /// <summary>These inputs with the configs the mod's OnBoot read.</summary>
    public BootInputs WithConfigs(IReadOnlyList<Config.BootValues> configs) =>
        new(_files, Hash, ChangedDuringBoot) { Error = Error, Configs = configs, Dependents = Dependents, Cost = Cost };

    /// <summary>These inputs with the dependents the mod's OnBoot read.</summary>
    public BootInputs WithDependents(BootDependentInputs dependents) =>
        new(_files, Hash, ChangedDuringBoot) { Error = Error, Configs = Configs, Dependents = dependents, Cost = Cost };

    /// <summary>These inputs marked as changed while the boot phase ran.</summary>
    public BootInputs WithChangedDuringBoot() =>
        new(_files, Hash, true) { Error = Error, Configs = Configs, Dependents = Dependents, Cost = Cost };

    /// <summary>The inputs of the mod in <paramref name="directory"/> as they are now. <paramref name="runtime"/>: folders written
    /// while the game runs (the mod's data folder, kiln/config), left out should they lie inside it. Never throws: a reading that
    /// fails has <see cref="Error"/> set (the boot phase goes on; such a mod loads again only after a restart).</summary>
    public static BootInputs Read(string directory, params string[] runtime) => ReadPackage(directory, null, runtime);

    internal static BootInputs ReadPackage(string directory, ModPackage? package, params string[] runtime)
    {
        var files = new SortedDictionary<string, string>(StringComparer.Ordinal);
        var started = System.Diagnostics.Stopwatch.StartNew();
        var walk = new Walker(files, package, runtime.Where(r => r.Length > 0).Select(Full).ToArray());
        try
        {
            var root = new DirectoryInfo(directory);
            if (root.Exists)
            {
                walk.Own = OwnAssemblies(Path.Combine(directory, Manifest.FileName));
                walk.Folder(root, "", 0);
                walk.Hash();
            }
        }
        catch (Exception e)
        {
            return new BootInputs(files, "", false) { Error = $"{e.GetType().Name}: {e.Message}" };
        }
        return new BootInputs(files, Root(files), false) { Cost = (files.Count, walk.Bytes, walk.Hashed, started.ElapsedMilliseconds) };
    }

    /// <summary>The inputs read before the author's OnBoot, checked against <paramref name="now"/> (read at the commit): unchanged, or
    /// marked <see cref="ChangedDuringBoot"/>.</summary>
    public BootInputs Recheck(BootInputs now) => Error == null && now.Error == null && now.Hash == Hash
            ? this
            : new BootInputs(_files, Hash, true) { Error = Error ?? now.Error, Configs = Configs, Dependents = Dependents, Cost = Cost };

    /// <summary>What differs from <paramref name="frozen"/> in this reading, as "path changed", "path added", "path removed" (ordinal order).</summary>
    public List<string> Differences(BootInputs frozen)
    {
        var list = new List<string>();
        foreach (var (path, digest) in frozen.Files)
            if (!Files.TryGetValue(path, out var now)) list.Add($"{path} removed");
            else if (now != digest) list.Add($"{path} changed");
        foreach (var path in Files.Keys)
            if (!frozen.Files.ContainsKey(path)) list.Add($"{path} added");
        list.Sort(StringComparer.Ordinal);
        return list;
    }

    // ---- the walk ----

    private static readonly string HostDirectory = Path.GetDirectoryName(typeof(BootInputs).Assembly.Location) ?? "";

    /// <summary>Digests by full path, with the size and write time they were made for (this process only).</summary>
    private static readonly Dictionary<string, (long Length, long Ticks, string Digest)> Digests = new(StringComparer.Ordinal);

    private static string Full(string path) => Path.TrimEndingDirectorySeparator(Path.GetFullPath(path));

    private sealed class Walker(SortedDictionary<string, string> files, ModPackage? package, string[] runtime)
    {
        public HashSet<string> Own = new(StringComparer.OrdinalIgnoreCase);
        public long Bytes;
        public int Hashed;
        // the files the digest cache does not answer, hashed after the walk, several at a time
        private readonly List<(string Key, string Path, long Length, long Ticks)> _unknown = [];

        public void Folder(DirectoryInfo dir, string path, int depth)
        {
            if (depth > 0 && dir.LinkTarget is { } link)
            {
                files[path + "/"] = Digest(Encoding.UTF8.GetBytes("link:" + link));
                return;
            }
            if (depth > 32)
            {
                files[path + "/"] = Digest(Encoding.UTF8.GetBytes("too-deep"));
                return;
            }
            var full = Full(dir.FullName);
            if (depth > 0 && runtime.Any(r => string.Equals(r, full, OperatingSystem.IsWindows() ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal)))
                return;
            foreach (var e in Safe(dir.EnumerateFileSystemInfos))
            {
                if (!Counted(e.Name, depth)) continue;
                var at = path.Length == 0 ? e.Name : path + "/" + e.Name;
                if (e is DirectoryInfo d) Folder(d, at, depth + 1);
                else if (e is FileInfo f) File(f, at);
            }
        }

        private bool Counted(string name, int depth)
        {
            if (name.StartsWith('.') || name.EndsWith(".kiln-tmp", StringComparison.OrdinalIgnoreCase)) return false;
            if (depth > 0) return true;
            if (name.EndsWith(".deps.json", StringComparison.OrdinalIgnoreCase) || name.EndsWith(".runtimeconfig.json", StringComparison.OrdinalIgnoreCase)) return false;
            if (name.StartsWith("Kiln.", StringComparison.Ordinal))
            {
                var extension = Path.GetExtension(name);
                var assembly = Path.GetFileNameWithoutExtension(name) + ".dll";
                if ((extension.Equals(".dll", StringComparison.OrdinalIgnoreCase) ||
                     extension.Equals(".pdb", StringComparison.OrdinalIgnoreCase) ||
                     extension.Equals(".xml", StringComparison.OrdinalIgnoreCase)) &&
                    Shared(assembly) && !Own.Contains(assembly)) return false;
            }
            return true;
        }

        private void File(FileInfo file, string path)
        {
            if (file.LinkTarget is { } link)
            {
                files[path] = Digest(Encoding.UTF8.GetBytes("link:" + link));
                return;
            }
            long length, ticks;
            try
            {
                length = file.Length;
                ticks = file.LastWriteTimeUtc.Ticks;
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                files[path] = Digest(Encoding.UTF8.GetBytes("unreadable"));
                return;
            }
            Bytes += length;
            var key = file.FullName;
            if (package != null && length > ModPackage.Block && !Parsed(path, length) && package.HasFileStamp(path))
            {
                try
                {
                    if (package.CheckedDigest(path, key, length) is { } sha)
                    {
                        files[path] = sha;
                        return;
                    }
                }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
                // Never fall back to a time-only cache hit after a failed identity check.
                _unknown.Add((key, path, length, ticks));
                return;
            }
            lock (Digests)
                if (Digests.TryGetValue(key, out var known) && known.Length == length && known.Ticks == ticks)
                {
                    files[path] = known.Digest;
                    return;
                }
            _unknown.Add((key, path, length, ticks));
        }

        /// <summary>The digests the walk left open. Several files at a time: a large mod has thousands.</summary>
        public void Hash()
        {
            var digests = new string?[_unknown.Count];  // null: it could not be read
            OnCores.For(_unknown.Count, i => _unknown[i].Length, (i, buffer) => digests[i] = Read(_unknown[i], buffer));
            for (var i = 0; i < digests.Length; i++)
            {
                if (digests[i] is { } digest) Hashed++;
                // readable later: a change (fail closed)
                else digest = Digest(Encoding.UTF8.GetBytes("unreadable"));
                files[_unknown[i].Path] = digest;
            }
        }

        // A JSON file takes many times its size while it is parsed: one of more than this at a time.
        private const long LargeJson = 256 * 1024;
        private static readonly object ParsingLarge = new();

        private static bool Parsed(string path, long length) =>
            length <= MaxParsed && path.EndsWith(".json", StringComparison.OrdinalIgnoreCase);

        private static string? Read((string Key, string Path, long Length, long Ticks) file, OnCores.Buffer buffer)
        {
            var (key, path, length, ticks) = file;
            string digest;
            long read;
            try
            {
                if (Parsed(path, length))
                {
                    (string, long) Json()
                    {
                        using var input = System.IO.File.OpenRead(key);
                        if (input.Length != length) throw new IOException("boot input changed while reading");
                        var bytes = GC.AllocateUninitializedArray<byte>((int)length);
                        input.ReadExactly(bytes);
                        return (Digest(JsonContent(bytes)), bytes.LongLength);
                    }
                    if (length <= LargeJson) (digest, read) = Json();
                    else
                        lock (ParsingLarge) (digest, read) = Json();
                }
                else
                {
                    // never whole in memory: a mod's assets can be hundreds of MB
                    using var stream = new FileStream(key, FileMode.Open, FileAccess.Read, FileShare.Read);
                    (var sha, read) = OnCores.Hash(stream, buffer);
                    digest = Convert.ToHexStringLower(sha);
                }
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException or System.Security.SecurityException)
            {
                return null;
            }
            // kept only when the file did not change while it was read, and not when it was written in the last two seconds: a file system
            // stamps times coarsely (milliseconds on Linux), so a quick second edit of the same size could carry the same time (as git's
            // index, a racily clean entry is hashed again)
            if (read == length && DateTime.UtcNow.Ticks - ticks > 2 * TimeSpan.TicksPerSecond &&
                new FileInfo(key) is { Exists: true } after && after.Length == length && after.LastWriteTimeUtc.Ticks == ticks)
                lock (Digests) Digests[key] = (length, ticks, digest);
            return digest;
        }
    }

    /// <summary>An assembly every mod takes from Kiln.Host, not from its folder (ModLoadContext): Kiln.Api, and Kiln's shared Kiln.*.</summary>
    private static bool Shared(string file) =>
        file.Equals("Kiln.Api.dll", StringComparison.OrdinalIgnoreCase) ||
        (file.StartsWith("Kiln.", StringComparison.Ordinal) && HostDirectory.Length > 0 && System.IO.File.Exists(Path.Combine(HostDirectory, file)));

    /// <summary>The assemblies the manifest names (entryAssembly, exports): loaded from the mod's folder whatever their name.</summary>
    private static HashSet<string> OwnAssemblies(string manifest)
    {
        var own = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        try
        {
            if (JsonNode.Parse(System.IO.File.ReadAllText(manifest), documentOptions: new JsonDocumentOptions { CommentHandling = JsonCommentHandling.Skip, AllowTrailingCommas = true }) is JsonObject m)
            {
                if (m["entryAssembly"] is JsonValue e && e.TryGetValue<string>(out var entry)) own.Add(entry);
                if (m["exports"] is JsonArray exports)
                    foreach (var x in exports)
                        if (x is JsonValue v && v.TryGetValue<string>(out var name)) own.Add(name);
            }
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException or ArgumentException or InvalidOperationException) { }
        return own;
    }

    private static IEnumerable<T> Safe<T>(Func<IEnumerable<T>> list)
    {
        try { return list().ToList(); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or System.Security.SecurityException) { return []; }
    }

    /// <summary>A JSON file's counted content: its value written again without white space, comments or a byte-order mark, key order kept;
    /// its bytes when it does not parse (or is larger than <see cref="MaxParsed"/>).</summary>
    internal static byte[] JsonContent(byte[] bytes)
    {
        if (bytes.Length > MaxParsed) return bytes;
        try
        {
            var span = bytes.AsSpan();
            if (span.StartsWith((ReadOnlySpan<byte>)[0xEF, 0xBB, 0xBF])) span = span[3..];
            var node = JsonNode.Parse(span, documentOptions: new JsonDocumentOptions { CommentHandling = JsonCommentHandling.Skip, AllowTrailingCommas = true });
            return Encoding.UTF8.GetBytes("json:" + (node?.ToJsonString() ?? "null"));
        }
        catch (Exception e) when (e is JsonException or ArgumentException or InvalidOperationException)
        {
            return bytes;  // not JSON (or a duplicate key, too deep): its bytes count
        }
    }

    private static string Digest(byte[] bytes) => Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();

    private static string Root(SortedDictionary<string, string> files)
    {
        using var sha = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        foreach (var (path, digest) in files) sha.AppendData(Encoding.UTF8.GetBytes(path + "\0" + digest + "\n"));
        return Convert.ToHexString(sha.GetHashAndReset()).ToLowerInvariant();
    }

    /// <summary>Test hook: forget the digest cache (a test that edits a file within the file system's time resolution).</summary>
    internal static void ForgetDigests()
    {
        lock (Digests) Digests.Clear();
    }
}

/// <summary>The direct non-optional dependents a boot mod's <c>OnBoot</c> read through <see cref="ModContext.Dependents"/>,
/// and the files, existence probes and directory listings it made through each dependent's <see cref="ModFiles"/>. A boot
/// mod that never reads <c>Context.Dependents</c> has none and pays nothing.</summary>
internal sealed class BootDependentInputs
{
    private const string Missing = "missing", Unreadable = "unreadable";

    internal sealed class Entry(string id, string version)
    {
        public string Id { get; } = id;
        public string Version { get; } = version;
        public SortedDictionary<string, string> Files { get; } = new(StringComparer.Ordinal);
        public SortedDictionary<string, bool> Exists { get; } = new(StringComparer.Ordinal);
        public SortedDictionary<string, IReadOnlyList<string>> Enumerations { get; } = new(StringComparer.Ordinal);
    }

    private readonly object _gate = new();
    private readonly Dictionary<string, Entry> _byId;
    private bool _active = true;

    public IReadOnlyList<Entry> Entries { get; }

    public BootDependentInputs(IEnumerable<(string Id, string Version)> entries)
    {
        var list = entries.OrderBy(e => e.Id, StringComparer.Ordinal).Select(e => new Entry(e.Id, e.Version)).ToArray();
        Entries = list;
        _byId = list.ToDictionary(e => e.Id, StringComparer.Ordinal);
    }

    /// <summary>Stops recording once <c>OnBoot</c> returns (a leftover callback cannot mutate frozen boot inputs).</summary>
    public void Freeze()
    {
        lock (_gate) _active = false;
    }

    public ModFiles.IObserver ObserverFor(string id) => new Observer(this, _byId[id]);

    /// <summary>What differs between this frozen observation and <paramref name="current"/>, in ordinal order.</summary>
    public List<string> Compare(IReadOnlyList<DependentMod> current, string? onlyId = null)
    {
        var changes = new HashSet<string>(StringComparer.Ordinal);
        var nowById = current.ToDictionary(d => d.Id, StringComparer.Ordinal);
        foreach (var entry in Entries)
        {
            if (onlyId is not null && entry.Id != onlyId) continue;
            if (!nowById.TryGetValue(entry.Id, out var now))
            {
                changes.Add($"{entry.Id} {entry.Version} removed");
                continue;
            }
            if (!string.Equals(now.Version, entry.Version, StringComparison.Ordinal))
            {
                changes.Add($"{entry.Id} {entry.Version} -> {now.Version}");
                continue;
            }
            foreach (var (path, frozen) in entry.Files)
            {
                var digest = DigestOfFile(path, now.Files);
                if (digest == frozen) continue;
                changes.Add(frozen == Missing ? $"{entry.Id}/{path} added"
                    : digest == Missing ? $"{entry.Id}/{path} removed"
                    : $"{entry.Id}/{path} changed");
            }
            foreach (var (path, frozen) in entry.Exists)
            {
                if (entry.Files.ContainsKey(path)) continue;
                bool exists;
                try { exists = now.Files.Exists(path); }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException or System.Security.SecurityException)
                {
                    changes.Add($"{entry.Id}/{path} unreadable");
                    continue;
                }
                if (exists != frozen) changes.Add($"{entry.Id}/{path} {(exists ? "added" : "removed")}");
            }
            foreach (var (dir, frozen) in entry.Enumerations)
            {
                IReadOnlyList<string> paths;
                try { paths = now.Files.Enumerate(dir); }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException or System.Security.SecurityException)
                {
                    changes.Add($"{entry.Id}/{(dir.Length == 0 ? "." : dir)} unreadable");
                    continue;
                }
                if (frozen.SequenceEqual(paths, StringComparer.Ordinal)) continue;
                var was = new HashSet<string>(frozen, StringComparer.Ordinal);
                var isNow = new HashSet<string>(paths, StringComparer.Ordinal);
                foreach (var p in frozen)
                    if (!isNow.Contains(p)) changes.Add($"{entry.Id}/{p} removed");
                foreach (var p in paths)
                    if (!was.Contains(p)) changes.Add($"{entry.Id}/{p} added");
            }
        }
        foreach (var now in current)
            if (!_byId.ContainsKey(now.Id))
                changes.Add($"{now.Id} {now.Version} added");
        var list = changes.ToList();
        list.Sort(StringComparer.Ordinal);
        return list;
    }

    private static string DigestOfBytes(string path, byte[] bytes) =>
        Convert.ToHexStringLower(SHA256.HashData(path.EndsWith(".json", StringComparison.OrdinalIgnoreCase) ? BootInputs.JsonContent(bytes) : bytes));

    private static string DigestOfFile(string normalizedPath, ModFiles files)
    {
        try
        {
            var isJson = normalizedPath.EndsWith(".json", StringComparison.OrdinalIgnoreCase);
            // Large unpacked entries are checked by size on open. Compare the bytes the mod sees,
            // even for a same-size edit on disk, rather than the archive's recorded digest.
            using var stream = files.OpenCore(normalizedPath);
            var buf = ArrayPool<byte>.Shared.Rent(81920);
            try
            {
                if (isJson)
                {
                    using var ms = new MemoryStream();
                    using var sha = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
                    var overLimit = false;
                    int read;
                    while ((read = stream.Read(buf, 0, buf.Length)) > 0)
                    {
                        if (!overLimit)
                        {
                            if (ms.Length + read <= BootInputs.MaxParsed) ms.Write(buf, 0, read);
                            else
                            {
                                overLimit = true;
                                sha.AppendData(ms.GetBuffer(), 0, (int)ms.Length);
                                ms.SetLength(0);
                                sha.AppendData(buf, 0, read);
                            }
                        }
                        else sha.AppendData(buf, 0, read);
                    }
                    return overLimit
                        ? Convert.ToHexStringLower(sha.GetHashAndReset())
                        : Convert.ToHexStringLower(SHA256.HashData(BootInputs.JsonContent(ms.ToArray())));
                }
                using var hash = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
                int n;
                while ((n = stream.Read(buf, 0, buf.Length)) > 0) hash.AppendData(buf, 0, n);
                return Convert.ToHexStringLower(hash.GetHashAndReset());
            }
            finally { ArrayPool<byte>.Shared.Return(buf); }
        }
        catch (FileNotFoundException) { return Missing; }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or System.Security.SecurityException) { return Unreadable; }
    }

    private sealed class Observer(BootDependentInputs owner, Entry entry) : ModFiles.IObserver
    {
        public void OnOpen(string path, ModFiles files, bool found)
        {
            lock (owner._gate)
                if (!owner._active || entry.Files.ContainsKey(path)) return;
            var digest = found ? DigestOfFile(path, files) : Missing;
            lock (owner._gate)
                if (owner._active) entry.Files.TryAdd(path, digest);
        }

        public void OnReadAllBytes(string path, ModFiles files, byte[]? bytes)
        {
            lock (owner._gate)
                if (!owner._active || entry.Files.ContainsKey(path)) return;
            var digest = bytes is null ? Missing : DigestOfBytes(path, bytes);
            lock (owner._gate)
                if (owner._active) entry.Files.TryAdd(path, digest);
        }

        public void OnExists(string path, bool exists)
        {
            lock (owner._gate)
                if (owner._active) entry.Exists.TryAdd(path, exists);
        }

        public void OnEnumerate(string directory, IReadOnlyList<string> paths)
        {
            lock (owner._gate)
                if (owner._active) entry.Enumerations.TryAdd(directory, paths);
        }
    }
}
