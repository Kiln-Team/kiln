// SPDX-License-Identifier: MIT
// How strongly bones spring on this PC (CharacterBones.PlayerSpringStrength and SetSpringStrength): the player's own setting, which
// kiln.json keeps (graphics.springStrength), and what each mod said for its own sets, which lasts until the mod unloads.
namespace Kiln;

internal static class SpringStrengths
{
    internal const float Max = GraphicsSettings.MaxSpringStrength;

    private static readonly object Gate = new();
    private static readonly Dictionary<string, (string Mod, uint Set, float Strength)> Own = new(StringComparer.Ordinal);  // by mod:set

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
            foreach (var own in Own.Values) BoneSinks.Springs?.Strength(own.Set, own.Strength);
    }

    private static void Tell(float player) => BoneSinks.Springs?.Strength(0, player);

    /// <summary>What a mod says for its set <paramref name="full"/>, which needn't be there yet: its number follows from its name.</summary>
    internal static void Set(string mod, string full, float strength)
    {
        var number = BoneCatalog.Number(full);
        lock (Gate)
        {
            Own[full] = (mod, number, strength);
            BoneSinks.Springs?.Strength(number, strength);
        }
    }

    internal static float Of(string set)
    {
        lock (Gate) return Own.TryGetValue(set, out var own) ? own.Strength : 1f;
    }

    /// <summary>The mod unloads: its sets spring as made again.</summary>
    internal static void Forget(string mod)
    {
        lock (Gate)
            foreach (var (name, own) in Own.Where(o => o.Value.Mod == mod).ToList())
            {
                Own.Remove(name);
                BoneSinks.Springs?.Strength(own.Set, 1f);
            }
    }

    internal static void ResetForTests()
    {
        lock (Gate) Own.Clear();
    }
}
