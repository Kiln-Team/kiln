// SPDX-License-Identifier: MIT
// Since 0.2.0-dev.33.45. A pool levels out while it is drained, and water poured into one column runs on into columns whose turn has
// not come. A reversal that goes cell by cell and never past the recorded level then leaves part of the recorded volume
// undone. What the level kept from its cell is moved at the end, over the entry's own columns: poured into the lowest
// surface first, up to the surface that stood there before the edit, or drawn from the highest first, down to the level
// the water stood at before. Only recorded volume and never more of it: each unit moved comes off the credit it was
// recorded with. Every write is asked about like any other water step and is part of the reversal's record.
namespace Kiln;

internal sealed partial class JournalReversal
{
    // One run of recorded water in one of the entry's columns. A column can have two: a pool, and a puddle on a ledge above
    // it. Surfaces are in units above cell 0 (y * 256 + the cell's).
    private sealed class WaterRun
    {
        internal int X, Z;
        internal int Low, High;  // the cells that held water (High exclusive); the lowest is the run's floor
        internal int Limit;      // exclusive: where the entry's cells of the column end, or its next run begins
        // The surface before the edit: the highest standing one a patch recorded (Held), and that of the first patch that
        // saw the run, before water that came back could be seen there (First); null: dry.
        internal long? Held, First;
        internal bool Seen;
        internal long Fill, Drain;    // how far up and how far down it may be brought (Reach)
        internal int AreaTop;         // the highest High of the runs its water touched, directly or through others
        internal WaterRules[] Rules = [];
        // The runs in the four columns round it whose water overlapped its own in height: water moves between them.
        internal readonly List<WaterRun> Beside = new(4);
        internal long Floor => Low * (long)Water.UnitsPerCell;
    }

    // A run in one direction of the walk: what it is brought to and the cells looked at for it.
    private sealed class SweptColumn(WaterRun run, long target, int top)
    {
        internal readonly WaterRun Run = run;
        internal readonly long Target = target;
        internal readonly CellBox Looked = new(run.X, run.Low, run.Z, 1, Math.Max(1, top - run.Low), 1);
        internal long Surface;  // as last looked at
        internal WaterPatch? Record;  // what the walk has written there: a patch of the inverse, or one of its own (_unrecorded)
    }

    // The volume the level kept from its cells in one direction, by the cell it was recorded at. What is moved instead
    // comes off those cells' credits, so an entry that is kept with a part undone (a job's rollback that stopped) never
    // gives the same water a second time.
    private sealed class Leftover(WaterLog water)
    {
        private readonly List<(int Patch, int Cell)> _cells = new();
        private int _next;
        internal long Units { get; private set; }

        internal void Add(int patch, int cell, int units)
        {
            if (units <= 0) return;
            _cells.Add((patch, cell));
            Units += units;
        }

        internal void Take(int units)
        {
            Units -= units;
            while (units > 0 && _next < _cells.Count)
            {
                var (patch, cell) = _cells[_next];
                var credit = water.Credit(patch, cell);
                var n = Math.Min(Math.Abs(credit), units);
                water.SetCredit(patch, cell, credit - Math.Sign(credit) * n);
                units -= n;
                if (n == Math.Abs(credit)) _next++;
            }
        }
    }

    // One direction of the walk: its columns are looked at, put in order, then written in that order; water flows while a
    // pass goes over them, so another pass follows while one still moves water.
    private sealed class WaterSweep(bool pour, Leftover left, List<SweptColumn> columns, bool brief)
    {
        internal readonly bool Pour = pour;
        internal readonly Leftover Left = left;
        internal readonly List<SweptColumn> Columns = columns;
        internal readonly List<string> Why = new();  // why a column was passed over, each reason once
        internal readonly int Count = brief ? Math.Min(columns.Count, BriefColumns) : columns.Count;
        internal bool Looking = !brief;
        internal int Next, Pass = 1;
        internal void Again() { Pass++; Moved = 0; Next = 0; Looking = !brief; }
        internal long Moved;  // units this pass
        internal void Passed(string why) { if (!Why.Contains(why)) Why.Add(why); Next++; }
    }

    // A pass places most of what is left; a later one finds the room that flowing water has opened again since.
    private const int SweepPasses = 8;
    // What is left below the WaterShort threshold (1% / 1 cell) is not worth a walk over every column. It is tried on
    // this many, about a tick's water steps, so that undo and redo in turn do not lose a little each time.
    private const int BriefColumns = 128;

    private readonly Leftover _toPour = new(entry.Water), _toDraw = new(entry.Water);
    private bool _swept = entry.Water.Count == 0;
    private readonly List<WaterSweep> _sweeps = new();
    private readonly List<SweptColumn> _unrecorded = new();  // columns whose Record is not in the inverse yet
    private Dictionary<(int X, int Z), List<WaterPatch>>? _written;  // the inverse's patches by column, once the walk writes

    // What each patch's credits asked for, before any was used: water into its cells, out of them, or both. One without any
    // left was used up by a job's rollback that stopped; what the edit did there says it, so that the columns whose own
    // water is back are still there for what is left of the others'. Noted when a patch's turn comes (Turn).
    [Flags] private enum Moves : byte { None, Adds = 1, Removes = 2 }
    private readonly Moves[] _moves = new Moves[entry.Water.Count];
    // The direction of each cell of a patch that has both (composed edits in one column), so that the walk never takes a
    // cell the reversal drew from for one it pours into.
    private readonly Dictionary<int, sbyte[]> _directions = new();

    private WaterPatch Turn(int patch)
    {
        var p = entry.Water[patch];
        var moves = Moves.None;
        foreach (var credit in p.Credits) moves |= credit < 0 ? Moves.Adds : credit > 0 ? Moves.Removes : Moves.None;
        for (var i = 0; moves == Moves.None && i < p.Credits.Length; i++)
            moves = p.After[i] < p.Before[i] ? Moves.Adds : p.After[i] > p.Before[i] ? Moves.Removes : Moves.None;
        _moves[patch] = moves;
        if (moves == (Moves.Adds | Moves.Removes)) _directions[patch] = Array.ConvertAll(p.Credits, static c => (sbyte)Math.Sign(c));
        return p;
    }

    // The columns of one direction, from the patches as they were recorded. Worked out only when something is left to move
    // in that direction: it goes over the whole entry.
    private List<SweptColumn> PlanSweep(bool pour)
    {
        var want = pour ? Moves.Adds : Moves.Removes;
        var patches = entry.Water;
        var at = new Dictionary<(int X, int Z), int>();
        var columns = new List<(int First, List<int>? More)>();  // indexes of a column's matching patches, in order
        for (var i = 0; i < patches.Count; i++)
        {
            if ((_moves[i] & want) == 0) continue;
            var key = patches.ColumnOf(i);
            if (at.TryAdd(key, columns.Count)) { columns.Add((i, null)); continue; }
            var c = at[key];
            if (columns[c].More is { } more) more.Add(i);
            else columns[c] = (columns[c].First, [i]);
        }
        var runs = new List<WaterRun>(columns.Count);
        var firstRun = new int[columns.Count + 1];  // runs[firstRun[c]..firstRun[c + 1]] are column c's
        var column = new List<(WaterPatch, sbyte[]?)>();
        for (var c = 0; c < columns.Count; c++)
        {
            column.Clear();
            column.Add((patches[columns[c].First], _directions.GetValueOrDefault(columns[c].First)));
            if (columns[c].More is { } more)
                foreach (var i in more) column.Add((patches[i], _directions.GetValueOrDefault(i)));
            Runs(column, pour, runs);
            firstRun[c + 1] = runs.Count;
        }
        for (var c = 0; c < columns.Count; c++)
        {
            var (x, z) = patches.ColumnOf(columns[c].First);
            for (var side = 0; side < 2; side++)
            {
                if (!at.TryGetValue(side == 0 ? (x + 1, z) : (x, z + 1), out var o)) continue;
                for (var i = firstRun[c]; i < firstRun[c + 1]; i++)
                for (var j = firstRun[o]; j < firstRun[o + 1]; j++)
                    if (Math.Max(runs[i].Low, runs[j].Low) < Math.Min(runs[i].High, runs[j].High))
                    { runs[i].Beside.Add(runs[j]); runs[j].Beside.Add(runs[i]); }
            }
        }
        Reach(runs, pour);
        var result = new List<SweptColumn>(runs.Count);
        foreach (var run in runs)
        {
            if (pour)
            {
                if (run.Fill > run.Floor)
                    result.Add(new(run, run.Fill, Math.Min(run.Limit, Math.Max(run.High, CeilingCell(run.Fill)))));
            }
            else result.Add(new(run, run.Drain, Math.Min(run.Limit, run.AreaTop)));
        }
        return result;
    }

    private static int CeilingCell(long surface) => (int)((surface + Water.UnitsPerCell - 1) / Water.UnitsPerCell);
    private static bool Opposite(sbyte[]? directions, int cell, bool pour) =>
        directions is not null && (pour ? directions[cell] > 0 : directions[cell] < 0);

    // Adds the runs of one column, lowest first: cells next to each other that held water in any of its patches for this direction.
    private static void Runs(List<(WaterPatch Patch, sbyte[]? Directions)> column, bool pour, List<WaterRun> runs)
    {
        var box = column[0].Patch.Box;
        int bottom = box.Y, top = box.Y + box.SizeY, start = runs.Count;
        foreach (var (p, _) in column)
        {
            bottom = Math.Min(bottom, p.Box.Y); top = Math.Max(top, p.Box.Y + p.Box.SizeY);
        }
        Span<bool> wet = top - bottom <= 512 ? stackalloc bool[top - bottom] : new bool[top - bottom];
        wet.Clear();
        foreach (var (p, directions) in column)
            for (var i = 0; i < p.Credits.Length; i++)
                // (a cell with neither water nor credit: dry, or one a reversal's record did not write;
                // a cell whose credit belongs to the other direction stays with that direction's plan)
                if (!Opposite(directions, i, pour) && (p.Before[i] != 0 || p.After[i] != 0 || p.Credits[i] != 0))
                    wet[p.Box.Y - bottom + i] = true;
        for (var i = 0; i < wet.Length; i++)
        {
            if (!wet[i]) continue;
            var run = new WaterRun { X = box.X, Z = box.Z, Low = bottom + i, Limit = top };
            while (i < wet.Length && wet[i]) i++;
            run.High = bottom + i;
            if (runs.Count > start) runs[^1].Limit = run.Low;
            runs.Add(run);
        }
        for (var r = start; r < runs.Count; r++)
        foreach (var (p, directions) in column)
        {
            var run = runs[r];
            int from = Math.Max(run.Low, p.Box.Y) - p.Box.Y, to = Math.Min(run.High, p.Box.Y + p.Box.SizeY) - p.Box.Y;
            long? surface = null;
            bool saw = false, wetBelow = false, stands = true;
            for (var i = from; i < to; i++)
            {
                if (Opposite(directions, i, pour) || p.Before[i] == 0 && p.After[i] == 0 && p.Credits[i] == 0) continue;
                saw = true;
                if (p.Before[i] == 0) continue;
                surface = (p.Box.Y + i) * (long)Water.UnitsPerCell + p.Before[i];
                // Less than half a cell of water with more above it is falling, not standing: no surface to pour up to. (The
                // lowest cell may hold little because ground fills the rest of it.)
                stands &= !wetBelow || p.Before[i] >= Water.UnitsPerCell / 2 || i + 1 >= to || p.Before[i + 1] == 0;
                if (stands) run.Held = Math.Max(run.Held ?? long.MinValue, surface.Value);
                wetBelow = true;
            }
            if (!saw) continue;
            if (run.Rules.Length == 0) run.Rules = p.Rules;
            else if (p.Rules.Length > 0) run.Rules = WaterRules.Merge(run.Rules, p.Rules);
            if (!run.Seen) { run.Seen = true; run.First = surface; }
        }
    }

    // How far each run may be filled or drained. A column whose turn came late was recorded with the water that had run
    // into or out of it by then, so its neighbours say more: water side by side stood at one level, as far as that is above
    // both floors. The highest level that reached a run is what it may be filled to, the lowest it drained toward what it
    // may be drawn down to. A ridge between two pools ends both at its top.
    private static void Reach(List<WaterRun> runs, bool pour)
    {
        var next = new PriorityQueue<WaterRun, long>();
        if (pour)
        {
            foreach (var run in runs)
            {
                run.Fill = run.Held ?? long.MinValue;
                if (run.Held is not null) next.Enqueue(run, -run.Fill);
            }
            while (next.TryDequeue(out var run, out var order))
            {
                if (-order != run.Fill) continue;  // raised since
                foreach (var o in run.Beside)
                    if (run.Fill > o.Floor && run.Fill > o.Fill) { o.Fill = run.Fill; next.Enqueue(o, -o.Fill); }
            }
            foreach (var run in runs)
                if (run.Fill != long.MinValue) run.Fill = Math.Min(run.Fill, run.Limit * (long)Water.UnitsPerCell);
            return;
        }
        foreach (var run in runs)
        {
            run.Drain = run.First ?? run.Floor;
            next.Enqueue(run, run.Drain);
        }
        while (next.TryDequeue(out var run, out var order))
        {
            if (order != run.Drain) continue;  // lowered since
            foreach (var o in run.Beside)
                if (Math.Max(run.Drain, o.Floor) is var down && down < o.Drain) { o.Drain = down; next.Enqueue(o, down); }
        }
        var area = new List<WaterRun>();
        foreach (var first in runs)
        {
            if (first.AreaTop != 0) continue;
            area.Clear(); area.Add(first); first.AreaTop = first.High;
            var top = first.High;
            for (var i = 0; i < area.Count; i++)
                foreach (var o in area[i].Beside)
                    if (o.AreaTop == 0) { o.AreaTop = o.High; area.Add(o); top = Math.Max(top, o.High); }
            foreach (var run in area) run.AreaTop = top;
        }
    }

    // What the recorded cells' turns left to move, decided when the last of them is done: drawing first, as they do. The
    // measure of a whole walk is that of an incomplete result: a tiny remainder below WaterShort is not worth one.
    private void BeginSweeps()
    {
        foreach (var left in new[] { _toDraw, _toPour })
        {
            if (left.Units == 0) continue;
            var pour = left == _toPour;
            var columns = PlanSweep(pour);
            if (columns.Count > 0) _sweeps.Add(new(pour, left, columns, Brief(left)));
        }
        _swept = _sweeps.Count == 0;
    }
    private bool Brief(Leftover left) => !WaterShort(left.Units, _waterRecorded);

    // One step: one column looked at or written (the water pace counts it).
    private int StepSweep()
    {
        var s = _sweeps[0];
        if (s.Left.Units <= 0 || s.Next >= s.Count)
        {
            EndPass(s);
            return 1;
        }
        var c = s.Columns[s.Next];
        var run = c.Run;
        var (units, why) = Kiln.Water.World.Sample(c.Looked);
        if (units is null && Later(why)) { WaitingForWater = true; return 0; }
        if (units is null) { s.Passed(why); return 1; }
        var surface = run.Floor;
        for (var i = units.Length - 1; i >= 0; i--)
            if (units[i] > 0) { surface = (run.Low + i) * (long)Water.UnitsPerCell + units[i]; break; }
        if (s.Looking) { c.Surface = surface; s.Next++; return 1; }

        var from = 0;  // the lowest cell the write reaches: up from the surface, or down from it
        var room = s.Pour ? OpenUpTo(c, ref surface) - surface : Above(run, units, c.Target, s.Left.Units, out from);
        var n = (int)Math.Min(Math.Min(room, s.Left.Units), int.MaxValue);
        if (n <= 0) { s.Next++; return 1; }
        if (s.Pour) from = (int)Math.Floor(surface / (double)Water.UnitsPerCell);
        var to = (int)Math.Ceiling((s.Pour ? surface + n : surface) / (double)Water.UnitsPerCell);
        var cells = new CellBox(run.X, from, run.Z, 1, Math.Max(1, to - from), 1);
        if (Refusal(run.Rules, cells) is { Length: > 0 } refusal) { s.Passed(refusal); return 1; }

        Recording(c);  // room for the record before the write
        // the cell the game is asked at: the one the water goes on, or the top of what is there
        var aim = (int)Math.Floor((s.Pour ? surface : surface - 1) / (double)Water.UnitsPerCell);
        var center = Kiln.Water.Center(new(run.X, aim, run.Z));
        var radius = Kiln.Water.World.Grid.CellSize / 2;
        var result = s.Pour
            ? Kiln.Water.Writes.Add(center, n, radius, false)
            : Kiln.Water.Writes.Remove(center, n, radius);
        if (result.Status is WaterStatus.ChunkNotLoaded or WaterStatus.NotReady or WaterStatus.Budget && result.Units == 0)
        { WaitingForWater = true; return 0; }
        var moved = Math.Clamp(result.Units, 0, n);
        if (moved > 0)
        {
            Note(c, units, surface, s.Pour, moved);
            s.Left.Take(moved);
            s.Moved += moved;
            _waterRestored += moved; _waterMissing -= moved;
        }
        if (result.Status != WaterStatus.Ok) s.Passed(Kiln.Water.Reason(result.Status));
        else s.Next++;
        return 1;
    }

    // A sampling the world refuses for this tick only.
    private static bool Later(string why) => why is "BudgetExceeded" or "FrameBudget" or "WorldNotReady";

    // The water a column holds above `target`, at most `most` of it, and the lowest cell that much is taken from. Cell by
    // cell, not by the surface: where water is falling into a pool, the surface is the stream's and most of what is under
    // it is air, so a draw down from there would take the difference out of the pool, below its old level.
    private static long Above(WaterRun run, ushort[] units, long target, long most, out int from)
    {
        long above = 0;
        from = run.Low;
        for (var i = units.Length - 1; i >= 0 && above < most; i--)
        {
            var part = Math.Clamp((run.Low + i) * (long)Water.UnitsPerCell + units[i] - target, 0, units[i]);
            if (part <= 0) continue;
            above += part; from = run.Low + i;
        }
        return Math.Min(above, most);
    }

    // How high water may be poured on `surface`: up to the target, but not into or past a cell that has been closed since
    // the edit. A dry column built up from its floor takes the water on top of that. (Without its voxel tiles, which water
    // does not need, nobody has built there.)
    private static long OpenUpTo(SweptColumn c, ref long surface)
    {
        if (surface >= c.Target || !Kiln.Water.World.IsLoaded(c.Looked)) return c.Target;
        var voxels = Kiln.Water.World.Read(c.Looked);
        var y = (int)(surface / Water.UnitsPerCell) - c.Run.Low;
        if (surface == c.Run.Floor)
        {
            while (y < voxels.Length && Closed(voxels[y])) y++;
            surface = (c.Run.Low + y) * (long)Water.UnitsPerCell;
        }
        while (y < voxels.Length && !Closed(voxels[y])) y++;
        return Math.Min(c.Target, (c.Run.Low + y) * (long)Water.UnitsPerCell);
    }
    private static bool Closed(Voxel v) => v.IsSolid || v.IsBuilding;

    // The end of looking (the columns go in order of their surfaces) or of a pass of writes.
    private void EndPass(WaterSweep s)
    {
        if (s.Left.Units > 0 && s.Looking)
        {
            var ordered = s.Pour ? s.Columns.OrderBy(c => c.Surface).ToList() : s.Columns.OrderByDescending(c => c.Surface).ToList();
            s.Columns.Clear();
            s.Columns.AddRange(ordered);
            s.Looking = false; s.Next = 0;
            return;
        }
        if (s.Left.Units > 0 && s.Moved > 0 && s.Pass < SweepPasses) { s.Again(); return; }
        if (WaterShort(s.Left.Units, _waterRecorded))
            foreach (var why in s.Why) Incomplete(why);
        _sweeps.RemoveAt(0);
        _swept = _sweeps.Count == 0;
        if (!_swept) return;
        foreach (var c in _unrecorded) Inverse.AddWater(c.Record!);
        _unrecorded.Clear();
    }

    // Where what the walk writes in this run is recorded. The inverse's newest patch over the run takes it, so that undo and
    // redo in turn do not add a patch a column each time; else a patch of its own.
    private void Recording(SweptColumn c)
    {
        if (c.Record is not null) return;
        var run = c.Run;
        if (_written is null)
        {
            _written = new();
            foreach (var p in Inverse.Water) Written(p);
        }
        if (_written.TryGetValue((run.X, run.Z), out var patches))
            for (var i = patches.Count - 1; i >= 0; i--)
            {
                var p = patches[i];
                if (p.Box.Y <= run.Low && p.Box.Y + p.Box.SizeY >= run.Limit)
                {
                    p.Rules = WaterRules.Merge(p.Rules, run.Rules);
                    c.Record = p;
                    return;
                }
                if (p.Box.Y < run.Limit && p.Box.Y + p.Box.SizeY > run.Low) break;  // a part of it: that order stays
            }
        var height = run.Limit - run.Low;
        c.Record = new(new(run.X, run.Low, run.Z, 1, height, 1), new ushort[height], new ushort[height]) { Rules = run.Rules };
        Written(c.Record);
        _unrecorded.Add(c);

        void Written(WaterPatch p)
        {
            if (!_written!.TryGetValue((p.Box.X, p.Box.Z), out var column)) _written[(p.Box.X, p.Box.Z)] = column = new(1);
            column.Add(p);
        }
    }

    // `amount` units written at the run's surface (poured up from it, or drawn down from it) go into its record cell by cell,
    // as the write's own cells would.
    private static void Note(SweptColumn c, ushort[] looked, long surface, bool pour, int amount)
    {
        var run = c.Run;
        var record = c.Record!;
        var y = (int)Math.Floor((pour ? surface : surface - 1) / (double)Water.UnitsPerCell);
        for (; amount > 0 && y >= run.Low && y < run.Limit; y += pour ? 1 : -1)
        {
            var level = y - run.Low < looked.Length ? looked[y - run.Low] : (ushort)0;  // above what was looked at: dry
            var take = Math.Min(amount, pour ? Water.UnitsPerCell - level : level);
            if (take <= 0) continue;
            amount -= take;
            var i = y - record.Box.Y;
            if (record.Credits[i] == 0) record.Before[i] = level;
            record.Credits[i] += pour ? take : -take;
            record.After[i] = (ushort)Math.Clamp((long)record.Before[i] + record.Credits[i], 0, ushort.MaxValue);
            if (record.Credits[i] == 0) record.Before[i] = record.After[i] = 0;
        }
    }
}
