// SPDX-License-Identifier: MIT
using Kiln;
using Kiln.TestKit;
using Xunit;

namespace TerrainTests;

// Since 1.0.2: the water of an entry that is in history is packed (WaterLog). It takes a small part of the memory
// it took, reads back as it was recorded, is undone and redone as before, and counts by its size in the history's bounds.
// Actors 96331-96339.
public sealed partial class WaterTests
{
    private const int Floor = 104;
    private static long Total(Fake f) => f.Wet.Values.Sum(v => (long)v);

    // A lake drained in one call, as Water records it: a column a patch, with air above the water and a falling bed.
    private static JournalEntry Lake(int edge, int height)
    {
        var entry = new JournalEntry(BuildEditKind.Water, "player:96331");
        var rules = new[] { new WaterRules(new(96331), BuildFlags.InBases, null) };
        for (var z = 0; z < edge; z++)
        for (var x = 0; x < edge; x++)
        {
            ushort[] before = new ushort[height], after = new ushort[height];
            for (var y = (x + z) % 3; y < height - 2; y++) before[y] = (ushort)(y == height - 3 ? 1 + (x * 7 + z) % 256 : 256);
            entry.AddWater(new(new(64 + x, Floor, 64 + z, 1, height, 1), before, after) { Rules = rules });
        }
        return entry;
    }

    private static List<(CellBox Box, ushort[] Before, ushort[] After, int[] Credits, WaterRules[] Rules)> Copy(IEnumerable<WaterPatch> water) =>
        water.Select(p => (p.Box, p.Before.ToArray(), p.After.ToArray(), p.Credits.ToArray(), p.Rules.ToArray())).ToList();

    private static void Same(IReadOnlyList<(CellBox Box, ushort[] Before, ushort[] After, int[] Credits, WaterRules[] Rules)> a, IEnumerable<WaterPatch> water)
    {
        var b = Copy(water);
        Assert.Equal(a.Count, b.Count);
        for (var i = 0; i < b.Count; i++)
            Assert.True(a[i].Box == b[i].Box && a[i].Before.AsSpan().SequenceEqual(b[i].Before) && a[i].After.AsSpan().SequenceEqual(b[i].After)
                && a[i].Credits.AsSpan().SequenceEqual(b[i].Credits) && a[i].Rules.AsSpan().SequenceEqual(b[i].Rules), $"patch {i} differs");
    }

    // What the heap holds once what earlier tests left behind is gone.
    private static long Heap()
    {
        for (long last = GC.GetTotalMemory(true), n = 0; ; n++)
        {
            GC.Collect(); GC.WaitForPendingFinalizers();
            var now = GC.GetTotalMemory(true);
            if (Math.Abs(now - last) < 65536 || n == 20) return now;
            last = now;
        }
    }

    [Fact]
    public void A_big_lakes_record_shrinks_in_history_and_reads_back_as_it_was()
    {
        const int edge = 300, height = 12;  // 90,000 columns, a million cells
        var start = Heap();
        var entry = Lake(edge, height);
        var open = Heap() - start;
        var bytes = entry.Water.Bytes;
        var (cells, count, volume) = (entry.CellCount, entry.Water.Count, entry.Water.Volume);
        var recorded = Copy(entry.Water);
        var copied = Heap();
        entry.Settle();
        var packed = open - (copied - Heap());
        Console.WriteLine($"lake {edge} x {edge} x {height}: {open / 1048576.0:0.0} MB while recorded, {packed / 1048576.0:0.0} MB in history (counted as {entry.Water.Bytes / 1048576.0:0.0} MB, open as {bytes / 1048576.0:0.0} MB)");
        Assert.True(packed * 3 < open, $"{open} bytes before, {packed} after");
        Assert.InRange(entry.Water.Bytes, packed * 0.7, packed * 1.3);  // the bound counts what it really takes
        Assert.Equal((cells, count, volume), (entry.CellCount, entry.Water.Count, entry.Water.Volume));
        Same(recorded, entry.Water);
        entry.Water.Unpack();
        Same(recorded, entry.Water);
        GC.KeepAlive(recorded);
    }

    [Fact]
    public void Credits_beyond_a_short_and_patches_added_after_packing_are_kept()
    {
        var entry = new JournalEntry(BuildEditKind.Water, "player:96332");
        for (var i = 0; i < 700; i++)
            entry.AddWater(new(new(64, Floor, 64, 1, 3, 1), [0, 0, 0], [0, 256, 0]));  // one cell poured into again and again
        for (var i = 0; i < 700; i++) entry.AddWater(new(new(70 + i, Floor, 64, 1, 2, 1), [256, 9], [0, 0]));
        var recorded = Copy(entry.Water);
        Assert.Contains(recorded, p => p.Credits[1] == 700 * 256);
        entry.Settle();
        Same(recorded, entry.Water);
        Assert.Equal(700 * 256, entry.Water.Credit(699, 1));
        entry.Water.SetCredit(699, 1, 5);
        Assert.Equal(5, entry.Water[699].Credits[1]);
        entry.AddWater(new(new(64, Floor + 1, 64, 1, 1, 1), [256], [0]));  // composed with what is left there
        Assert.Equal(1401, entry.Water.Count);
        Assert.Equal(-256 + 5, entry.Water[1400].Credits[0]);
        Assert.Equal(0, entry.Water.Credit(699, 1));
    }

    // The same edit reversed from the packed and from the open record, with water that ran off and came in since.
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void A_packed_record_is_reversed_exactly_as_an_open_one(bool redo)
    {
        using var kiln = Start(out var f);
        (Dictionary<CellPos, ushort> Wet, UndoResult Result, JournalEntry Inverse, JournalEntry Left, int Calls) Run(bool pack)
        {
            f.Wet.Clear(); f.Calls.Clear();
            var entry = Lake(40, 6);
            for (var x = 64; x < 80; x++) f.Wet[new(x, Floor + 1, 70)] = (ushort)(x * 3);
            if (pack) entry.Settle();
            var reversal = new JournalReversal(entry, redo);
            for (var i = 0; !reversal.Done; i++) { Assert.True(i < 200_000, "it never ended"); reversal.Step(8192); }
            return (new(f.Wet), reversal.Result, reversal.Inverse, entry, f.Calls.Count);
        }
        kiln.Run(() =>
        {
            var open = Run(false);
            var packed = Run(true);
            Assert.Equal(open.Result, packed.Result);
            Assert.True(packed.Result.WaterRestored > 3900 && packed.Result.WaterMissing > 0, packed.Result.ToString());
            Assert.Equal(open.Calls, packed.Calls);
            Assert.Equal(open.Wet.OrderBy(w => (w.Key.X, w.Key.Y, w.Key.Z)), packed.Wet.OrderBy(w => (w.Key.X, w.Key.Y, w.Key.Z)));
            Same(Copy(open.Inverse.Water), packed.Inverse.Water);
            Same(Copy(open.Left.Water), packed.Left.Water);
        });
    }

    [Fact]
    public async Task A_lake_drained_and_filled_is_the_same_after_each_undo_and_redo()
    {
        using var kiln = Start(out var f);
        f.ColumnRemove = true;
        var box = new CellBox(64, Floor, 64, 48, 5, 48);
        for (var z = 64; z < 112; z++) for (var x = 64; x < 112; x++) for (var y = 0; y < 4; y++)
            f.Wet[new(x, Floor + y, z)] = (ushort)(y == 3 ? 1 + (x * 5 + z) % 256 : 256);
        var full = Snapshot();
        var options = new WaterOptions { Actor = new(96333), ColumnsPerStep = 512 };
        Assert.True((await kiln.Run(() => Water.Clear(box, options))).Ok);
        Assert.Equal(0, Total(f));
        Assert.True((await kiln.Run(() => Water.Fill(box, options))).Ok);
        var filled = Snapshot();
        for (var round = 0; round < 3; round++)
        {
            await Reverse(Build.Undo, []);
            await Reverse(Build.Undo, full);
            await Reverse(Build.Redo, []);
            await Reverse(Build.Redo, filled);
        }

        SortedDictionary<(int, int, int), ushort> Snapshot() =>
            new(f.Wet.Where(w => w.Value > 0).ToDictionary(w => (w.Key.X, w.Key.Y, w.Key.Z), w => w.Value));
        async Task Reverse(Func<string?, TimeSpan?, Task<UndoResult?>> reverse, SortedDictionary<(int, int, int), ushort> expected)
        {
            var r = (await kiln.Run(() => reverse("player:96333", null)))!;
            Assert.True(r.Complete, r.Reason); Assert.Equal(0, r.WaterMissing);
            Assert.Equal(expected, Snapshot());
        }
    }

    [Fact]
    public async Task The_historys_cell_bound_counts_water_by_the_memory_it_takes()
    {
        using var kiln = Start(out _);
        const string owner = "player:96334";
        kiln.Run(() => Build.ConfigureHistory(new() { Cells = 5000 }, owner));
        for (var i = 0; i < 3; i++)
        {
            // 512 cells in 256 columns: about 2,900 cells' worth of memory
            var r = await kiln.Run(() => Water.Fill(new(64 + 16 * i, Floor, 64, 16, 2, 16), new() { Actor = new(96334), ColumnsPerStep = 256 }));
            Assert.True(r.Ok, r.Reason);
        }
        var kept = Assert.Single(Build.History(owner));  // all three before: 1,536 cells
        Assert.Equal(512, kept.Cells);                   // what an entry says about itself is unchanged
        kiln.Run(() => Build.ConfigureHistory(new(), owner));
    }

    // A column that holds water that came and water that went keeps which cell is which (WaterPatch.Directions),
    // also where a later edit has used a cell's record up.
    [Fact]
    public void A_column_with_additions_and_removals_keeps_which_is_which()
    {
        var entry = new JournalEntry(BuildEditKind.Water, "player:96335");
        entry.AddWater(new(new(64, Floor, 64, 1, 4, 1), [256, 0, 9, 0], [0, 256, 9, 40]));
        entry.AddWater(new(new(64, Floor + 1, 64, 1, 1, 1), [256], [0]));
        entry.AddWater(new(new(66, Floor, 64, 1, 2, 1), [0, 0], [256, 7]));
        var directions = entry.Water.Select(p => p.Directions?.ToArray()).ToList();
        Assert.Contains(directions, d => d is not null);
        var recorded = Copy(entry.Water);
        entry.Settle();
        Assert.Equal(directions, entry.Water.Select(p => p.Directions?.ToArray()));
        entry.Water.Unpack();
        Assert.Equal(directions, entry.Water.Select(p => p.Directions?.ToArray()));
        Same(recorded, entry.Water);
    }

    // Asking about an undo, or an undo that is refused or canceled before it writes, leaves the record packed.
    [Fact]
    public async Task An_undo_that_never_started_leaves_the_record_packed()
    {
        using var kiln = Start(out _);
        const string owner = "player:96336";
        Assert.True((await kiln.Run(() => Water.Fill(new(64, Floor, 64, 16, 2, 16), new() { Actor = new(96336), ColumnsPerStep = 256 }))).Ok);
        var id = Assert.Single(Build.History(owner)).Id;
        var packed = kiln.Run(() => Journal.Find(id)!.Water.Bytes);
        Assert.True(kiln.Run(() => Build.CheckUndo(id, new())).Ok);
        Assert.Equal(packed, kiln.Run(() => Journal.Find(id)!.Water.Bytes));
        using var canceled = new CancellationTokenSource(); canceled.Cancel();
        var r = await kiln.Run(() => Build.UndoEntryWith(id, null, new BuildHistoryOptions { CancellationToken = canceled.Token }));
        Assert.False(r!.Complete);
        Assert.Equal(packed, kiln.Run(() => Journal.Find(id)!.Water.Bytes));
        r = await kiln.Run(() => Build.UndoEntry(id));
        Assert.True(r!.Complete, r.Reason);
    }
}
