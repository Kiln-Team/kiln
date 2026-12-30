// SPDX-License-Identifier: MIT
// kiln.visuals' call for the figure in the game's character preview (KilnVisualsFigureApi, kiln_visuals.h; since 0.2.0-dev.33.42,
// selection_figure since 0.2.0-dev.33.45).
using System.Runtime.InteropServices;

namespace Kiln;

/// <summary>One main-menu character-selection slot's display overrides for native kiln.visuals.</summary>
internal sealed record SelectionFigureParts(
    uint Flags,
    uint PresetId,
    uint SkinAbgr,
    uint EyeBrowAbgr,
    uint EyeAbgr,
    uint HairColorId,
    uint BeardColorId,
    (uint Slot, uint Item)[] Items,
    PlacedDraw? Draw)
{
    internal bool IsEmpty => Flags == 0 && Items.Length == 0 && Draw is null;
    public bool Equals(SelectionFigureParts? o) => o is not null &&
        Flags == o.Flags && PresetId == o.PresetId && SkinAbgr == o.SkinAbgr && EyeBrowAbgr == o.EyeBrowAbgr &&
        EyeAbgr == o.EyeAbgr && HairColorId == o.HairColorId && BeardColorId == o.BeardColorId &&
        Items.AsSpan().SequenceEqual(o.Items) && PlacedDraws.Same(Draw, o.Draw);
    public override int GetHashCode() => HashCode.Combine(Flags, PresetId, SkinAbgr, EyeBrowAbgr, EyeAbgr, HairColorId, BeardColorId, Items.Length);
}

internal static unsafe class CharacterEditorPartsNative
{
    [StructLayout(LayoutKind.Sequential)]
    internal struct Part
    {
        internal uint Slot, Item;
    }

    /// <summary>KilnVisualsFigure (40 bytes).</summary>
    [StructLayout(LayoutKind.Sequential)]
    internal struct Figure
    {
        internal uint Size, Kind, Flags, Entity, List, SaveSlot, Count, Reserved;
        internal Part* Parts;
    }

    /// <summary>KilnVisualsSelectionFigure (56 bytes, since 0.2.0-dev.33.45).</summary>
    [StructLayout(LayoutKind.Sequential)]
    internal struct SelectionFigure
    {
        internal uint Size, SaveSlot, Flags, List, PresetId, SkinAbgr, EyeBrowAbgr, EyeAbgr, HairColorId, BeardColorId, Count, Reserved;
        internal Part* Parts;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Table
    {
        internal VisualsNative.TablePlaced Placed;
        private nint _wings;  // 1.0's row: not in this release
        internal delegate* unmanaged[Cdecl]<ulong, Figure*, uint*, int> Figure;
        internal delegate* unmanaged[Cdecl]<ulong, SelectionFigure*, uint*, int> SelectionFigure;
    }

    // kiln-game-value: not a game value: Kiln's own KILN_VISUALS_FIGURE_* / KILN_VISUALS_SLOT_* (kiln_visuals.h)
    private const uint KindNone = 0, KindEditor = 1, KindOwn = 2, FlagRows = 1, Barber = 0xffffffff;
    internal const uint SlotSkinColor = 1u << 0;
    internal const uint SlotEyeBrowColor = 1u << 1;
    internal const uint SlotEyeColor = 1u << 2;
    internal const uint SlotHairGradient = 1u << 3;
    internal const uint SlotBeardGradient = 1u << 4;
    internal const uint SlotBasePreset = 1u << 5;
    private const uint SlotClearAll = 0xffffffffu;
    // Per-slot placed-parts list IDs: strictly below CharacterEditorParts.ListId (0xFFFFFFFE) and above every real entity id.
    private const uint SlotListBase = 0xFFFFFFE0u;
    private static readonly int BaseFigureSize = (int)Marshal.OffsetOf<Table>(nameof(Table.SelectionFigure));

    private static readonly object Gate = new();
    private static ulong _owner;
    private static bool _listed;
    private static readonly HashSet<ushort> ListedSlots = [];

    /// <summary>The table with Figure (200 B), or null when kiln.visuals is missing or older.</summary>
    internal static Table* T
    {
        get
        {
            var t = VisualsNative.T;
            return t != null && t->Header.Version >= 2 && t->Header.Size >= (uint)BaseFigureSize && ((Table*)t)->Figure != null ? (Table*)t : null;
        }
    }

    /// <summary>The table with SelectionFigure (208 B, since 0.2.0-dev.33.45), or null with an older kiln-core.</summary>
    internal static Table* TSelection
    {
        get
        {
            var t = VisualsNative.T;
            return t != null && t->Header.Version >= 2 && t->Header.Size >= (uint)sizeof(Table) && ((Table*)t)->SelectionFigure != null ? (Table*)t : null;
        }
    }

    internal static uint SlotListId(ushort saveSlot) => SlotListBase - saveSlot;

    /// <summary>Puts <paramref name="parts"/> on the figure. False: native didn't take them. <paramref name="left"/>: something
    /// of the last ones is still on a figure the game hasn't updated since; ask again.</summary>
    internal static bool Show(FigureParts parts, out bool left)
    {
        left = false;
        var t = T;
        if (t == null) return parts.IsGame;
        lock (Gate)
        {
            if (_owner == 0) _owner = Backend.Current.OwnerCreate("kiln.visuals.preview_parts");
            // The list first: the figure never wears one that isn't there yet.
            if (parts.Draw is not null)
            {
                if (BodyPartNative.WriteCode(CharacterEditorParts.ListId, parts.Draw) != VisualsNative.Ok) return false;
                _listed = true;
            }
            uint still = 0;
            var rows = new Part[parts.Items.Length];
            for (var i = 0; i < rows.Length; i++) rows[i] = new Part { Slot = parts.Items[i].Slot, Item = parts.Items[i].Item };
            int code;
            fixed (Part* p = rows)
            {
                var figure = new Figure
                {
                    Size = (uint)sizeof(Figure), Kind = parts.IsGame ? KindNone : parts.Own.IsNone ? KindEditor : KindOwn,
                    Flags = parts.Own.IsNone ? FlagRows : 0, Entity = parts.Own.Value,
                    List = parts.Own.IsNone ? parts.Draw is null ? 0 : CharacterEditorParts.ListId : parts.Own.Value,
                    SaveSlot = parts.SaveSlot ?? Barber, Count = (uint)rows.Length, Parts = p,
                };
                code = t->Figure(_owner, &figure, &still);
            }
            if (_listed && (parts.Draw is null || code != VisualsNative.Ok))
            {
                BodyPartNative.WriteCode(CharacterEditorParts.ListId, null);
                _listed = false;
            }
            left = still != 0;
            return code == VisualsNative.Ok;
        }
    }

    /// <summary>Updates or clears one main-menu character-selection slot.</summary>
    internal static bool ShowSelectionSlot(ushort saveSlot, SelectionFigureParts? parts, out bool left)
    {
        left = false;
        var t = TSelection;
        if (t == null) return parts is null || parts.IsEmpty;
        lock (Gate)
        {
            if (_owner == 0) _owner = Backend.Current.OwnerCreate("kiln.visuals.preview_parts");
            var listId = SlotListId(saveSlot);
            // A rejected placed list must not keep the old figure or drop the other body slots.
            var hasDraw = parts?.Draw is { } draw && BodyPartNative.WriteCode(listId, draw) == VisualsNative.Ok;
            if (hasDraw) ListedSlots.Add(saveSlot);
            uint still = 0;
            var items = parts?.Items ?? [];
            var rows = new Part[items.Length];
            for (var i = 0; i < rows.Length; i++) rows[i] = new Part { Slot = items[i].Slot, Item = items[i].Item };
            int code;
            fixed (Part* p = rows)
            {
                var sf = new SelectionFigure
                {
                    Size = (uint)sizeof(SelectionFigure),
                    SaveSlot = saveSlot,
                    Flags = parts?.Flags ?? 0u,
                    List = hasDraw ? listId : 0u,
                    PresetId = parts?.PresetId ?? 0u,
                    SkinAbgr = parts?.SkinAbgr ?? 0u,
                    EyeBrowAbgr = parts?.EyeBrowAbgr ?? 0u,
                    EyeAbgr = parts?.EyeAbgr ?? 0u,
                    HairColorId = parts?.HairColorId ?? 0u,
                    BeardColorId = parts?.BeardColorId ?? 0u,
                    Count = (uint)rows.Length,
                    Parts = p,
                };
                code = t->SelectionFigure(_owner, &sf, &still);
            }
            if (ListedSlots.Contains(saveSlot) && (!hasDraw || code != VisualsNative.Ok))
            {
                BodyPartNative.WriteCode(listId, null);
                ListedSlots.Remove(saveSlot);
            }
            left = still != 0;
            return code == VisualsNative.Ok;
        }
    }

    /// <summary>Clears all main-menu character-selection slots and releases their placed-parts lists.</summary>
    internal static bool ClearSelectionSlots(out bool left)
    {
        left = false;
        var t = TSelection;
        if (t == null) return true;
        lock (Gate)
        {
            if (_owner == 0) return true;
            uint still = 0;
            var sf = new SelectionFigure { Size = (uint)sizeof(SelectionFigure), SaveSlot = SlotClearAll };
            var code = t->SelectionFigure(_owner, &sf, &still);
            foreach (var slot in ListedSlots) BodyPartNative.WriteCode(SlotListId(slot), null);
            ListedSlots.Clear();
            left = still != 0;
            return code == VisualsNative.Ok;
        }
    }
}
