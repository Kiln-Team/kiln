// SPDX-License-Identifier: MIT
// How bones spring on this PC: the player's own strength for all of them (CharacterBones.PlayerSpringStrength), which kiln.json keeps
// (graphics.springStrength), and what each mod said for its own sets (SetSpringStrength, SetSpringTuning), which lasts until the mod
// unloads.
// Locks: BoneRuntime's, then this one, then the sink's, then BoneCatalog's.
namespace Kiln;

internal static class SpringStrengths
{
    internal const float Max = GraphicsSettings.MaxSpringStrength;

    // What a mod said for one of its sets: for all of it, and for single bones.
    private sealed class Said(string mod)
    {
        public string Mod { get; } = mod;
        public SpringTuning Set = SpringTuning.Made;
        public readonly Dictionary<string, SpringTuning> Bones = new(StringComparer.Ordinal);
    }

    private static readonly object Gate = new();
    private static readonly Dictionary<string, Said> Own = new(StringComparer.Ordinal);  // by mod:set; none for a set as it was made
    // What the sink has for each set that isn't as it was made, by mod:set.
    private static readonly Dictionary<string, (uint Set, float Strength, SpringTuningRow[] Rows)> Told = new(StringComparer.Ordinal);

    /// <summary>The player's setting.</summary>
    internal static float Player
    {
        get => GraphicsTools.CurrentRead().SpringStrength;
        set => GraphicsTools.Change(GraphicsTools.CurrentRead() with { SpringStrength = value });
    }

    /// <summary>Tells the sink everything, and from now on each change of the player's setting.</summary>
    internal static void TellAll()
    {
        _ = Player;   // read before the first word of a change, so it is told once
        GraphicsTools.SpringStrengthApplied = Tell;
        Tell(GraphicsTools.Current.SpringStrength);
        lock (Gate)
        {
            Told.Clear();
            RetellLocked();
        }
    }

    private static void Tell(float player) => BoneSinks.Springs?.Strength(0, player);

    /// <summary>What a mod says for its set <paramref name="full"/>, or for one bone of it. The set needn't be there yet: its number follows
    /// from its name.</summary>
    internal static void Set(string mod, string full, string? bone, Func<SpringTuning, SpringTuning> change)
    {
        lock (Gate)
        {
            if (!Own.TryGetValue(full, out var said)) Own[full] = said = new Said(mod);
            if (bone is null) said.Set = change(said.Set);
            else said.Bones[bone] = change(said.Bones.GetValueOrDefault(bone, SpringTuning.Made));
            if (bone is not null && said.Bones[bone] == SpringTuning.Made) said.Bones.Remove(bone);
            if (said.Bones.Count == 0 && said.Set == SpringTuning.Made) Own.Remove(full);
            TellLocked(full);
        }
    }

    /// <summary>The set <paramref name="full"/> and every bone of it as they were made.</summary>
    internal static void Clear(string full)
    {
        lock (Gate)
            if (Own.Remove(full)) TellLocked(full);
    }

    /// <summary>What counts for a set, or what is said of one bone of it besides.</summary>
    internal static SpringTuning Of(string set, string? bone = null)
    {
        lock (Gate)
        {
            if (!Own.TryGetValue(set, out var said)) return SpringTuning.Made;
            return bone is null ? said.Set : said.Bones.GetValueOrDefault(bone, SpringTuning.Made);
        }
    }

    /// <summary>The mod unloads: its sets spring as made again.</summary>
    internal static void Forget(string mod)
    {
        lock (Gate)
        {
            foreach (var name in Own.Where(o => o.Value.Mod == mod).Select(o => o.Key).ToList())
            {
                Own.Remove(name);
                TellLocked(name);
            }
        }
    }

    /// <summary>The sets have changed: what is said of single bones needs to know their joints.</summary>
    internal static void Retell()
    {
        lock (Gate) RetellLocked();
    }

    private static void RetellLocked()
    {
        if (Own.Count == 0 && Told.Count == 0) return;
        foreach (var name in Own.Keys.Union(Told.Keys).ToList()) TellLocked(name);
    }

    // Tells the sink what differs from what it has.
    private static void TellLocked(string full)
    {
        if (BoneSinks.Springs is not { } sink) return;
        var said = Own.GetValueOrDefault(full);
        if (!Told.TryGetValue(full, out var had)) had = (BoneCatalog.Number(full), 1f, []);
        var strength = said?.Set.Strength ?? 1f;
        SpringTuningRow[] rows = said is null ? [] : Rows(full, said, BoneCatalog.FindSet(full));
        if (strength != had.Strength) sink.Strength(had.Set, strength);
        if (!rows.AsSpan().SequenceEqual(had.Rows)) sink.Tuning(had.Set, rows);
        if (strength == 1f && rows.Length == 0) Told.Remove(full);
        else Told[full] = (had.Set, strength, rows);
    }

    // The set's strength goes its own way, as it did before there was a tuning: an older native half knows that one alone.
    private static SpringTuningRow[] Rows(string full, Said said, BoneSetEntry? set)
    {
        var rows = new List<SpringTuningRow>();
        var all = said.Set with { Strength = 1f };
        if (all != SpringTuning.Made) rows.Add(new SpringTuningRow(0, all));
        if (set is null) return [.. rows];
        foreach (var (bone, tuning) in said.Bones.OrderBy(b => b.Key, StringComparer.Ordinal).ToList())
        {
            if (!HasSpring(set, bone))  // said before the set was there
            {
                said.Bones.Remove(bone);
                BoneRuntime.Host.Log(LogLevel.Warn, $"bones: {full} has no spring on a bone \"{bone}\", so its tuning does nothing");
            }
            else if (set.Joints.TryGetValue(bone, out var joint)) rows.Add(new SpringTuningRow((ushort)joint, tuning));
        }
        return [.. rows];
    }

    /// <summary>Whether a spring moves the bone, on one body at least.</summary>
    internal static bool HasSpring(BoneSetEntry set, string bone) =>
        set.Rig is { } rig && (rig.Springs.Any(s => s.Bone == bone) || rig.FemaleSprings.Any(s => s.Bone == bone));

    internal static void ResetForTests()
    {
        lock (Gate)
        {
            Own.Clear();
            Told.Clear();
        }
    }
}
