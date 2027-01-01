// SPDX-License-Identifier: MIT
// Bone sets with strands, springs, or bones that follow the body or can be adjusted, that only a step of assets/cook.json names. The game
// moves a set's swinging lines by itself, from the cooked model, so such a set never needed a block. These are posed by Kiln, which has to
// know the set: the cooked file says all it needs.
// A mod that also declares the set (blocks/*.json or Blocks.Define) keeps its own entry, whichever comes first.
namespace Kiln;

internal static class StrandSetFiles
{
    private static readonly object Gate = new();
    // per loaded mod: which load was read, and the entries made for it
    private static readonly Dictionary<string, (WeakReference<ModInfo>? Load, List<BoneSetEntry> Sets)> Read = new(StringComparer.Ordinal);

    /// <summary>BlocksStartup's tick, for a loaded mod whose blocks are compiled. Reads the mod's folder once per load; afterwards it only
    /// puts back what compiling the mod's blocks again took out of the catalogue.</summary>
    internal static void Follow(string mod, string directory, ModInfo? load)
    {
        if (directory.Length == 0 || !Compiler.BonesDrawnHere()) return;
        lock (Gate)
        {
            if (!Read.TryGetValue(mod, out var seen) ||
                !(seen.Load is { } was ? was.TryGetTarget(out var at) && ReferenceEquals(at, load) : load is null))
            {
                if (seen.Sets is not null)
                    foreach (var prior in seen.Sets) BoneCatalog.ForgetCooked(prior);
                Read[mod] = seen = (load is null ? null : new(load), Find(mod, Path.Combine(directory, "assets", "cooked")));
            }
            foreach (var set in seen.Sets)
                if (BoneCatalog.FindSet(set.Full) is null) BoneCatalog.Register(set);
        }
    }

    /// <summary>The mod was unloaded: its sets go too (a mod without blocks has nobody else who takes them out).</summary>
    internal static void Unloaded(string mod)
    {
        lock (Gate)
            if (!Read.Remove(mod, out var seen) || seen.Sets.Count == 0) return;
        BoneCatalog.Forget(mod);
    }

    private static List<BoneSetEntry> Find(string mod, string cooked)
    {
        var sets = new List<BoneSetEntry>();
        try
        {
            if (!Directory.Exists(cooked)) return sets;
            foreach (var path in Directory.EnumerateFiles(cooked, "*.kbones").Order(StringComparer.Ordinal))
                if (Entry(mod, path) is { } set) sets.Add(set);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            Warn(mod, $"assets/cooked can't be read ({e.Message}): bone sets that only assets/cook.json names stay still");
        }
        if (sets.Count > 0)
            BlocksBridge.Log(LogLevel.Info, $"blocks: {mod}: {sets.Count} bone set(s) from assets/cook.json for Kiln to move, on {sets.Sum(s => s.StrandModels)} model(s)");
        return sets;
    }

    private static BoneSetEntry? Entry(string mod, string path)
    {
        var name = Path.GetFileNameWithoutExtension(path);
        var full = $"{mod}:{name}";
        if (BoneCatalog.FindSet(full) is not null) return null;
        try
        {
            if (new FileInfo(path).Length > OwnBonesNative.MaxFileBytes) throw new InvalidDataException("the bone set is larger than 32 MiB");
            var set = BoneCooked.ReadSet(File.ReadAllBytes(path));
            if (!set.HasStrands && !set.HasRig) return null;
            if (set.Number != BoneCatalog.Number(full))
            {
                Warn(mod, $"assets/cooked/{name}.kbones was cooked for another name than {full}, so its bones stay still: run kiln cook");
                return null;
            }
            if (BoneCatalog.Claim(clip: false, set.Number, full) is { } other)
            {
                Warn(mod, $"the bone sets {full} and {other} come to the same number, so the bones of {full} stay still: rename one of them");
                return null;
            }
            var joints = new Dictionary<string, int>(StringComparer.Ordinal);
            for (var i = 0; i < set.Bones.Count; i++) joints[set.Bones[i]] = BodyBoneNames.Joints + i;
            return new BoneSetEntry(mod, name, set.Number, name, set.Bones, joints, set.Swinging, path,
                Strands: [.. set.Strands.Select(s => new StrandInfo(set.Bones[s.RootJoint - BodyBoneNames.Joints], set.Bones[s.TipJoint - BodyBoneNames.Joints]))],
                StrandModels: set.Routes.Count, Rig: BoneRig.Entry(set), FollowSprings: set.FollowSprings);
        }
        catch (Exception e) when (BoneGltf.Unreadable(e))
        {
            Warn(mod, $"assets/cooked/{name}.kbones can't be read ({e.Message}), so its bones stay still: run kiln cook");
            return null;
        }
    }

    private static void Warn(string mod, string text) => BlocksBridge.Log(LogLevel.Warn, $"blocks: {mod}: {text}");
}
