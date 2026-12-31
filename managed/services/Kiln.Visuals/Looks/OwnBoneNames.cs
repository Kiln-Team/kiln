// SPDX-License-Identifier: MIT
// The own bones a body shape adjusts (BodyShape.OwnBones), from names to the numbers native and kiln:own-bone-shapes speak: a
// set's number (FNV-1a 32 of "mod:set") and the bone's joint in the set's skeleton (102 is the set's first). The look and the
// save keep the names only, so a mod that is missing or changed loses nothing: a name that stands for no bone here is simply
// not in the rows.
//
// The joints are those of the cooked file. A game that draws has them in the catalogue. A dedicated server's catalogue has the
// bones without joints, and doesn't have the sets that only a mod's assets/cook.json makes: there the names are read from the mod's own
// assets/cooked/<set>.kbones, which a server's cook writes too.
using System.Buffers.Binary;
using System.Numerics;
using System.Text;

namespace Kiln;

/// <summary>One own bone's adjustment as native and the wire take it.</summary>
/// <param name="Name">What <see cref="OwnBoneNames.Check"/> says of the bone's name, for a game that gets the row from another PC. Native
/// doesn't take it.</param>
internal readonly record struct OwnBoneRow(uint Set, ushort Joint, ushort Name, Quaternion Turn, Vector3 Offset, Vector3 Scale)
{
    /// <summary>What a frame and native's table take (the reader of kiln:own-bone-shapes holds a frame to it).</summary>
    internal bool Valid => Set != 0 && Joint >= BodyBoneNames.Joints && MathF.Abs(Turn.LengthSquared() - 1f) <= 1e-3f &&
                           BoneAdjustment.ValidOffset(Offset) && BoneAdjustment.ValidScale(Scale);
}

internal static class OwnBoneNames
{
    /// <summary>The most own bones one character's look adjusts.</summary>
    internal const int MaxBones = 256;
    private const int MaxName = 256;

    /// <summary>Splits <c>mod:set/bone</c> into the set's full name and the bone. False for anything else.</summary>
    internal static bool TrySplit(string? name, out string set, out string bone)
    {
        (set, bone) = ("", "");
        if (name is null || name.Length > MaxName) return false;
        var colon = name.IndexOf(':');
        var slash = name.IndexOf('/');
        if (colon < 1 || slash < colon + 2 || slash == name.Length - 1) return false;
        foreach (var c in name.AsSpan(0, slash))
            if (char.IsWhiteSpace(c) || char.IsControl(c)) return false;
        if (name.IndexOf(':', colon + 1) >= 0) return false;
        // as the cook has them (BoneFiles.cs)
        foreach (var c in name.AsSpan(slash + 1))
            if (!char.IsAsciiLetterOrDigit(c) && c != '_') return false;
        (set, bone) = (name[..slash], name[(slash + 1)..]);
        return true;
    }

    /// <summary>The rows of a shape's own bones, by set number and joint. A name that draws nothing goes to <paramref name="idle"/>
    /// with the reason, unless its mod isn't loaded: that is nobody's mistake.</summary>
    internal static OwnBoneRow[] Rows(IReadOnlyDictionary<string, BoneAdjustment>? bones, ICollection<(string Name, string Why)>? idle = null)
    {
        if (bones is null || bones.Count == 0) return [];
        var sets = new Dictionary<string, SetJoints?>(StringComparer.Ordinal);
        var rows = new Dictionary<(uint, ushort), (OwnBoneRow Row, bool Former)>(bones.Count);
        foreach (var (name, a) in bones.OrderBy(b => b.Key, StringComparer.Ordinal))
        {
            if (!TrySplit(name, out var set, out var bone)) continue;
            if (!sets.TryGetValue(set, out var here)) sets[set] = here = JointsOf(set, withFile: idle is not null);
            if (here is not { } s)
            {
                if (idle is not null && WhyNoSet(set) is { } why) idle.Add((name, why));
                continue;
            }
            if (!s.Joints.TryGetValue(bone, out var joint) || joint is < BodyBoneNames.Joints or > ushort.MaxValue)
            {
                idle?.Add((name, "the set has no such bone"));
                continue;
            }
            // native keeps such a row and draws nothing of it; another player's version of the mod may draw it
            if (s.File is { Adjustable: { } adjustable } && !adjustable.Contains(bone))
                idle?.Add((name, "the set doesn't make this bone adjustable (\"adjustable\" in its boneSets block)"));
            // the name the set has now wins over the one it had before (the block's "was")
            var key = (s.Number, (ushort)joint);
            if (!rows.TryGetValue(key, out var had) || had.Former && !s.Former)
                rows[key] = (new OwnBoneRow(s.Number, (ushort)joint, Check(bone), a.Rotation, a.Offset, a.Scale), s.Former);
        }
        return [.. rows.Values.Select(r => r.Row).OrderBy(r => r.Set).ThenBy(r => r.Joint)];
    }

    /// <summary>The low 16 bits of the FNV-1a 32 of a bone's name: two versions of a mod can give one joint to different bones.</summary>
    internal static ushort Check(string bone) => unchecked((ushort)BoneCatalog.Number(bone));

    /// <summary>The rows another PC sent that name the same bone here. One whose joint is another bone in this game's version of the set, or
    /// none, is left out, and its set goes to <paramref name="differs"/>. Rows of a set that isn't here, or isn't cooked, stay: nothing
    /// is drawn of them until it is.</summary>
    internal static OwnBoneRow[] Fitting(OwnBoneRow[] rows, ICollection<BoneSetEntry> differs)
    {
        var fit = new List<OwnBoneRow>(rows.Length);
        foreach (var group in rows.GroupBy(static r => r.Set))
        {
            if (BoneCatalog.FindSet(group.Key) is not { Joints.Count: not 0 } set)
            {
                fit.AddRange(group);
                continue;
            }
            var names = set.Joints.ToDictionary(static j => j.Value, static j => Check(j.Key));
            var fits = true;
            foreach (var r in group)
                if (names.TryGetValue(r.Joint, out var name) && name == r.Name) fit.Add(r);
                else fits = false;
            if (!fits) differs.Add(set);
        }
        return fit.Count == rows.Length ? rows : [.. fit];
    }

    /// <summary>The adjustments <paramref name="rows"/> stand for, by the names this game's catalogue has: what a joined client knows
    /// of a character. A row of a set that isn't here is left out.</summary>
    internal static IReadOnlyDictionary<string, BoneAdjustment> Named(IReadOnlyList<OwnBoneRow> rows)
    {
        var bones = new Dictionary<string, BoneAdjustment>(rows.Count, StringComparer.Ordinal);
        foreach (var group in rows.GroupBy(r => r.Set))
        {
            if (BoneCatalog.FindSet(group.Key) is not { } set) continue;
            var names = set.Joints.ToDictionary(j => j.Value, j => j.Key);
            foreach (var r in group)
                if (r.Valid && names.TryGetValue(r.Joint, out var bone) && bones.Count < MaxBones)
                    bones[$"{set.Full}/{bone}"] = new BoneAdjustment { Offset = r.Offset, Rotation = r.Turn, Scale = r.Scale };
        }
        return bones;
    }

    // Null for a set of a mod that isn't loaded.
    private static string? WhyNoSet(string set) =>
        BoneCatalog.FindSet(set) is not null ? "the set isn't cooked here (kiln cook)"
        : OwnBoneFiles.DirectoryOf(set[..set.IndexOf(':')]) is { Length: > 0 } ? "the mod has no such bone set, or it isn't cooked here (kiln cook)"
        : null;

    /// <param name="Number">The set's number.</param>
    /// <param name="Joints">The joint of each of its bones.</param>
    /// <param name="Former">It was found by the name it had before.</param>
    /// <param name="File">Its cooked file, when it was asked for or needed, and could be read.</param>
    private readonly record struct SetJoints(uint Number, IReadOnlyDictionary<string, int> Joints, bool Former, OwnBoneFile? File);

    private static SetJoints? JointsOf(string set, bool withFile)
    {
        var entry = BoneCatalog.FindSet(set);
        if (entry is { Joints.Count: not 0 })
            return new(entry.Number, entry.Joints, entry.Full != set, withFile && entry.Cooked.Length != 0 ? OwnBoneFiles.At(entry.Cooked) : null);
        var colon = set.IndexOf(':');
        var (mod, name) = entry is null ? (set[..colon], set[(colon + 1)..]) : (entry.Mod, entry.Name);
        var number = BoneCatalog.Number($"{mod}:{name}");
        return OwnBoneFiles.Of(mod, name) is { } file && file.Number == number
            ? new(number, file.Joints, entry is not null && entry.Full != set, file) : null;
    }
}

/// <summary>What Kiln.Visuals reads itself of a cooked bone set: the bones' names in joint order, and which kinds of motion it
/// holds.</summary>
/// <param name="Number">The number of "mod:set" it was cooked for.</param>
/// <param name="Joints">The joint of each own bone.</param>
/// <param name="Rig">It has a <c>KRG1</c> block: bones that follow the body, that a look adjusts, or that spring.</param>
/// <param name="Adjustable">The bones a look adjusts; null when the block is one this Kiln can't read.</param>
internal sealed record OwnBoneFile(uint Number, IReadOnlyDictionary<string, int> Joints, bool Rig, IReadOnlySet<string>? Adjustable);

internal static class OwnBoneFiles
{
    private const int Header = 48, Bone = 48, BlockHeader = 12, RigHeader = 16, MaxName = 1024;

    private static readonly object Gate = new();
    private static readonly Dictionary<string, (long Length, DateTime Written, OwnBoneFile? File)> Read = new(StringComparer.Ordinal);

    /// <summary>The content folder of a loaded mod; null when it isn't loaded. Tests give their own.</summary>
    internal static Func<string, string?> DirectoryOf = LiveDirectory;

    internal static string? LiveDirectory(string mod) =>
        Mods.Get(mod) is { State: ModState.Loaded, Directory.Length: > 0 } m ? ModFiles.ContentDirectory(m.Directory) : null;

    /// <summary>The cooked file of a loaded mod's set; null when there is none, or none this Kiln can read.</summary>
    internal static OwnBoneFile? Of(string mod, string set)
    {
        // the name comes from a save or a joined player's draft: it names a file only as a block could
        if (set.Length == 0 || set.Contains("..") || !set.All(static c => char.IsAsciiLetterOrDigit(c) || c is '_' or '-' or '.')) return null;
        return DirectoryOf(mod) is { Length: > 0 } dir ? At(Path.Combine(dir, "assets", "cooked", set + ".kbones")) : null;
    }

    /// <summary>The file at <paramref name="path"/>, read again when it changed.</summary>
    internal static OwnBoneFile? At(string path)
    {
        try
        {
            var info = new FileInfo(path);
            lock (Gate)
            {
                if (!info.Exists)
                {
                    Read.Remove(path);
                    return null;
                }
                if (Read.TryGetValue(path, out var had) && had.Length == info.Length && had.Written == info.LastWriteTimeUtc) return had.File;
            }
            OwnBoneFile? file;
            using (var stream = new BufferedStream(new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete), 64 * 1024))
                file = Parse(stream);
            lock (Gate) Read[path] = (info.Length, info.LastWriteTimeUtc, file);
            return file;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or ArgumentException or NotSupportedException)
        {
            return null;
        }
    }

    /// <summary>Whether the cooked set at <paramref name="path"/> has a <c>KRG1</c> block: native poses such a set itself, as one with
    /// strands.</summary>
    internal static bool HasRig(string path) => path.Length != 0 && At(path) is { Rig: true };

    // KBN1 version 1: magic, u16 version, u16 player joints, u16 own bones, u16 flags, the skeleton's guid (16), ..., u32 number at 44; a 48
    // byte record per bone, parents first; then the names, zero-terminated, in the same order; then tagged blocks (KST1, KRG1), each
    // tag[4], u16 version, u16 solver version, u32 payload bytes. KRG1's payload: 16 bytes, then a byte per bone, bit 1 for adjustable.
    // Kiln.Blocks and native check the rest.
    internal static OwnBoneFile? Parse(Stream s)
    {
        Span<byte> head = stackalloc byte[Header];
        if (s.ReadAtLeast(head, Header, throwOnEndOfStream: false) < Header || !head[..4].SequenceEqual("KBN1"u8) || U16(head, 4) != 1 ||
            U16(head, 6) != BodyBoneNames.Joints) return null;
        int own = U16(head, 8);
        var number = BinaryPrimitives.ReadUInt32LittleEndian(head[44..]);
        if (own == 0 || number == 0 || !Skip(s, own * (long)Bone)) return null;
        var joints = new Dictionary<string, int>(own, StringComparer.Ordinal);
        var name = new byte[MaxName];
        for (var i = 0; i < own; i++)
        {
            var n = 0;
            int b;
            while ((b = s.ReadByte()) > 0)
            {
                if (n == name.Length) return null;
                name[n++] = (byte)b;
            }
            if (b < 0 || n == 0 || !joints.TryAdd(Encoding.UTF8.GetString(name, 0, n), BodyBoneNames.Joints + i)) return null;
        }
        Span<byte> block = stackalloc byte[BlockHeader];
        while (s.ReadAtLeast(block, BlockHeader, throwOnEndOfStream: false) == BlockHeader)
        {
            var payload = BinaryPrimitives.ReadUInt32LittleEndian(block[8..]);
            if (block[..4].SequenceEqual("KRG1"u8))
                return new OwnBoneFile(number, joints, true, U16(block, 4) == 1 && payload >= RigHeader + own ? AdjustableIn(s, joints) : null);
            if (!Skip(s, payload)) break;
        }
        return new OwnBoneFile(number, joints, false, new HashSet<string>());
    }

    private static HashSet<string>? AdjustableIn(Stream s, Dictionary<string, int> joints)
    {
        var flags = new byte[joints.Count];
        if (!Skip(s, RigHeader) || s.ReadAtLeast(flags, flags.Length, throwOnEndOfStream: false) < flags.Length) return null;
        return [.. joints.Where(j => (flags[j.Value - BodyBoneNames.Joints] & 2) != 0).Select(static j => j.Key)];
    }

    private static ushort U16(ReadOnlySpan<byte> b, int at) => BinaryPrimitives.ReadUInt16LittleEndian(b[at..]);

    private static bool Skip(Stream s, long bytes)
    {
        if (s.Length - s.Position < bytes) return false;
        s.Seek(bytes, SeekOrigin.Current);
        return true;
    }

    internal static void ResetForTests()
    {
        DirectoryOf = LiveDirectory;
        lock (Gate) Read.Clear();
    }
}
