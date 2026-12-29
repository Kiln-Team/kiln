// SPDX-License-Identifier: MIT
// Lab only. /ww commands for tools/labbot/verify_water_wake.py: many wet 8 m water chunks inside Flame Altar bases, so a
// SceneChunk reset asks for more than 100 of them to wake at once (docs/re/world.md "Waking a sleeping chunk, and the
// 100-chunk ceiling"). Every command ends with one kiln.log line "water-wake-test: DONE <what> ..." or "... FAIL <what> ...".
//   ww ground <x> <z>   the ground height there
//   ww base <x> <z>     a Flame Altar on that ground, and its zone
//   ww pits             in every water chunk of every zone that is loaded: a 3 m pit at the chunk's middle, filled with water
//   ww pour <cells>     pours into every pit; an asleep chunk refuses it. Writes each pit's answer to pits-pour.json
//   ww level <name>     the water in the pits: how many are wet, how much in all. Writes each pit's water to pits-<name>.json
//   ww reset <seconds>  the game's SceneChunk reset after <seconds> instead of 30 minutes (this process only, server 27410843)
//   ww basin <name> <x> <z> <keep|gamesave|base>
//                       one 3 m wet basin saved to reset-basins.json for tools/labbot/verify_water_reset.py
//   ww basins-level <tag>
//                       reads every saved basin's water cells (reloading reset-basins.json after restart) -> basins-<tag>.json
//   ww basins-clear     forgets saved basins and deletes reset-basins.json
//   ww site <name> <x> <z> <keep|gamesave|base>
//                       one combined site (water basin, dry dug pit, raised terrain mound, Rough Wood Block cube) saved
//                       to reset-sites.json for tools/labbot/verify_world_reset.py
//   ww sites-read <tag> reads live water and live voxel cells (Build.ReadAsync / Build.BlockAt) for every saved site ->
//                       sites-<tag>.json
//   ww release-site <name>
//                       calls Build.Release on every kept 16 m chunk overlapping saved site <name>
//   ww sites-clear      forgets saved sites and deletes reset-sites.json
using System.Globalization;
using System.Runtime.InteropServices;
using System.Text.Json;
using Kiln;

namespace WaterWakeTest;

public sealed partial class WaterWakeTestMod : Mod
{
    private const double ChunkSize = 8;      // metres: 16 cells of 0.5 m
    private const double PitHalf = 1.5;      // metres
    private static readonly BuildOptions Edit = new() { Flags = BuildFlags.InBases, Journal = false };
    private static readonly WaterOptions Wet = new() { Flags = BuildFlags.InBases, Journal = false, ColumnsPerStep = 64, LoadTimeout = TimeSpan.FromSeconds(5) };

    internal sealed record BasinSpec(string Mode, double X, double FloorY, double LevelY, double Z);
    internal sealed record CellBoxSpec(int X, int Y, int Z, int SizeX, int SizeY, int SizeZ)
    {
        public CellBox ToBox() => new(X, Y, Z, SizeX, SizeY, SizeZ);
        public static CellBoxSpec From(CellBox b) => new(b.X, b.Y, b.Z, b.SizeX, b.SizeY, b.SizeZ);
    }
    internal sealed record SiteSpec(
        string Mode,
        double WaterX, double WaterFloorY, double WaterLevelY, double WaterZ,
        CellBoxSpec PitBox,
        CellBoxSpec MoundBox, byte MoundMaterial,
        CellBoxSpec BlockBox, byte BlockMaterial);
    internal sealed record SiteReading(
        double? Water,
        int? PitAir, int PitTotal,
        int? MoundSolid, int MoundTotal,
        int? BlockCells, int BlockTotal,
        string? BlockAt);

    private readonly Dictionary<(int X, int Z), (WorldPosition Floor, double Level)> _pits = new();
    private Dictionary<string, BasinSpec> _basins = new(StringComparer.Ordinal);
    private Dictionary<string, SiteSpec> _sites = new(StringComparer.Ordinal);
    private IDisposable? _cmd;
    private bool _busy;

    private string BasinsPath => Path.Combine(Context.DataDirectory, "reset-basins.json");
    private string SitesPath => Path.Combine(Context.DataDirectory, "reset-sites.json");

    public override void OnLoad() =>
        _cmd = Commands.Register("ww", Run, CommandPermission.Everyone, usage: "ground | base | pits | pour | level | reset | basin | basins-level | basins-clear | site | sites-read | release-site | sites-clear | safe | plants | trees-clear | tree | release-tree | undo-tree | tree-read", description: "water-wake-test (lab)");

    public override void OnUnload() => _cmd?.Dispose();

    private void Say(string line) => Log.Info("water-wake-test: " + line);

    private void Run(CommandContext c)
    {
        var what = c.Args.Count > 0 ? c.Args[0] : "";
        double N(int i) => double.Parse(c.Args[i], CultureInfo.InvariantCulture);
        if (_busy) { Say($"FAIL {what} busy"); return; }
        var work = what switch
        {
            "ground" => GroundAt(N(1), N(2)),
            "base" => Base(N(1), N(2)),
            "pits" => Pits(),
            "pour" => Pour(N(1)),
            "level" => Task.FromResult(Level(c.Args[1])),
            "reset" => Task.FromResult(Reset(N(1))),
            "basin" => Basin(c.Args[1], N(2), N(3), c.Args[4]),
            "basins-level" => BasinsLevel(c.Args[1]),
            "basins-clear" => Task.FromResult(BasinsClear()),
            "site" => Site(c.Args[1], N(2), N(3), c.Args[4]),
            "sites-read" => SitesRead(c.Args[1]),
            "release-site" => Task.FromResult(ReleaseSite(c.Args[1])),
            "sites-clear" => Task.FromResult(SitesClear()),
            "safe" => Task.FromResult(Safe(c.Source.Player)),
            "plants" => Task.FromResult(Plants(N(1), N(2), N(3))),
            "trees-clear" => Task.FromResult(TreesClear()),
            "tree" => Tree(c.Args[1], N(2), N(3), N(4), N(5), N(6)),
            "release-tree" => Task.FromResult(ReleaseTree(c.Args[1])),
            "undo-tree" => UndoTree(c.Args[1]),
            "tree-read" => Task.FromResult(TreeRead(c.Args[1])),
            _ => throw new CommandException("ground | base | pits | pour | level | reset | basin | basins-level | basins-clear | site | sites-read | release-site | sites-clear | safe | plants | trees-clear | tree | release-tree | undo-tree | tree-read"),
        };
        _busy = true;
        _ = Finish(what, work);
        c.Reply("started");
    }

    private async Task Finish(string what, Task<string> work)
    {
        try { Say($"DONE {what} {await work}"); }
        catch (Exception e) { Say($"FAIL {what} {e.GetType().Name}: {e.Message}"); }
        finally { _busy = false; }
    }

    private static string F(double v) => v.ToString("0.##", CultureInfo.InvariantCulture);

    // Creatures at the driver's far point kill a naked lab bot in seconds, and a dead bot cannot be teleported back.
    private static string Safe(EntityId player)
    {
        if (player == EntityId.None) throw new InvalidOperationException("no calling player");
        Combat.SetInvulnerable(player);
        return $"entity={player.Value} invulnerable={Combat.IsInvulnerable(player)}";
    }

    private static async Task<(double Y, byte Material)?> GroundSample(double x, double z)
    {
        var box = Build.BoxBetween(new WorldPosition(x, 600, z), new WorldPosition(x, 1200, z));
        if (!await Build.Load(box, TimeSpan.FromSeconds(20))) return null;
        var cells = await Build.ReadAsync(box);
        for (var y = box.SizeY - 1; y >= 0; y--)
        {
            var c = cells[box.Index(0, y, 0)];
            if (c.Fill > 0 && c.Material is > 0 and < 128)
                return (Build.CornerOf(new CellPos(box.X, box.Y + y, box.Z)).Y + c.Fill / 255.0 * 0.5, c.Material);
        }
        return null;
    }

    private static async Task<double?> Ground(double x, double z) => (await GroundSample(x, z))?.Y;

    private static async Task<string> GroundAt(double x, double z) =>
        await Ground(x, z) is { } y ? $"x={F(x)} y={F(y)} z={F(z)}" : throw new InvalidOperationException($"no ground at {F(x)}, {F(z)}");

    private static bool Has(GameDataEntry t, string component)
    {
        try { return t.GetJson(component) != null; }
        catch (KeyNotFoundException) { return false; }
    }

    private async Task<string> Base(double x, double z)
    {
        var y = await Ground(x, z) ?? throw new InvalidOperationException("no ground");
        var altar = Content.Templates.Where(t => t.Name.Contains("Altar", StringComparison.OrdinalIgnoreCase) && Has(t, "BaseIdComponent")).MinBy(t => t.Name, StringComparer.Ordinal)
                    ?? throw new InvalidOperationException("no Flame Altar template");
        var placed = Build.PlaceProp(altar.Guid, new WorldPosition(x, y + 0.05, z), null, 0, new BuildOptions { Flags = BuildFlags.AllowAltars | BuildFlags.InBases });
        for (var i = 0; i < 240; i++)
        {
            if (Build.Bases.FirstOrDefault(b => b.Altar == placed && !b.Abandoned) is { } zone)
                return $"{altar.Name} {placed} at {F(x)} {F(y)} {F(z)}, zone centre {F(zone.Center.X)} {F(zone.Center.Y)} {F(zone.Center.Z)} half {F(zone.Half.X)} {F(zone.Half.Y)} {F(zone.Half.Z)}, {Build.Bases.Count} base(s)";
            await Context.Scheduler.NextTick();
        }
        throw new InvalidOperationException($"{altar.Name} {placed} made no zone in 240 steps");
    }

    private async Task<string> Pits()
    {
        int made = 0, failed = 0, dry = 0, outside = 0;
        var why = new Dictionary<string, int>();
        void Because(string reason) { failed++; why[reason] = why.GetValueOrDefault(reason) + 1; }
        foreach (var zone in Build.Bases.Where(b => !b.Abandoned).ToList())
        {
            var (x0, x1) = ((int)Math.Floor((zone.Center.X - zone.Half.X) / ChunkSize), (int)Math.Floor((zone.Center.X + zone.Half.X) / ChunkSize));
            var (z0, z1) = ((int)Math.Floor((zone.Center.Z - zone.Half.Z) / ChunkSize), (int)Math.Floor((zone.Center.Z + zone.Half.Z) / ChunkSize));
            for (var cx = x0; cx <= x1; cx++)
            for (var cz = z0; cz <= z1; cz++)
            {
                if (_pits.ContainsKey((cx, cz))) continue;
                double x = (cx + 0.5) * ChunkSize, z = (cz + 0.5) * ChunkSize;
                if (!await Build.Load(Build.BoxAround(zone.Center with { X = x, Z = z }, PitHalf, 1, PitHalf), TimeSpan.FromSeconds(5))) { Because("not loaded"); continue; }
                double lo = double.MaxValue, hi = double.MinValue;
                foreach (var (dx, dz) in new[] { (0.0, 0.0), (-2, -2), (2, -2), (-2, 2), (2, 2) })
                {
                    if (await Ground(x + dx, z + dz) is not { } g) continue;
                    lo = Math.Min(lo, g); hi = Math.Max(hi, g);
                }
                if (hi < lo) { Because("no ground"); continue; }
                double floor = lo - 2.5, level = lo - 0.5;
                if (!zone.Contains(new WorldPosition(x, floor, z)) || !zone.Contains(new WorldPosition(x, level, z))) { outside++; continue; }
                var dug = await Build.Dig(BuildShape.Box(new WorldPosition(x, (floor + hi + 1) / 2, z), PitHalf, (hi + 1 - floor) / 2, PitHalf), Edit);
                if (!dug.Ok) { Because("dig " + dug.Refusal); continue; }
                var fill = Build.BoxBetween(new WorldPosition(x - PitHalf + 0.3, floor + 0.3, z - PitHalf + 0.3), new WorldPosition(x + PitHalf - 0.3, level, z + PitHalf - 0.3));
                var wet = await Water.Fill(fill, Wet);
                if (!wet.Ok) { Because("water " + wet.Reason); continue; }
                if (wet.CellsAdded <= 0) dry++;
                _pits[(cx, cz)] = (new WorldPosition(x, floor, z), level);
                made++;
            }
        }
        return $"made {made} failed {failed} outside {outside} dry {dry} pits {_pits.Count}{(why.Count > 0 ? ": " + string.Join(", ", why.Select(w => $"{w.Key} x{w.Value}")) : "")}";
    }

    // An asleep chunk answers "not loaded" until it wakes: half a second is enough for one that will.
    private static readonly WaterOptions Quick = Wet with { LoadTimeout = TimeSpan.FromSeconds(0.5) };

    private async Task<string> Pour(double cells)
    {
        var ok = 0;
        var why = new Dictionary<string, int>();
        var answers = new SortedDictionary<string, string>(StringComparer.Ordinal);
        foreach (var (chunk, (floor, level)) in _pits.ToList())
        {
            var r = await Water.Pour(floor with { Y = level }, cells, 0.5, Quick);
            answers[$"{chunk.X},{chunk.Z}"] = r.Ok ? "ok" : r.Reason;
            if (r.Ok) ok++;
            else why[r.Reason] = why.GetValueOrDefault(r.Reason) + 1;
        }
        Write("pour", answers);
        return $"ok {ok} of {_pits.Count}{(why.Count > 0 ? ": " + string.Join(", ", why.Select(w => $"{w.Key} x{w.Value}")) : "")}";
    }

    private string Level(string name)
    {
        int wet = 0, unread = 0;
        double cells = 0;
        var pits = new SortedDictionary<string, double?>(StringComparer.Ordinal);
        foreach (var (chunk, (floor, level)) in _pits)
        {
            var box = Build.BoxBetween(new WorldPosition(floor.X - PitHalf + 0.3, floor.Y, floor.Z - PitHalf + 0.3), new WorldPosition(floor.X + PitHalf - 0.3, level + 1.5, floor.Z + PitHalf - 0.3));
            double? pit = 0;
            for (var x = box.X; x < box.X + box.SizeX && pit is not null; x++)
            for (var z = box.Z; z < box.Z + box.SizeZ && pit is not null; z++)
            {
                var c = Water.Column(x, z, box.Y, box.Y + box.SizeY);
                pit = c.Ok ? pit + c.Cells : null;
            }
            pits[$"{chunk.X},{chunk.Z}"] = pit;
            if (pit is null) { unread++; continue; }
            if (pit > 0) wet++;
            cells += pit.Value;
        }
        Write(name, pits);
        return $"wet {wet} unread {unread} pits {_pits.Count} cells {F(cells)}";
    }

    private void Write(string name, object what)
    {
        Directory.CreateDirectory(Context.DataDirectory);
        File.WriteAllText(Path.Combine(Context.DataDirectory, $"pits-{name}.json"), JsonSerializer.Serialize(what));
    }

    // ---- SceneChunk reset preservation check (tools/labbot/verify_water_reset.py) ----------------------------------

    private void LoadBasins()
    {
        if (!File.Exists(BasinsPath)) return;
        _basins = JsonSerializer.Deserialize<Dictionary<string, BasinSpec>>(File.ReadAllText(BasinsPath)) ?? new(StringComparer.Ordinal);
    }

    private void SaveBasins()
    {
        Directory.CreateDirectory(Context.DataDirectory);
        File.WriteAllText(BasinsPath, JsonSerializer.Serialize(_basins));
    }

    private string BasinsClear()
    {
        _basins.Clear();
        if (File.Exists(BasinsPath)) File.Delete(BasinsPath);
        return "cleared";
    }

    private async Task<string> Basin(string name, double x, double z, string mode)
    {
        if (mode is not ("keep" or "gamesave" or "base"))
            throw new ArgumentException($"unknown mode '{mode}' (expected keep, gamesave or base)");
        double lo = double.MaxValue, hi = double.MinValue;
        foreach (var (dx, dz) in new[] { (0.0, 0.0), (-2.0, -2.0), (2.0, -2.0), (-2.0, 2.0), (2.0, 2.0) })
        {
            if (await Ground(x + dx, z + dz) is not { } g) continue;
            lo = Math.Min(lo, g); hi = Math.Max(hi, g);
        }
        if (hi < lo) throw new InvalidOperationException($"no ground at {F(x)}, {F(z)}");
        double floor = lo - 2.5, level = lo - 0.5;
        var insideBase = Build.Bases.Any(b => !b.Abandoned && b.Contains(new WorldPosition(x, floor, z)) && b.Contains(new WorldPosition(x, level, z)));
        var touchesBase = Build.Bases.Any(b => !b.Abandoned && (b.Contains(new WorldPosition(x, floor, z)) || b.Contains(new WorldPosition(x, level, z))));
        if (mode == "base" && !insideBase) throw new InvalidOperationException($"base basin at {F(x)}, {F(z)} is not inside an active Flame Altar");
        if (mode != "base" && touchesBase) throw new InvalidOperationException($"{mode} basin at {F(x)}, {F(z)} overlaps a Flame Altar base");

        var flags = mode switch
        {
            "base" => BuildFlags.InBases,
            "gamesave" => BuildFlags.GameSave,
            _ => BuildFlags.None,
        };
        var digOpts = new BuildOptions { Flags = flags, Journal = false };
        var wetOpts = new WaterOptions { Flags = flags, Journal = false, ColumnsPerStep = 64, LoadTimeout = TimeSpan.FromSeconds(10) };

        var dug = await Build.Dig(BuildShape.Box(new WorldPosition(x, (floor + hi + 1) / 2, z), PitHalf, (hi + 1 - floor) / 2, PitHalf), digOpts);
        if (!dug.Ok) throw new InvalidOperationException($"dig failed: {dug.Refusal}");
        var fill = Build.BoxBetween(new WorldPosition(x - PitHalf + 0.3, floor + 0.3, z - PitHalf + 0.3), new WorldPosition(x + PitHalf - 0.3, level, z + PitHalf - 0.3));
        var wet = await Water.Fill(fill, wetOpts);
        if (!wet.Ok || wet.CellsAdded <= 0) throw new InvalidOperationException($"water fill failed: ok={wet.Ok} added={F(wet.CellsAdded)} reason={wet.Reason}");

        if (_basins.Count == 0) LoadBasins();
        _basins[name] = new BasinSpec(mode, x, floor, level, z);
        SaveBasins();
        return $"{name} mode={mode} at {F(x)} {F(floor)} {F(z)} added={F(wet.CellsAdded)}";
    }

    private async Task<string> BasinsLevel(string tag)
    {
        if (_basins.Count == 0) LoadBasins();
        if (_basins.Count == 0) throw new InvalidOperationException("no saved basins in reset-basins.json");
        var results = new SortedDictionary<string, double?>(StringComparer.Ordinal);
        foreach (var (name, b) in _basins.OrderBy(kv => kv.Key, StringComparer.Ordinal))
        {
            var loadBox = Build.BoxBetween(new WorldPosition(b.X - PitHalf - 1, b.FloorY - 1, b.Z - PitHalf - 1), new WorldPosition(b.X + PitHalf + 1, b.LevelY + 2, b.Z + PitHalf + 1));
            await Build.Load(loadBox, TimeSpan.FromSeconds(20));
            var box = Build.BoxBetween(new WorldPosition(b.X - PitHalf + 0.3, b.FloorY, b.Z - PitHalf + 0.3), new WorldPosition(b.X + PitHalf - 0.3, b.LevelY + 1.5, b.Z + PitHalf - 0.3));
            double? total = null;
            for (var attempt = 0; attempt < 60 && total is null; attempt++)
            {
                double sum = 0;
                var ok = true;
                for (var cx = box.X; cx < box.X + box.SizeX && ok; cx++)
                for (var cz = box.Z; cz < box.Z + box.SizeZ && ok; cz++)
                {
                    var col = Water.Column(cx, cz, box.Y, box.Y + box.SizeY);
                    if (!col.Ok) ok = false;
                    else sum += col.Cells;
                }
                if (ok) total = sum;
                else await Context.Scheduler.NextTick();
            }
            results[name] = total;
        }
        Directory.CreateDirectory(Context.DataDirectory);
        File.WriteAllText(Path.Combine(Context.DataDirectory, $"basins-{tag}.json"), JsonSerializer.Serialize(results));
        return string.Join(" ", results.Select(kv => $"{kv.Key}={(kv.Value is { } v ? F(v) : "unread")}"));
    }

    // ---- Combined SceneChunk reset check: water, pit, mound, block (tools/labbot/verify_world_reset.py) ------------

    private const byte RoughWoodBlock = 143;

    private void LoadSites()
    {
        if (!File.Exists(SitesPath)) return;
        _sites = JsonSerializer.Deserialize<Dictionary<string, SiteSpec>>(File.ReadAllText(SitesPath)) ?? new(StringComparer.Ordinal);
    }

    private void SaveSites()
    {
        Directory.CreateDirectory(Context.DataDirectory);
        File.WriteAllText(SitesPath, JsonSerializer.Serialize(_sites));
    }

    private string SitesClear()
    {
        _sites.Clear();
        if (File.Exists(SitesPath)) File.Delete(SitesPath);
        return "cleared";
    }

    private static int CountAir(Voxel[] cells)
    {
        var n = 0;
        foreach (var v in cells)
            if (v.Fill == 0 && !v.IsBuilding) n++;
        return n;
    }

    private static int CountTerrain(Voxel[] cells)
    {
        var n = 0;
        foreach (var v in cells)
            if (v.Fill > 0 && v.Material is > 0 and < 128) n++;
        return n;
    }

    private static int CountBuilding(Voxel[] cells, byte material)
    {
        var n = 0;
        foreach (var v in cells)
            if (v.IsBuilding && v.Material == material) n++;
        return n;
    }

    private static CellBox UnionBoxes(params CellBox[] boxes)
    {
        int x0 = int.MaxValue, y0 = int.MaxValue, z0 = int.MaxValue;
        int x1 = int.MinValue, y1 = int.MinValue, z1 = int.MinValue;
        foreach (var b in boxes)
        {
            x0 = Math.Min(x0, b.X); y0 = Math.Min(y0, b.Y); z0 = Math.Min(z0, b.Z);
            x1 = Math.Max(x1, b.X + b.SizeX); y1 = Math.Max(y1, b.Y + b.SizeY); z1 = Math.Max(z1, b.Z + b.SizeZ);
        }
        return new CellBox(x0, y0, z0, x1 - x0, y1 - y0, z1 - z0);
    }

    private static IEnumerable<WorldPosition> BoxCorners(WorldPosition lo, WorldPosition hi)
    {
        yield return new(lo.X, lo.Y, lo.Z);
        yield return new(hi.X, lo.Y, lo.Z);
        yield return new(lo.X, hi.Y, lo.Z);
        yield return new(hi.X, hi.Y, lo.Z);
        yield return new(lo.X, lo.Y, hi.Z);
        yield return new(hi.X, lo.Y, hi.Z);
        yield return new(lo.X, hi.Y, hi.Z);
        yield return new(hi.X, hi.Y, hi.Z);
    }

    private static async Task<(double Lo, double Hi, byte Material)> SampleFootprint(double cx, double cz, double r)
    {
        double lo = double.MaxValue, hi = double.MinValue;
        byte mat = 2;
        foreach (var (dx, dz) in new[] { (0.0, 0.0), (-r, -r), (r, -r), (-r, r), (r, r) })
        {
            if (await GroundSample(cx + dx, cz + dz) is not { } g) continue;
            lo = Math.Min(lo, g.Y);
            hi = Math.Max(hi, g.Y);
            if (dx == 0 && dz == 0) mat = g.Material;
        }
        if (hi < lo) throw new InvalidOperationException($"no ground at {F(cx)}, {F(cz)}");
        return (lo, hi, mat);
    }

    private async Task<double?> ReadWaterBox(double wx, double floorY, double levelY, double wz)
    {
        var box = Build.BoxBetween(new WorldPosition(wx - PitHalf + 0.3, floorY, wz - PitHalf + 0.3), new WorldPosition(wx + PitHalf - 0.3, levelY + 1.5, wz + PitHalf - 0.3));
        for (var attempt = 0; attempt < 60; attempt++)
        {
            double sum = 0;
            var ok = true;
            for (var cx = box.X; cx < box.X + box.SizeX && ok; cx++)
            for (var cz = box.Z; cz < box.Z + box.SizeZ && ok; cz++)
            {
                var col = Water.Column(cx, cz, box.Y, box.Y + box.SizeY);
                if (!col.Ok) ok = false;
                else sum += col.Cells;
            }
            if (ok) return sum;
            await Context.Scheduler.NextTick();
        }
        return null;
    }

    private async Task<string> Site(string name, double x, double z, string mode)
    {
        if (mode is not ("keep" or "gamesave" or "base"))
            throw new ArgumentException($"unknown mode '{mode}' (expected keep, gamesave or base)");

        // Four spatially disjoint features clustered around (x, z) so all four fit inside one 40 m Flame Altar base
        // (when centered at ax + 8, az) while staying > 4 m apart (distinct 4 m voxel blocks):
        //   water basin at (x, z), dry pit at (x, z + 5), terrain mound at (x, z - 5), building block at (x + 4.5, z).
        double wx = x, wz = z;
        double px = x, pz = z + 5.0;
        double mx = x, mz = z - 5.0;
        double bx = x + 4.5, bz = z;

        var (wLo, wHi, _) = await SampleFootprint(wx, wz, 2.0);
        var (pLo, pHi, _) = await SampleFootprint(px, pz, 1.5);
        var (mLo, mHi, mMat) = await SampleFootprint(mx, mz, 1.0);
        var (_, bHi, _) = await SampleFootprint(bx, bz, 0.75);

        double wFloor = wLo - 2.5, wLevel = wLo - 0.5, wTop = wHi + 1.0;
        double pFloor = pLo - 2.5, pTop = pHi + 1.0;
        double mBottom = mLo - 0.5, mTop = mHi + 2.5;

        var pitBox = Build.BoxBetween(new WorldPosition(px - 0.75, pFloor + 0.75, pz - 0.75), new WorldPosition(px + 0.75, pLo - 0.75, pz + 0.75));
        var moundBox = Build.BoxBetween(new WorldPosition(mx - 0.5, mHi + 0.75, mz - 0.5), new WorldPosition(mx + 0.5, mHi + 1.75, mz + 0.5));
        var blockMin = Build.CellOf(new WorldPosition(bx - 0.5, bHi + 0.75, bz - 0.5));
        var blockBox = new CellBox(blockMin.X, blockMin.Y, blockMin.Z, 2, 2, 2);

        // Verify base containment across all four features (padded 1 m for Build.Dig/Add's 1-cell border).
        var blockLoPos = Build.CornerOf(blockBox.Min);
        var blockHiPos = Build.CornerOf(blockBox.End);
        var checkPoints = BoxCorners(new(wx - PitHalf - 1, wFloor - 1, wz - PitHalf - 1), new(wx + PitHalf + 1, wTop + 1, wz + PitHalf + 1))
            .Concat(BoxCorners(new(px - PitHalf - 1, pFloor - 1, pz - PitHalf - 1), new(px + PitHalf + 1, pTop + 1, pz + PitHalf + 1)))
            .Concat(BoxCorners(new(mx - 2.0, mBottom - 1, mz - 2.0), new(mx + 2.0, mTop + 1, mz + 2.0)))
            .Concat(BoxCorners(new(blockLoPos.X - 1, blockLoPos.Y - 1, blockLoPos.Z - 1), new(blockHiPos.X + 1, blockHiPos.Y + 1, blockHiPos.Z + 1)))
            .ToArray();
        var activeBases = Build.Bases.Where(b => !b.Abandoned).ToList();
        var insideOneBase = activeBases.Any(b => checkPoints.All(b.Contains));
        var touchesAnyBase = activeBases.Any(b => checkPoints.Any(b.Contains));
        if (mode == "base" && !insideOneBase)
            throw new InvalidOperationException($"base site '{name}' at {F(x)}, {F(z)} does not fit inside one active Flame Altar");
        if (mode != "base" && touchesAnyBase)
            throw new InvalidOperationException($"{mode} site '{name}' at {F(x)}, {F(z)} overlaps a Flame Altar base");

        // Pre-flight check on untouched ground/air so the site is unambiguous before we mutate anything.
        var prePit = await Build.ReadAsync(pitBox, TimeSpan.FromSeconds(20));
        if (CountAir(prePit) * 10 > prePit.Length)
            throw new InvalidOperationException($"site '{name}' pit ground is already hollow ({CountAir(prePit)}/{prePit.Length} air)");
        var preMound = await Build.ReadAsync(moundBox, TimeSpan.FromSeconds(20));
        if (CountTerrain(preMound) * 10 > preMound.Length)
            throw new InvalidOperationException($"site '{name}' mound air space is occupied ({CountTerrain(preMound)}/{preMound.Length} solid)");
        var preBlock = await Build.ReadAsync(blockBox, TimeSpan.FromSeconds(20));
        if (CountBuilding(preBlock, RoughWoodBlock) > 0)
            throw new InvalidOperationException($"site '{name}' block space already has material {RoughWoodBlock}");

        var flags = mode switch
        {
            "base" => BuildFlags.InBases,
            "gamesave" => BuildFlags.GameSave,
            _ => BuildFlags.None,
        };
        var editOpts = new BuildOptions { Flags = flags, Journal = false };
        var wetOpts = new WaterOptions { Flags = flags, Journal = false, ColumnsPerStep = 64, LoadTimeout = TimeSpan.FromSeconds(10) };

        // 1. Water basin (dug + filled with water)
        var wDug = await Build.Dig(BuildShape.Box(new WorldPosition(wx, (wFloor + wTop) / 2, wz), PitHalf, (wTop - wFloor) / 2, PitHalf), editOpts);
        if (!wDug.Ok) throw new InvalidOperationException($"water basin dig failed: {wDug.Refusal}");
        var wFillBox = Build.BoxBetween(new WorldPosition(wx - PitHalf + 0.3, wFloor + 0.3, wz - PitHalf + 0.3), new WorldPosition(wx + PitHalf - 0.3, wLevel, wz + PitHalf - 0.3));
        var airAtFirst = CountAir(await Build.ReadAsync(wFillBox, TimeSpan.FromSeconds(20)));
        var wet = await Water.Fill(wFillBox, wetOpts);
        // A Fill right after the dig can add nothing and still say ok, with the cells already reading as air: ask again.
        var fills = 1;
        while (wet.Ok && wet.CellsAdded <= 0 && fills < 50)
        {
            for (var t = 0; t < 4; t++) await Context.Scheduler.NextTick();
            wet = await Water.Fill(wFillBox, wetOpts);
            fills++;
        }
        var basin = $"dig cells={wDug.CellsChanged} verified={wDug.Verified} kept={wDug.Kept}, air at first fill {airAtFirst}/{wFillBox.Count}, fills {fills}";
        if (!wet.Ok || wet.CellsAdded <= 0)
            throw new InvalidOperationException($"water fill failed: ok={wet.Ok} added={F(wet.CellsAdded)} reason={wet.Reason}; {basin}, air now {CountAir(await Build.ReadAsync(wFillBox, TimeSpan.FromSeconds(20)))}");

        // 2. Dry terrain pit
        var pDug = await Build.Dig(BuildShape.Box(new WorldPosition(px, (pFloor + pTop) / 2, pz), PitHalf, (pTop - pFloor) / 2, PitHalf), editOpts);
        if (!pDug.Ok) throw new InvalidOperationException($"dry pit dig failed: {pDug.Refusal}");
        var postPit = await Build.ReadAsync(pitBox, TimeSpan.FromSeconds(20));
        var pitAir = CountAir(postPit);
        if (pitAir * 2 < postPit.Length)
            throw new InvalidOperationException($"dry pit did not clear ({pitAir}/{postPit.Length} air)");

        // 3. Raised terrain mound
        var mAdded = await Build.Add(BuildShape.Box(new WorldPosition(mx, (mBottom + mTop) / 2, mz), 1.0, (mTop - mBottom) / 2, 1.0), mMat, editOpts);
        if (!mAdded.Ok) throw new InvalidOperationException($"mound add failed: {mAdded.Refusal}");
        var postMound = await Build.ReadAsync(moundBox, TimeSpan.FromSeconds(20));
        var moundSolid = CountTerrain(postMound);
        if (moundSolid * 2 < postMound.Length)
            throw new InvalidOperationException($"mound did not fill ({moundSolid}/{postMound.Length} solid)");

        // 4. Ordinary building block (2x2x2 cube of Rough Wood Block, raw voxel material 143)
        var bCells = Enumerable.Repeat(Voxel.Of(RoughWoodBlock), (int)blockBox.Count).ToArray();
        var bWritten = await Build.WriteAsync(blockBox, bCells, editOpts);
        if (!bWritten.Ok) throw new InvalidOperationException($"block write failed: {bWritten.Refusal}");
        var postBlock = await Build.ReadAsync(blockBox, TimeSpan.FromSeconds(20));
        var blockCount = CountBuilding(postBlock, RoughWoodBlock);
        if (blockCount != postBlock.Length)
            throw new InvalidOperationException($"block readback incomplete ({blockCount}/{postBlock.Length})");

        if (_sites.Count == 0) LoadSites();
        _sites[name] = new SiteSpec(
            mode,
            wx, wFloor, wLevel, wz,
            CellBoxSpec.From(pitBox),
            CellBoxSpec.From(moundBox), mMat,
            CellBoxSpec.From(blockBox), RoughWoodBlock);
        SaveSites();
        return $"{name} mode={mode} at {F(x)} {F(z)} water+={F(wet.CellsAdded)} pit={pitAir}/{postPit.Length} mound={moundSolid}/{postMound.Length}(m{mMat}) block={blockCount}/{postBlock.Length}(m{RoughWoodBlock}); basin {basin}";
    }

    private async Task<string> SitesRead(string tag)
    {
        if (_sites.Count == 0) LoadSites();
        if (_sites.Count == 0) throw new InvalidOperationException("no saved sites in reset-sites.json");
        var results = new SortedDictionary<string, SiteReading>(StringComparer.Ordinal);
        foreach (var (name, s) in _sites.OrderBy(kv => kv.Key, StringComparer.Ordinal))
        {
            var waterLoadBox = Build.BoxBetween(
                new WorldPosition(s.WaterX - PitHalf - 1, s.WaterFloorY - 1, s.WaterZ - PitHalf - 1),
                new WorldPosition(s.WaterX + PitHalf + 1, s.WaterLevelY + 2, s.WaterZ + PitHalf + 1));
            var pitBox = s.PitBox.ToBox();
            var moundBox = s.MoundBox.ToBox();
            var blockBox = s.BlockBox.ToBox();
            var loadBox = UnionBoxes(waterLoadBox, pitBox, moundBox, blockBox);
            await Build.Load(loadBox, TimeSpan.FromSeconds(20));

            var water = await ReadWaterBox(s.WaterX, s.WaterFloorY, s.WaterLevelY, s.WaterZ);

            int? pitAir = null, moundSolid = null, blockCells = null;
            string? blockAt = null;
            try { pitAir = CountAir(await Build.ReadAsync(pitBox, TimeSpan.FromSeconds(20))); }
            catch (BuildException) { }
            try { moundSolid = CountTerrain(await Build.ReadAsync(moundBox, TimeSpan.FromSeconds(20))); }
            catch (BuildException) { }
            try { blockCells = CountBuilding(await Build.ReadAsync(blockBox, TimeSpan.FromSeconds(20)), s.BlockMaterial); }
            catch (BuildException) { }
            try
            {
                var q = Build.BlockAt(Build.CenterOf(blockBox.Min));
                blockAt = q.Ok ? (q.Info?.Kind.ToString() ?? "Air") : $"refused:{q.Refusal}";
            }
            catch (Exception) { }

            results[name] = new SiteReading(
                water,
                pitAir, (int)pitBox.Count,
                moundSolid, (int)moundBox.Count,
                blockCells, (int)blockBox.Count,
                blockAt);
        }
        Directory.CreateDirectory(Context.DataDirectory);
        File.WriteAllText(Path.Combine(Context.DataDirectory, $"sites-{tag}.json"), JsonSerializer.Serialize(results));
        return string.Join(" | ", results.Select(kv =>
        {
            var r = kv.Value;
            var w = r.Water is { } v ? F(v) : "unread";
            var p = r.PitAir is { } pa ? $"{pa}/{r.PitTotal}" : "unread";
            var m = r.MoundSolid is { } ms ? $"{ms}/{r.MoundTotal}" : "unread";
            var b = r.BlockCells is { } bc ? $"{bc}/{r.BlockTotal}" : "unread";
            return $"{kv.Key}:w={w},p={p},m={m},b={b}";
        }));
    }

    private string ReleaseSite(string name)
    {
        if (_sites.Count == 0) LoadSites();
        if (!_sites.TryGetValue(name, out var s))
            throw new InvalidOperationException($"unknown site '{name}' in reset-sites.json");
        var waterBox = Build.BoxBetween(
            new WorldPosition(s.WaterX - PitHalf - 1, s.WaterFloorY - 1, s.WaterZ - PitHalf - 1),
            new WorldPosition(s.WaterX + PitHalf + 1, s.WaterLevelY + 2, s.WaterZ + PitHalf + 1));
        var box = UnionBoxes(waterBox, s.PitBox.ToBox(), s.MoundBox.ToBox(), s.BlockBox.ToBox());
        // Pad by 2 cells (1 m) to cover the 1-cell border Build.Dig/Add touches on the outer edges.
        var releaseBox = new CellBox(box.X - 2, box.Y - 2, box.Z - 2, box.SizeX + 4, box.SizeY + 4, box.SizeZ + 4);
        var released = Build.Release(releaseBox);
        if (released <= 0)
            throw new InvalidOperationException($"site '{name}' released 0 kept chunks in {releaseBox}");
        return $"{name} released={released} box={releaseBox}";
    }

    // ---- the reset's 30 minutes ------------------------------------------------------------------------------------

    // Server 27410843, 0x6cba40 (the check of unused SceneChunks): mov rax, 1800000000000 ns at 0x6cc052.
    private const int ResetAt = 0x6cc052;
    private const long HalfHour = 1_800_000_000_000;
    private long _reset = HalfHour;

    [LibraryImport("kernel32", EntryPoint = "GetModuleHandleW")]
    private static partial nint GetModuleHandle(nint name);

    [LibraryImport("kernel32")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool VirtualProtect(nint at, nuint size, uint protect, out uint old);

    private unsafe string Reset(double seconds)
    {
        var at = (byte*)GetModuleHandle(0) + ResetAt;
        if (at[0] != 0x48 || at[1] != 0xb8 || Marshal.ReadInt64((nint)at, 2) != _reset) throw new InvalidOperationException("not server 27410843: the reset's 30 minutes are not at 0x6cc052");
        var ns = (long)(seconds * 1e9);
        if (!VirtualProtect((nint)at, 16, 0x40, out var old)) throw new InvalidOperationException("VirtualProtect refused");
        *(long*)(at + 2) = ns;   // 8 bytes inside one cache line
        VirtualProtect((nint)at, 16, old, out _);
        _reset = ns;
        return $"after {F(seconds)} s (the game's own: 1800 s)";
    }
}
