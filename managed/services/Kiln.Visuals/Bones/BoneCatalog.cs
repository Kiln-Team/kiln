// SPDX-License-Identifier: MIT
// The bone sets and bone clips of the loaded mods (blocks boneSets and boneClips, Kiln.Blocks fills this). Numbers are
// FNV-1a 32 of "mod:set" or "mod:clip" in UTF-8, so every game with the mod agrees on them; 0 is no number.
using System.Text;

namespace Kiln;

/// <summary>A line of own bones the game swings (<see cref="BoneSetInfo.Lines"/>). Since 0.2.0-dev.33.42 (mod API 0.2.82).</summary>
/// <param name="RootBone">The first bone that swings, as the glTF file has it.</param>
/// <param name="TipBone">The last bone of the line.</param>
/// <param name="Wind">How much of the breeze moves it: 0 for none, 1 as the game's cloth is meant to look beside it.</param>
public sealed record SwingingLine(string RootBone, string TipBone, double Wind);

/// <summary>A strand of own bones driven by Kiln's hair and strand solver (<see cref="BoneSetInfo.Strands"/>). Not yet seen in a real game.</summary>
/// <param name="RootBone">The first bone of the strand, as the glTF file has it.</param>
/// <param name="TipBone">The last bone of the strand, below <paramref name="RootBone"/> along one branch.</param>
/// <param name="Preset">The preset name it started from (from <c>strand_presets.json</c>, e.g. <c>hair</c>, <c>frontLock</c>, <c>beard</c>, <c>braid</c>, <c>tail</c>, <c>ribbon</c>, <c>chain</c>), or null when none was recorded.</param>
public sealed record StrandInfo(string RootBone, string TipBone, string? Preset = null);

/// <summary>A bone set of a loaded mod: the bones it adds to the player's skeleton (<see cref="CharacterBones.Sets"/>).
/// Since 0.2.0-dev.33.34, not yet seen in a real game.</summary>
public sealed class BoneSetInfo
{
    internal BoneSetInfo(string name, string mod, IReadOnlyList<string> bones, IReadOnlyList<SwingingLine> lines, string displayName,
        IReadOnlyList<StrandInfo>? strands = null, BoneRigEntry? rig = null, string? followSprings = null)
    {
        Name = name;
        Mod = mod;
        Bones = bones;
        Lines = lines;
        Strands = strands ?? [];
        FollowingBones = rig?.Following ?? [];
        AdjustableBones = rig?.Adjustable ?? [];
        Springs = rig?.Springs ?? [];
        FemaleSprings = rig?.FemaleSprings ?? [];
        FollowSprings = followSprings;
        DisplayName = displayName;
    }

    /// <summary>The set's full name, <c>mod:set</c>.</summary>
    public string Name { get; }
    /// <summary>The mod that made it.</summary>
    public string Mod { get; }
    /// <summary>The names of its own bones, as the glTF file has them. A bone of the set is <c>mod:set/bone</c>.</summary>
    public IReadOnlyList<string> Bones { get; }
    /// <summary>The lines of its bones the game swings by itself, each with its wind (<see cref="Visuals.LineWindCapability"/> says whether
    /// this game can show it). Since 0.2.0-dev.33.42 (mod API 0.2.82).</summary>
    public IReadOnlyList<SwingingLine> Lines { get; }
    /// <summary>The strands of its bones driven by Kiln's hair and strand solver. Empty when the set uses <see cref="Lines"/> or has no strands.
    /// Not yet seen in a real game.</summary>
    public IReadOnlyList<StrandInfo> Strands { get; }
    /// <summary>The names of its bones that follow the body's proportions: they move and thicken with the bone they hang on. Since
    /// 0.2.0-dev.33.46 (mod API 0.2.86). Not yet seen in a real game.</summary>
    public IReadOnlyList<string> FollowingBones { get; }
    /// <summary>The names of its bones a character's look may move, turn and size: what a slider can be made for. Since 0.2.0-dev.33.46
    /// (mod API 0.2.86). Not yet seen in a real game.</summary>
    public IReadOnlyList<string> AdjustableBones { get; }
    /// <summary>The springs of its bones. Since 0.2.0-dev.33.46 (mod API 0.2.86). Not yet seen in a real game.</summary>
    public IReadOnlyList<SpringInfo> Springs { get; }
    /// <summary>The springs of its bones on a female body: <see cref="Springs"/> unless the set gives that body its own. Since
    /// 0.2.0-dev.33.46 (mod API 0.2.86). Not yet seen in a real game.</summary>
    public IReadOnlyList<SpringInfo> FemaleSprings { get; }
    /// <summary>The full name (<c>mod:set</c>) of the set whose <see cref="CharacterBones.SetSpringTuning"/> and
    /// <see cref="CharacterBones.SetSpringStrength"/> count for this one's springs too, as its block says. Null: it follows none. The other set
    /// needn't be there: this one then springs as it was made. Since 1.0.5, not yet seen in a real game.</summary>
    public string? FollowSprings { get; }
    /// <summary>The set's name as players read it, never empty.</summary>
    public string DisplayName { get; }
    /// <summary><see cref="DisplayName"/>.</summary>
    public override string ToString() => DisplayName;
}

/// <summary>A bone clip of a loaded mod (<see cref="CharacterBones.Clips"/>). Since 0.2.0-dev.33.34, not yet seen in a real
/// game.</summary>
public sealed class BoneClipInfo
{
    internal BoneClipInfo(string name, string mod, string set, IReadOnlyList<string> bones, float seconds, bool loop, string displayName)
    {
        Name = name;
        Mod = mod;
        Set = set;
        Bones = bones;
        Seconds = seconds;
        Loop = loop;
        DisplayName = displayName;
    }

    /// <summary>The clip's full name, <c>mod:clip</c>: what <see cref="CharacterBones.Play"/> takes.</summary>
    public string Name { get; }
    /// <summary>The mod that made it.</summary>
    public string Mod { get; }
    /// <summary>The full name of the bone set it moves, <c>mod:set</c>; "" when it moves the player's bones only.</summary>
    public string Set { get; }
    /// <summary>The names of the bones it moves (the player's by <c>j17</c> names, a set's own as the glTF file has them).</summary>
    public IReadOnlyList<string> Bones { get; }
    /// <summary>The clip's length in seconds, at speed 1.</summary>
    public float Seconds { get; }
    /// <summary>True when it starts over at its end.</summary>
    public bool Loop { get; }
    /// <summary>The clip's name as players read it, never empty.</summary>
    public string DisplayName { get; }
    /// <summary><see cref="DisplayName"/>.</summary>
    public override string ToString() => DisplayName;
}

/// <summary>A registered bone set.</summary>
/// <param name="Joints">The joint number of each own bone in the set's skeleton (from the cooked file: empty without it).</param>
/// <param name="Bones">The own bones' names.</param>
/// <param name="Swinging">The own bones the game swings by itself: no clip and no turn moves them.</param>
/// <param name="Cooked">The cooked <c>.kbones</c> file, "" where there is none (a dedicated server, an uncooked mod).</param>
/// <param name="Lines">The swinging lines as the block gives them.</param>
/// <param name="Strands">The strands as the block gives them, or as the cooked file has them (without a preset's name).</param>
/// <param name="StrandModels">How many cooked models Kiln draws in another's place: those of a set with strands or a rig.</param>
/// <param name="Rig">What follows the body, can be adjusted or springs; null for a set that says none of it.</param>
/// <param name="FollowSprings">The full name of the set whose strength and tuning its springs take over; null: none.</param>
internal sealed record BoneSetEntry(string Mod, string Name, uint Number, string DisplayName, IReadOnlyList<string> Bones,
    IReadOnlyDictionary<string, int> Joints, IReadOnlySet<string> Swinging, string Cooked, string? Was = null,
    IReadOnlyList<SwingingLine>? Lines = null, IReadOnlyList<StrandInfo>? Strands = null, int StrandModels = 0,
    BoneRigEntry? Rig = null, string? FollowSprings = null)
{
    public string Full => $"{Mod}:{Name}";
}

/// <summary>A registered bone clip.</summary>
/// <param name="Set">The number of its bone set, 0 for the player's bones only.</param>
/// <param name="MovesPlayer">It has a track on a player bone.</param>
/// <param name="MovesOwn">It has a track on a bone of its set.</param>
/// <param name="Cooked">The cooked <c>.kbclip</c> file, "" where there is none.</param>
internal sealed record BoneClipEntry(string Mod, string Name, uint Number, string DisplayName, uint Set, string SetName,
    IReadOnlyList<string> Bones, float Seconds, bool Loop, float Speed, float Weight, float Fade, int Order,
    bool MovesPlayer, bool MovesOwn, string Cooked, string? Was = null)
{
    public string Full => $"{Mod}:{Name}";
}

internal static class BoneCatalog
{
    private static readonly object Gate = new();
    private static readonly Dictionary<string, BoneSetEntry> SetsByName = new(StringComparer.Ordinal);
    private static readonly Dictionary<string, BoneClipEntry> ClipsByName = new(StringComparer.Ordinal);
    private static readonly Dictionary<uint, string> SetNumbers = new(), ClipNumbers = new();
    private static int _version;
    private static volatile bool _figureStrands;
    private static volatile IReadOnlyList<BoneSetEntry> _springFollowers = [];

    internal static bool FigureStrands => _figureStrands;

    // Sets native poses itself, in the menu's figures too: those with strands, and those whose bones follow the body, are adjusted by a
    // look or spring (the cooked file's KRG1 block).
    private static bool CookedStrands(BoneSetEntry set) => set.Cooked.Length != 0 && (set.Strands is { Count: > 0 } || OwnBoneFiles.HasRig(set.Cooked));

    /// <summary>The sets that name another one's springs to follow.</summary>
    internal static IReadOnlyList<BoneSetEntry> SpringFollowers => _springFollowers;

    // Under Gate, after a set came or went.
    private static void SetsChanged()
    {
        _version++;
        _springFollowers = [.. SetsByName.Values.Where(s => s.FollowSprings is not null)];
    }

    /// <summary>Whether <paramref name="text"/> is the full name of a mod's block, <c>&lt;mod id&gt;:&lt;name&gt;</c>: how one mod names a set
    /// of another.</summary>
    internal static bool IsFullName(string text) =>
        text.Split(':') is [var mod, var name] && mod.Length is > 0 and <= 64 && name.Length > 0 &&
        mod.All(c => char.IsAsciiLetterLower(c) || char.IsAsciiDigit(c) || c is '.' or '_' or '-') && mod[0] is not ('.' or '_' or '-') &&
        name.All(c => char.IsAsciiLetterOrDigit(c) || c is '.' or '_' or '-');

    /// <summary>Changes with every registration and removal.</summary>
    internal static int Version => Volatile.Read(ref _version);

    /// <summary>FNV-1a 32 of the UTF-8 bytes of <paramref name="full"/> ("mod:name"). 0 is no number.</summary>
    internal static uint Number(string full)
    {
        var h = 0x811c9dc5u;
        foreach (var b in Encoding.UTF8.GetBytes(full)) h = unchecked((h ^ b) * 0x01000193u);
        return h;
    }

    /// <summary>Takes the number of <paramref name="full"/> for it. Returns the other name that has it (a clash), else null.
    /// A set and a clip have their own numbers.</summary>
    internal static string? Claim(bool clip, uint number, string full)
    {
        lock (Gate)
        {
            var table = clip ? ClipNumbers : SetNumbers;
            if (table.TryGetValue(number, out var other) && other != full) return other;
            table[number] = full;
            return null;
        }
    }

    internal static void Register(BoneSetEntry e)
    {
        lock (Gate)
        {
            var replaced = SetsByName.GetValueOrDefault(e.Full);
            SetsByName[e.Full] = e;
            SetNumbers[e.Number] = e.Full;
            SetsChanged();
            if (CookedStrands(e)) _figureStrands = true;
            else if (replaced is not null && CookedStrands(replaced)) _figureStrands = SetsByName.Values.Any(CookedStrands);
        }
    }

    // A reload can finish between two data passes. A block of the new load may already have replaced this entry.
    internal static void ForgetCooked(BoneSetEntry set)
    {
        lock (Gate)
        {
            if (!ReferenceEquals(SetsByName.GetValueOrDefault(set.Full), set)) return;
            SetsByName.Remove(set.Full);
            SetNumbers.Remove(set.Number);
            SetsChanged();
            _figureStrands = SetsByName.Values.Any(CookedStrands);
        }
        BoneRuntime.OnForgot([], [set.Number]);
    }

    internal static void Register(BoneClipEntry e)
    {
        lock (Gate)
        {
            ClipsByName[e.Full] = e;
            ClipNumbers[e.Number] = e.Full;
            _version++;
        }
    }

    /// <summary>A mod's blocks are gone (unloaded, or about to be made again): its sets and clips go, and every playing clip of
    /// theirs with them.</summary>
    internal static void Forget(string mod)
    {
        List<BoneSetEntry> sets;
        List<BoneClipEntry> clips;
        lock (Gate)
        {
            sets = SetsByName.Values.Where(s => s.Mod == mod).ToList();
            clips = ClipsByName.Values.Where(c => c.Mod == mod).ToList();
            foreach (var s in sets) SetsByName.Remove(s.Full);
            foreach (var c in clips) ClipsByName.Remove(c.Full);
            var prefix = mod + ":";
            foreach (var table in new[] { SetNumbers, ClipNumbers })
                foreach (var k in table.Where(p => p.Value.StartsWith(prefix, StringComparison.Ordinal)).Select(p => p.Key).ToList())
                    table.Remove(k);
            if (sets.Count != 0) SetsChanged();
            else if (clips.Count != 0) _version++;
            if (_figureStrands && sets.Count != 0) _figureStrands = SetsByName.Values.Any(CookedStrands);
        }
        BoneRuntime.OnForgot(clips, [.. sets.Select(s => s.Number)]);
    }

    /// <summary>Tests: forgets everything.</summary>
    internal static void Reset()
    {
        lock (Gate)
        {
            SetsByName.Clear();
            ClipsByName.Clear();
            SetNumbers.Clear();
            ClipNumbers.Clear();
            _figureStrands = false;
            SetsChanged();
        }
    }

    /// <summary>A set by its full name, or by the name it had before (<c>was</c>).</summary>
    internal static BoneSetEntry? FindSet(string full)
    {
        lock (Gate)
            return SetsByName.TryGetValue(full, out var s) ? s
                : SetsByName.Values.FirstOrDefault(x => x.Was is { } w && $"{x.Mod}:{w}" == full);
    }

    internal static BoneSetEntry? FindSet(uint number)
    {
        lock (Gate) return SetNumbers.TryGetValue(number, out var n) && SetsByName.TryGetValue(n, out var s) ? s : null;
    }

    internal static BoneClipEntry? FindClip(string full)
    {
        lock (Gate)
            return ClipsByName.TryGetValue(full, out var c) ? c
                : ClipsByName.Values.FirstOrDefault(x => x.Was is { } w && $"{x.Mod}:{w}" == full);
    }

    internal static BoneClipEntry? FindClip(uint number)
    {
        lock (Gate) return ClipNumbers.TryGetValue(number, out var n) && ClipsByName.TryGetValue(n, out var c) ? c : null;
    }

    internal static IReadOnlyList<BoneSetEntry> Sets
    {
        get { lock (Gate) return [.. SetsByName.Values.OrderBy(s => s.Full, StringComparer.Ordinal)]; }
    }

    internal static IReadOnlyList<BoneClipEntry> Clips
    {
        get { lock (Gate) return [.. ClipsByName.Values.OrderBy(c => c.Full, StringComparer.Ordinal)]; }
    }
}
