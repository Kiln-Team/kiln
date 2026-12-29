// SPDX-License-Identifier: MIT
// Do natural trees and bushes a mod removed stay gone across the game's 30-minute SceneChunk reset?
//   plants <x> <z> <r>      lists the tree and bush templates within r of (x, z)
//   trees-clear             forgets saved trees and deletes trees.json
//   tree <place> <x> <z> <r> <ax> <az>
//                           removes the natural tree (else bush) nearest (x, z) for place:
//                             base      (inside Flame Altar, BuildFlags.InBases)
//                             near-kept (outside base, near kept site, BuildFlags.None)
//                             far       (outside base, far from kept site, BuildFlags.None)
//                             gamesave  (outside base, BuildFlags.GameSave -> should come back at reset)
//                             released  (outside base, BuildFlags.None, then released with release-tree -> should come back)
//                             undo / undo-base (outside / inside an active base, followed by undo-tree)
//                           and remembers it with an untouched plant nearby
//   undo-tree <place>       undoes just that removal in the current session
//   release-tree <place>    calls Build.Release around the removed tree at <place>
//   tree-read <place>       whether the removed one and the untouched one stand
using System.Text.Json;
using System.Text.RegularExpressions;
using Kiln;

namespace WaterWakeTest;

public sealed partial class WaterWakeTestMod
{
    internal sealed record TreeSpec(
        Guid Template, string Name, double X, double Y, double Z,
        Guid OtherTemplate, string OtherName, double OtherX, double OtherY, double OtherZ);

    private static readonly Regex Woody = new("Tree|Bush|Shrub", RegexOptions.IgnoreCase);
    private static readonly Regex Debris = new("Stump|Fallen|Branch|Log_|Root", RegexOptions.IgnoreCase);
    private Dictionary<string, TreeSpec> _trees = new(StringComparer.Ordinal);

    private string TreesPath => Path.Combine(Context.DataDirectory, "trees.json");

    private void LoadTrees()
    {
        if (_trees.Count == 0 && File.Exists(TreesPath))
            _trees = JsonSerializer.Deserialize<Dictionary<string, TreeSpec>>(File.ReadAllText(TreesPath)) ?? new(StringComparer.Ordinal);
    }

    private string TreesClear()
    {
        _trees.Clear();
        if (File.Exists(TreesPath)) File.Delete(TreesPath);
        return "cleared";
    }

    private static double Flat(double x, double z, double x2, double z2) => Math.Sqrt((x - x2) * (x - x2) + (z - z2) * (z - z2));

    // Every static entity within r of (x, z), whatever its height.
    private static PlacedProp[] Around(double x, double z, double r) =>
        Build.Props(new WorldPosition(x - r, 500, z - r), new WorldPosition(x + r, 1300, z + r), PropFilter.All)
            .Where(p => Flat(p.Position.X, p.Position.Z, x, z) <= r).ToArray();

    // Shaper's lab rule (step L57) for a plant the game put there, narrowed to standing trees and bushes.
    private static bool NaturalWoody(PlacedProp p) =>
        p.ItemId is 0 or uint.MaxValue && p.TemplateName.StartsWith("Scatter_Loot_", StringComparison.OrdinalIgnoreCase) &&
        Woody.IsMatch(p.TemplateName) && !Debris.IsMatch(p.TemplateName) &&
        Spawn.Template(p.Template) is not ({ NeverSaved: true } or { Expires: true });

    private static bool UndoPlace(string place) => place is "undo" or "undo-base";

    // kiln-game-value: sigdb @build/SceneChunkLoadStep.fields (bit 31 identifies baked scene placements)
    private static bool Baked(PlacedProp p) => (p.Entity.Value & 0x80000000u) != 0;

    // Include dynamic copies even if their flags or item differ from the natural tree's.
    private static PlacedProp[] Matching(Guid template, WorldPosition at) =>
        Build.Props(new WorldPosition(at.X - 1, at.Y - 1, at.Z - 1), new WorldPosition(at.X + 1, at.Y + 1, at.Z + 1), PropFilter.All)
            .Where(p =>
            {
                double dx = p.Position.X - at.X, dy = p.Position.Y - at.Y, dz = p.Position.Z - at.Z;
                return p.Template == template && dx * dx + dy * dy + dz * dz <= 0.25;
            }).ToArray();

    private static string Plants(double x, double z, double r)
    {
        var all = Around(x, z, r);
        var woody = all.Where(p => Woody.IsMatch(p.TemplateName)).ToArray();
        var names = woody.GroupBy(p => (NaturalWoody(p) ? "" : "(not picked) ") + p.TemplateName).OrderByDescending(g => g.Count()).Take(10)
            .Select(g => $"{g.Key} x{g.Count()}");
        return $"at {F(x)} {F(z)} r={F(r)}: props={all.Length} natural={woody.Count(NaturalWoody)}: {string.Join(", ", names)}";
    }

    private async Task<string> Tree(string place, double x, double z, double r, double ax, double az)
    {
        if (!UndoPlace(place) && place is not ("base" or "near-kept" or "far" or "gamesave" or "released"))
            throw new ArgumentException($"unknown place '{place}'");
        if (_sites.Count == 0) LoadSites();
        LoadTrees();
        var bases = Build.Bases.Where(b => !b.Abandoned).ToArray();
        bool InBase(PlacedProp p) => bases.Any(b => b.Contains(p.Position));
        var kept = _sites.Values.Where(s => s.Mode == "keep").ToArray();
        // The 128 m cell the altar is in lies in one 256 m SceneChunk whether that grid starts at 0 or at 128.
        double cellX = Math.Floor(ax / 128) * 128, cellZ = Math.Floor(az / 128) * 128;
        bool ClearOfSites(double px, double pz) => _sites.Values.All(s => Flat(px, pz, s.WaterX, s.WaterZ) >= 10);
        // Keep >= 4 m separation between removed trees and controls so release-tree never overlaps another kept tree.
        bool ClearOfTrees(double px, double pz) =>
            _trees.Values.All(t => Flat(px, pz, t.X, t.Z) >= 4 && Flat(px, pz, t.OtherX, t.OtherZ) >= 4);
        var candidates = Around(x, z, r).Where(NaturalWoody).Where(p =>
        {
            double px = p.Position.X, pz = p.Position.Z;
            if (px < cellX || px >= cellX + 128 || pz < cellZ || pz >= cellZ + 128 || !ClearOfSites(px, pz)) return false;
            if (!ClearOfTrees(px, pz)) return false;
            var half = Math.Max(Math.Abs(px - ax), Math.Abs(pz - az));
            var nearKept = kept.Length == 0 ? double.MaxValue : kept.Min(s => Flat(px, pz, s.WaterX, s.WaterZ));
            return place switch
            {
                "base" => half <= 19,
                "undo-base" => half <= 19 && InBase(p) && Baked(p),
                "undo" => half > 24 && !InBase(p) && Baked(p),
                "near-kept" => half > 24 && nearKept <= 32,
                "far" => half > 24 && nearKept >= 48,
                "gamesave" => half > 24,
                "released" => half > 24 && nearKept >= 24,
                _ => false,
            };
        }).OrderByDescending(p => p.TemplateName.Contains("Tree", StringComparison.OrdinalIgnoreCase))
          .ThenBy(p => Flat(p.Position.X, p.Position.Z, x, z)).ToArray();
        var tree = candidates.FirstOrDefault(p => !UndoPlace(place) || Matching(p.Template, p.Position).Length == 1)
            ?? throw new InvalidOperationException($"no natural tree or bush for {place} within {F(r)} m of {F(x)} {F(z)}");
        var at = tree.Position;
        // An untouched plant nearby shows that a later read can see plants at all.
        var other = Around(at.X, at.Z, 40).Where(NaturalWoody)
            .Where(p => p.Entity != tree.Entity && ClearOfSites(p.Position.X, p.Position.Z) &&
                        ClearOfTrees(p.Position.X, p.Position.Z) && Flat(p.Position.X, p.Position.Z, at.X, at.Z) >= 4)
            .OrderBy(InBase) // Leave room for a second target inside the altar.
            .ThenBy(p => Flat(p.Position.X, p.Position.Z, at.X, at.Z)).FirstOrDefault()
            ?? throw new InvalidOperationException($"no second plant near {tree.TemplateName} to read as a control");
        var flags = place switch
        {
            "base" or "undo-base" => BuildFlags.InBases,
            "gamesave" => BuildFlags.GameSave,
            _ => BuildFlags.None,
        };
        var label = UndoPlace(place) ? $"water-wake-test {place}" : null;
        var removed = Build.TryRemoveProp(tree.Entity, new BuildOptions { Flags = flags, Journal = true, Label = label });
        if (!removed.Ok) throw new InvalidOperationException($"remove {tree.TemplateName} refused: {removed.Refusal}");
        for (var t = 0; t < 8; t++) await Context.Scheduler.NextTick();
        _trees[place] = new TreeSpec(tree.Template, tree.TemplateName, at.X, at.Y, at.Z,
            other.Template, other.TemplateName, other.Position.X, other.Position.Y, other.Position.Z);
        Directory.CreateDirectory(Context.DataDirectory);
        File.WriteAllText(TreesPath, JsonSerializer.Serialize(_trees));
        var extra = "";
        if (UndoPlace(place))
        {
            var family = Spawn.Template(tree.Template)?.Family;
            extra = $" family={(string.IsNullOrEmpty(family) ? "unknown" : family)}";
        }
        return $"{place} x={F(at.X)} y={F(at.Y)} z={F(at.Z)} flags={flags} name={tree.TemplateName} other={other.TemplateName} candidates={candidates.Length}{extra}";
    }

    private async Task<string> UndoTree(string place)
    {
        var owner = Build.JournalOwner();
        var entry = Build.History(owner).FirstOrDefault();
        if (!UndoPlace(place) || !_trees.ContainsKey(place) || entry is not { Kind: BuildEditKind.RemoveProp, PropsRemoved: 1 } ||
            entry.Label != $"water-wake-test {place}")
            throw new InvalidOperationException($"expected the removal for {place} at the top of the lab mod's history");
        var result = await Build.Undo(owner);
        if (result is null || result.Id != entry.Id || result.PropsRestored != 1)
            throw new InvalidOperationException($"could not undo {place}: {result?.Reason}");
        for (var t = 0; t < 8; t++) await Context.Scheduler.NextTick();
        return $"{place} entry={entry.Id} complete={result.Complete} {result.Reason}";
    }

    private string ReleaseTree(string place)
    {
        LoadTrees();
        if (!_trees.TryGetValue(place, out var t))
            throw new InvalidOperationException($"no removed tree for '{place}' in trees.json");
        var box = Build.BoxAround(new WorldPosition(t.X, t.Y, t.Z), 1.5, 2.0, 1.5);
        var chunks = Build.Release(box);
        return $"{place} chunks={chunks} box={box}";
    }

    private string TreeRead(string place)
    {
        LoadTrees();
        if (!_trees.TryGetValue(place, out var t)) throw new InvalidOperationException($"no removed tree for '{place}' in trees.json");
        static bool Stands(Guid template, double x, double y, double z) =>
            Around(x, z, 0.75).Any(p => p.Template == template && Math.Abs(p.Position.Y - y) < 1.5);
        var counts = "";
        if (UndoPlace(place))
        {
            var matches = Matching(t.Template, new WorldPosition(t.X, t.Y, t.Z));
            var baked = matches.Count(Baked);
            counts = $" matches={matches.Length} baked={baked} copies={matches.Length - baked}";
        }
        return $"{place} stands={Stands(t.Template, t.X, t.Y, t.Z)} other={Stands(t.OtherTemplate, t.OtherX, t.OtherY, t.OtherZ)} " +
               $"there={Around(t.X, t.Z, 1.5).Count(NaturalWoody)} around={Around(t.X, t.Z, 40).Count(NaturalWoody)}{counts}";
    }
}
