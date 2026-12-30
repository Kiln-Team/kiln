// SPDX-License-Identifier: MIT
using System.Collections.Concurrent;

namespace Kiln;

/// <summary>A mod's read-only content, whether installed as a folder or a <c>.kiln</c> package.
/// Paths are relative to the mod root and use <c>/</c>; lexical traversal is refused. Folder mods follow
/// links made by the user or mod manager, including targets outside the folder. Write persistent files to
/// <see cref="ModContext.DataDirectory"/> instead. A package view shows the package as it was loaded until a reload.
/// Since 0.2.0-dev.33.35 its files are read from the folder Kiln unpacked it into; one that was changed or removed there
/// (a DLL and a file up to 1 MiB are checked by content, a bigger one by size) is read from the <c>.kiln</c> itself, and
/// a read throws <see cref="IOException"/> when that has changed too. A view of a version that a reload replaced cannot
/// open files any more.</summary>
public sealed class ModFiles
{
    internal interface IObserver
    {
        void OnOpen(string path, ModFiles files, bool found);
        void OnReadAllBytes(string path, ModFiles files, byte[]? bytes);
        void OnExists(string path, bool exists);
        void OnEnumerate(string directory, IReadOnlyList<string> paths);
    }

    private readonly string _directory;
    private readonly Func<string, Stream>? _open;
    private readonly Func<string, bool>? _exists;
    private readonly Func<IEnumerable<string>>? _names;
    private readonly IObserver? _observer;
    private static readonly ConcurrentDictionary<string, (WeakReference<ModFiles> View, bool Physical)> Views = new(
        OperatingSystem.IsWindows() ? StringComparer.OrdinalIgnoreCase : StringComparer.Ordinal);

    internal ModFiles(string directory, string name, Func<string, Stream>? open = null,
        Func<string, bool>? exists = null, Func<IEnumerable<string>>? names = null,
        Func<string, (long Size, byte[] Sha256)>? recorded = null)
        : this(directory, name.Length > 0 ? name + " files" : "Mod files", open, exists, names, recorded, null)
    {
    }

    private ModFiles(string directory, string displayName, Func<string, Stream>? open,
        Func<string, bool>? exists, Func<IEnumerable<string>>? names,
        Func<string, (long Size, byte[] Sha256)>? recorded, IObserver? observer)
    {
        _directory = directory;
        DisplayName = displayName;
        _open = open; _exists = exists; _names = names;
        _observer = observer;
        Recorded = recorded;
        PhysicalDirectory = directory;
    }

    /// <summary>A view over this exact snapshot that reports file probes and reads to <paramref name="observer"/>
    /// (used in <see cref="Mod.OnBoot"/> to record boot inputs read through <see cref="ModContext.Dependents"/>).</summary>
    internal ModFiles Observe(IObserver observer) =>
        new(_directory, DisplayName, _open, _exists, _names, Recorded, observer) { PhysicalDirectory = PhysicalDirectory };

    /// <summary>A never-null name for this mod's content, suitable for diagnostics.</summary>
    public string DisplayName { get; }

    /// <summary>Opens a readable, non-writable stream. Dispose it after reading. Missing files throw
    /// <see cref="FileNotFoundException"/>; absolute paths and traversal throw <see cref="ArgumentException"/>.</summary>
    public Stream Open(string path)
    {
        path = Relative(path);
        Stream stream;
        try
        {
            stream = OpenCore(path);
        }
        catch (FileNotFoundException)
        {
            _observer?.OnOpen(path, this, found: false);
            throw;
        }
        _observer?.OnOpen(path, this, found: true);
        return stream;
    }

    internal Stream OpenCore(string normalizedPath)
    {
        if (_open is null && _directory.Length == 0) throw new FileNotFoundException("the mod has no install directory", normalizedPath);
        if (_open is not null) return _open(normalizedPath);
        var slash = normalizedPath.LastIndexOf('/');
        using var parent = ModFileDirectory.Open(_directory, slash < 0 ? "" : normalizedPath[..slash], followLinks: true);
        return parent?.Read(normalizedPath[(slash + 1)..]) ?? throw new FileNotFoundException("no mod file", normalizedPath);
    }

    /// <summary>Reads a file into a new byte array. For files larger than <see cref="Array.MaxLength"/>, use <see cref="Open"/>.</summary>
    public byte[] ReadAllBytes(string path)
    {
        path = Relative(path);
        Stream stream;
        try
        {
            if (Recorded is { } recorded && recorded(path).Size > Array.MaxLength)
                throw new IOException("File is too large for a byte array. Use Open to read it in pieces.");
            stream = OpenCore(path);
        }
        catch (FileNotFoundException)
        {
            _observer?.OnReadAllBytes(path, this, null);
            throw;
        }
        byte[] bytes;
        using (stream)
        {
            if (stream.CanSeek)
            {
                if (stream.Length > Array.MaxLength) throw new IOException("File is too large for a byte array. Use Open to read it in pieces.");
                bytes = GC.AllocateUninitializedArray<byte>((int)stream.Length);
                stream.ReadExactly(bytes);
            }
            else
            {
                using var output = new MemoryStream();
                stream.CopyTo(output);
                bytes = output.ToArray();
            }
        }
        _observer?.OnReadAllBytes(path, this, bytes);
        return bytes;
    }

    /// <summary>Whether a file exists (not a directory). Invalid paths throw <see cref="ArgumentException"/>.</summary>
    public bool Exists(string path)
    {
        path = Relative(path);
        bool exists;
        if (_exists is not null) exists = _exists(path);
        else if (_directory.Length == 0) exists = false;
        else
        {
            var slash = path.LastIndexOf('/');
            using var parent = ModFileDirectory.Open(_directory, slash < 0 ? "" : path[..slash], followLinks: true);
            exists = parent?.Named(path[(slash + 1)..], directory: false) == true;
        }
        _observer?.OnExists(path, exists);
        return exists;
    }

    /// <summary>Lists files recursively beneath a relative directory (empty means the mod root). Results are
    /// root-relative <c>/</c>-separated paths in ordinal order; a missing directory gives an empty list.</summary>
    public IReadOnlyList<string> Enumerate(string directory = "")
    {
        var prefix = Relative(directory, allowEmpty: true);
        IReadOnlyList<string> result;
        if (_names is null && _directory.Length == 0) result = [];
        else if (_names is not null)
        {
            var filter = prefix.Length > 0 ? prefix + "/" : "";
            result = _names().Where(p => !p.EndsWith('/') && p.StartsWith(filter, StringComparison.Ordinal)).Order(StringComparer.Ordinal).ToArray();
        }
        else
        {
            var paths = new List<string>();
            var comparer = OperatingSystem.IsWindows() ? StringComparer.OrdinalIgnoreCase : StringComparer.Ordinal;
            var pending = new Stack<(string Path, HashSet<string> Ancestors)>();
            pending.Push((prefix, new(comparer)));
            while (pending.TryPop(out var next))
            {
                var current = next.Path;
                using var dir = ModFileDirectory.Open(_directory, current, followLinks: true);
                if (dir is null || !next.Ancestors.Add(dir.Identity())) continue;
                foreach (var (name, attributes) in dir.Entries())
                {
                    if (!PortablePart(name)) continue;
                    var child = current.Length == 0 ? name : current + "/" + name;
                    if ((attributes & FileAttributes.Directory) != 0) pending.Push((child, new(next.Ancestors, comparer))); else paths.Add(child);
                }
            }
            paths.Sort(StringComparer.Ordinal);
            result = paths;
        }
        _observer?.OnEnumerate(prefix, result);
        return result;
    }

    private static string ViewKey(string directory)
    {
        if (OperatingSystem.IsWindows())
        {
            if (directory.StartsWith(@"\\?\UNC\", StringComparison.OrdinalIgnoreCase)) directory = @"\\" + directory[8..];
            else if (directory.StartsWith(@"\\?\", StringComparison.Ordinal) && directory.Length >= 7 &&
                Path.IsPathFullyQualified(directory[4..]) && directory[5] == ':') directory = directory[4..];
        }
        return Path.TrimEndingDirectorySeparator(Path.GetFullPath(directory));
    }

    // The trusted side of the boundary can have several spellings (e.g. a junction to the game).
    // Identify the owner directory, not the hash's target: a linked cache boundary must still be refused.
    private static string? CacheKey(string full)
    {
        var parent = Path.GetDirectoryName(full);
        if (parent is null || !Path.GetFileName(parent).Equals(".kiln-content", OperatingSystem.IsWindows() ?
            StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal) || Path.GetDirectoryName(parent) is not { } owner) return null;
        // Identity only: no pin (a folder that allows traversal but not listing still answers; renames are not blocked).
        return ModFileDirectory.IdentityOf(owner, followLinks: true) is { } id ? "\0" + id + "/" + Path.GetFileName(full) : null;
    }

    internal void Register(bool physicalOnly = false)
    {
        if (_directory.Length == 0) return;
        var source = ViewKey(_directory);
        if (IsPackage)
        {
            var view = new WeakReference<ModFiles>(this);
            var physical = ViewKey(PhysicalDirectory);
            if (CacheKey(physical) is { } cache) Views[cache] = (view, true);
            Views[physical] = (view, true);
            if (!physicalOnly) Views[source] = (view, false);
        }
        else if (!physicalOnly && Views.TryGetValue(source, out var old) && !old.Physical)
            Views.TryRemove(new(source, old)); // a folder can replace a .kiln file at the same source path
    }

    // A refused setup may have registered its files before OnLoad failed.
    // Invalidate only this view, keeping the cache's no-follow tombstone.
    internal void RetirePackage()
    {
        if (!IsPackage) return;
        foreach (var key in new[] { ViewKey(_directory), ViewKey(PhysicalDirectory) })
            if (Views.TryGetValue(key, out var view) && view.View.TryGetTarget(out var current) && current == this)
                view.View.SetTarget(null!);
    }

    internal bool IsPackage => _open is not null;
    /// <summary>A package's own record of an entry: its size and SHA-256, known without reading the file.</summary>
    internal Func<string, (long Size, byte[] Sha256)>? Recorded { get; }
    // Only the host sets this: native APIs need real files, never a fictitious path inside a zip.
    internal string PhysicalDirectory { get; set; }
    internal string ReadText(string path) { using var reader = new StreamReader(Open(path)); return reader.ReadToEnd(); }
    internal static ModFiles OfDirectory(string directory) => Views.TryGetValue(ViewKey(directory), out var weak) &&
        weak.View.TryGetTarget(out var files) ? files : new ModFiles(directory, Path.GetFileName(directory));
    internal static string ContentDirectory(string directory) => ContentDirectory(directory, out _);
    internal static string ContentDirectory(string directory, out bool followLinks)
    {
        followLinks = true;
        if (directory.Length == 0) return directory;
        try
        {
            var key = ViewKey(directory);
            if (Views.TryGetValue(key, out var weak) || (CacheKey(key) is { } cache && Views.TryGetValue(cache, out weak)))
            {
                followLinks = false; // a retired cache path never becomes a permissive folder view
                if (weak.View.TryGetTarget(out var files)) return files.PhysicalDirectory;
            }
        }
        catch (Exception e) when (e is ArgumentException or NotSupportedException or PathTooLongException) { }
        return directory;
    }

    private static string Relative(string path, bool allowEmpty = false)
    {
        ArgumentNullException.ThrowIfNull(path);
        path = path.Replace('\\', '/');
        if (allowEmpty && path.Length == 0) return path;
        if (!path.Split('/').All(PortablePart))
            throw new ArgumentException("expected a mod-relative file path", nameof(path));
        return path;
    }

    internal static bool PortablePart(string part)
    {
        if (part.Length == 0 || part.EndsWith('.') || part.EndsWith(' ') ||
            part.Any(c => c < ' ' || c is ':' or '\\' or '"' or '<' or '>' or '|' or '*' or '?')) return false;
        var stem = part.Split('.', 2)[0].TrimEnd(' ').ToUpperInvariant();
        return stem is not ("CON" or "PRN" or "AUX" or "NUL" or "CONIN$" or "CONOUT$") &&
            !(stem.Length == 4 && (stem[..3] is "COM" or "LPT") && "123456789¹²³".Contains(stem[3]));
    }

}
