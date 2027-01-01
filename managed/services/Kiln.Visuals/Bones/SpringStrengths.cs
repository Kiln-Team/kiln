// SPDX-License-Identifier: MIT
// How bones spring on this PC: the player's own strength for all of them (CharacterBones.PlayerSpringStrength), which kiln.json keeps
// (graphics.springStrength), and what each mod said for its own sets (SetSpringStrength, SetSpringTuning), which lasts until the mod
// unloads. A set that says so (followSprings) takes over what is said of another mod's set while that one is there.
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
    private static readonly HashSet<string> Warned = new(StringComparer.Ordinal);  // sets that follow one that follows another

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
            TellWithFollowersLocked(full);
        }
    }

    /// <summary>The set <paramref name="full"/> and every bone of it as they were made.</summary>
    internal static void Clear(string full)
    {
        lock (Gate)
            if (Own.Remove(full)) TellWithFollowersLocked(full);
    }

    /// <summary>What counts for a set, or what is said of one bone of it besides.</summary>
    internal static SpringTuning Of(string set, string? bone = null)
    {
        lock (Gate)
        {
            var entry = BoneCatalog.FindSet(set);
            var followed = Followed(entry);
            if (!Own.TryGetValue(followed?.Full ?? set, out var said)) return SpringTuning.Made;
            if (bone is null) return said.Set;
            return followed is not null && !HasSpring(entry!, bone) ? SpringTuning.Made : said.Bones.GetValueOrDefault(bone, SpringTuning.Made);
        }
    }

    // The set whose words count for this one: the one it says it follows, while that one is there and follows none itself.
    private static BoneSetEntry? Followed(BoneSetEntry? set) =>
        set?.FollowSprings is { } other && BoneCatalog.FindSet(other) is { FollowSprings: null } followed ? followed : null;

    /// <summary>The mod unloads: its sets spring as made again.</summary>
    internal static void Forget(string mod)
    {
        lock (Gate)
        {
            foreach (var name in Own.Where(o => o.Value.Mod == mod).Select(o => o.Key).ToList())
            {
                Own.Remove(name);
                TellWithFollowersLocked(name);
            }
        }
    }

    /// <summary>The sets have changed: what is said of single bones needs to know their joints, and a set that follows another one whether that
    /// one is there.</summary>
    internal static void Retell()
    {
        lock (Gate) RetellLocked();
    }

    private static void RetellLocked()
    {
        var followers = BoneCatalog.SpringFollowers;
        if (Own.Count == 0 && Told.Count == 0 && followers.Count == 0) return;
        foreach (var f in followers)
            if (BoneCatalog.FindSet(f.FollowSprings!) is { FollowSprings: { } third } other && Warned.Add(f.Full))
                BoneRuntime.Host.Log(LogLevel.Warn, $"bones: {f.Full} follows the springs of {other.Full}, which follows {third} itself, so {f.Full} springs as it was made: a set can only follow one that follows none");
        foreach (var name in Own.Keys.Union(Told.Keys).Union(followers.Select(f => f.Full)).ToList()) TellLocked(name);
    }

    private static void TellWithFollowersLocked(string full)
    {
        TellLocked(full);
        foreach (var f in BoneCatalog.SpringFollowers)
            if (Followed(f)?.Full == full) TellLocked(f.Full);
    }

    // Tells the sink what differs from what it has.
    private static void TellLocked(string full)
    {
        if (BoneSinks.Springs is not { } sink) return;
        var set = BoneCatalog.FindSet(full);
        var followed = Followed(set);
        var said = Own.GetValueOrDefault(followed?.Full ?? full);
        if (!Told.TryGetValue(full, out var had)) had = (BoneCatalog.Number(full), 1f, []);
        var strength = said?.Set.Strength ?? 1f;
        SpringTuningRow[] rows = said is null ? [] : Rows(full, said, set, followed is not null);
        if (strength != had.Strength) sink.Strength(had.Set, strength);
        if (!rows.AsSpan().SequenceEqual(had.Rows)) sink.Tuning(had.Set, rows);
        if (strength == 1f && rows.Length == 0) Told.Remove(full);
        else Told[full] = (had.Set, strength, rows);
    }

    // The set's strength goes its own way, as it did before there was a tuning: an older native half knows that one alone.
    // The words of a followed set are for bones of its own: those this one hasn't, or not on a spring, are none of its business.
    private static SpringTuningRow[] Rows(string full, Said said, BoneSetEntry? set, bool follows)
    {
        var rows = new List<SpringTuningRow>();
        var all = said.Set with { Strength = 1f };
        if (all != SpringTuning.Made) rows.Add(new SpringTuningRow(0, all));
        if (set is null) return [.. rows];
        foreach (var (bone, tuning) in said.Bones.OrderBy(b => b.Key, StringComparer.Ordinal).ToList())
        {
            if (!HasSpring(set, bone))
            {
                if (follows) continue;
                // said before the set was there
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
            Warned.Clear();
        }
    }
}
