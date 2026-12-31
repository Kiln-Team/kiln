// SPDX-License-Identifier: MIT
using System.Collections;

namespace Kiln;

// The water one history entry recorded, a patch per column and call. While the entry is made they are plain WaterPatch
// objects. An entry that goes into history is packed (since 1.0.2): a big lake is a hundred thousand columns, and
// as objects with three arrays each they held about 46 bytes for every cell until the player left. Packed, a column is one
// row of a table and a cell is 6 bytes. Nothing is lost: a patch reads back as it was recorded. Tick thread, as history is.
internal sealed class WaterLog : IReadOnlyList<WaterPatch>
{
    // Columns per block: small enough that no array of a usual block goes to the large object heap.
    private const int BlockColumns = 512;
    private List<WaterPatch> _open = new();
    private Block[]? _packed;
    private int _count;
    private long _cells, _bytes;  // of the packed patches

    public int Count => _packed is null ? _open.Count : _count;
    /// <summary>One patch. Packed: a copy, so change its credits with <see cref="SetCredit"/>.</summary>
    public WaterPatch this[int index] => _packed is { } blocks ? blocks[index / BlockColumns].Read(index % BlockColumns) : _open[index];
    /// <summary>The recorded cells, dry ones of a column included.</summary>
    public long Cells => _packed is null ? _open.Sum(p => (long)p.Before.Length) : _cells;
    /// <summary>What the record takes in memory, about.</summary>
    public long Bytes => _packed is null ? _open.Sum(p => OpenBytes + 8L * p.Before.Length) : _bytes;
    // One WaterPatch: the object, its three arrays' headers and its place in the list. Its cells: 2 + 2 + 4 bytes.
    private const int OpenBytes = 72 + 3 * 24 + 8;

    /// <summary>All that is left to reverse, in units.</summary>
    public long Volume => _packed is null ? _open.Sum(p => p.Credits.Sum(c => (long)Math.Abs(c))) : _packed.Sum(b => b.Volume);

    public void Add(WaterPatch patch) { Unpack(); _open.Add(patch); }
    public void EnsureCapacity(int patches) { Unpack(); _open.EnsureCapacity(patches); }
    public void RemoveAll(Predicate<WaterPatch> match) { Unpack(); _open.RemoveAll(match); }
    public int Credit(int index, int cell) =>
        _packed is { } blocks ? blocks[index / BlockColumns].Credit(index % BlockColumns, cell) : _open[index].Credits[cell];
    /// <summary>What is left to reverse in one cell.</summary>
    public void SetCredit(int index, int cell, int credit)
    {
        if (_packed is { } blocks) blocks[index / BlockColumns].SetCredit(index % BlockColumns, cell, credit);
        else _open[index].Credits[cell] = credit;
    }
    public IEnumerator<WaterPatch> GetEnumerator() { for (var i = 0; i < Count; i++) yield return this[i]; }
    IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();

    public void Pack()
    {
        if (_packed is not null || _open.Count == 0) return;
        var blocks = new Block[(_open.Count + BlockColumns - 1) / BlockColumns];
        long cells = 0, bytes = 0;
        for (var b = 0; b < blocks.Length; b++)
        {
            var from = b * BlockColumns;
            var block = blocks[b] = new(_open, from, Math.Min(BlockColumns, _open.Count - from));
            cells += block.Cells; bytes += block.Bytes;
        }
        (_count, _cells, _bytes, _packed) = (_open.Count, cells, bytes, blocks);
        _open = new();
    }
    /// <summary>Back to patches that can be changed in place (an entry is built on).</summary>
    public void Unpack()
    {
        if (_packed is null) return;
        _open = this.ToList();
        _packed = null;
    }

    private readonly record struct Column(int X, int Y, int Z, int Height, int From, int Kept, int At, int Rules);

    private sealed class Block
    {
        private readonly Column[] _columns;
        private readonly ushort[] _before, _after;  // the cells From..From + Kept of each column, one after the other
        private readonly short[]? _credits;
        private readonly int[]? _wide;  // instead, where a composed credit does not fit a short
        private readonly sbyte[]?[]? _directions;  // of the columns that hold additions and removals both (WaterPatch.Directions)
        private readonly List<WaterRules[]> _rules = new();
        internal long Cells { get; }
        internal long Bytes { get; }

        internal Block(List<WaterPatch> patches, int from, int count)
        {
            _columns = new Column[count];
            var kept = 0;
            var wide = false;
            for (var c = 0; c < count; c++)
            {
                var p = patches[from + c];
                int first = 0, end = p.Before.Length;
                while (first < end && Empty(p, first)) first++;
                while (end > first && Empty(p, end - 1)) end--;
                for (var i = first; i < end; i++) wide |= p.Credits[i] != (short)p.Credits[i];
                // Columns of one call share their rules, and so do most neighbours of a group.
                if (_rules.Count == 0 || !_rules[^1].AsSpan().SequenceEqual(p.Rules)) _rules.Add(p.Rules);
                if (p.Directions is { } both) (_directions ??= new sbyte[count][])[c] = both;
                _columns[c] = new(p.Box.X, p.Box.Y, p.Box.Z, p.Before.Length, first, end - first, kept, _rules.Count - 1);
                kept = checked(kept + end - first);
                Cells += p.Before.Length;
            }
            _before = new ushort[kept]; _after = new ushort[kept];
            if (wide) _wide = new int[kept]; else _credits = new short[kept];
            for (var c = 0; c < count; c++)
            {
                var p = patches[from + c];
                var at = _columns[c];
                Array.Copy(p.Before, at.From, _before, at.At, at.Kept);
                Array.Copy(p.After, at.From, _after, at.At, at.Kept);
                for (var i = 0; i < at.Kept; i++)
                    if (_wide is null) _credits![at.At + i] = (short)p.Credits[at.From + i];
                    else _wide[at.At + i] = p.Credits[at.From + i];
            }
            Bytes = 32L * count + (wide ? 8L : 6L) * kept + 32L * _rules.Count + 200
                + (_directions?.Sum(d => 8L + (d is null ? 0 : 24 + d.Length)) ?? 0);
        }
        internal long Volume => _wide?.Sum(c => (long)Math.Abs(c)) ?? _credits!.Sum(c => (long)Math.Abs((int)c));
        private static bool Empty(WaterPatch p, int i) => p.Before[i] == 0 && p.After[i] == 0 && p.Credits[i] == 0;

        internal WaterPatch Read(int column)
        {
            var at = _columns[column];
            ushort[] before = new ushort[at.Height], after = new ushort[at.Height];
            Array.Copy(_before, at.At, before, at.From, at.Kept);
            Array.Copy(_after, at.At, after, at.From, at.Kept);
            var patch = new WaterPatch(new(at.X, at.Y, at.Z, 1, at.Height, 1), before, after) { Rules = _rules[at.Rules] };
            for (var i = 0; i < at.Kept; i++) patch.Credits[at.From + i] = _wide is null ? _credits![at.At + i] : _wide[at.At + i];
            return patch.WithDirections((sbyte[]?)_directions?[column]?.Clone());
        }
        internal int Credit(int column, int cell)
        {
            var at = _columns[column];
            var i = cell - at.From;
            return (uint)i >= (uint)at.Kept ? 0 : _wide is null ? _credits![at.At + i] : _wide[at.At + i];
        }
        internal void SetCredit(int column, int cell, int credit)
        {
            var at = _columns[column];
            var i = cell - at.From;
            // A reversal only ever takes from a credit, so it still fits, and a cell without one is never asked for.
            if ((uint)i >= (uint)at.Kept) throw new ArgumentOutOfRangeException(nameof(cell));
            if (_wide is null) _credits![at.At + i] = checked((short)credit);
            else _wide[at.At + i] = credit;
        }
    }
}
