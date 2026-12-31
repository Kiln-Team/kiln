// SPDX-License-Identifier: MIT
// Main-menu character-selection look display (since 0.2.0-dev.33.45).
// Reads the game's active main-menu character-selection save slots from native kiln.character_editor (get_slots),
// resolves each slot's look from sidecar + DrawnLookCache, raises CharacterLookDisplayingEvent once per change
// (display-only, never saved or sent), and pushes per-slot body shape, parts, placed parts, regions, body tints,
// and hair/beard gradient into native preview_slot + selection_figure (the shape's own bones: own_bones
// set_preview_shapes). Clears immediately on entering a world.
using System.Runtime.InteropServices;

namespace Kiln;

/// <summary>Managed snapshot of one main-menu character-selection save slot from native get_slots.</summary>
internal readonly record struct SelectionSlotInfo(ushort Slot, ushort State, Guid CharacterId, byte[] Setup44, ushort? DisplayId = null)
{
    internal ushort Key => DisplayId ?? Slot;
}

internal static class CharacterSelectionLooks
{
    private readonly record struct SlotFingerprint(
        Guid CharacterId,
        int SetupHash,
        int OverlayHash,
        DrawnBodyColors ExtraColors,
        bool HideHair,
        bool HideBeard,
        int CatalogVersion,
        bool HadEventSubs);

    private readonly record struct AppliedSlot(
        SlotFingerprint Fingerprint,
        DrawnShape Shape,
        SelectionFigureParts? Figure);

    private static readonly object Gate = new();
    private static readonly Dictionary<ushort, AppliedSlot> Applied = new();
    private static ulong _lastGen;
    private static int _lastCatalogVersion = -1;
    private static int _sidecarVersion;
    private static int _lastSidecarVersion = -1;
    private static ushort _lastCreatorSlot = ushort.MaxValue;
    private static bool _lastHadEventSubs;
    private static uint _session;
    private static bool _leaving;
    private static Guid _lastSelectedGuid;

    internal static Guid LastSelectedGuid
    {
        get { lock (Gate) return _lastSelectedGuid; }
    }

    internal static void NotifySidecarSaved() => Interlocked.Increment(ref _sidecarVersion);

    internal static void OnServiceTick(ICharacterEditorHost host, CharacterEditorMode mode)
    {
        if (host.IsDedicatedServer) return;
        // ClientWorldSession counts worlds since boot and stays positive in the menu.
        var session = host.InGame ? host.ClientWorldSession : 0u;
        if (session != 0)
        {
            if (_session != session)
            {
                // The player can pick a different character and enter a world between service ticks.
                var selected = ushort.MaxValue;
                var finalSlots = host.SelectionSlotsAvailable ? host.GetSelectionSlots(out _, out selected) : null;
                lock (Gate)
                {
                    _lastSelectedGuid = _session == 0 ? SelectedGuid(finalSlots, selected) : Guid.Empty;
                    _session = session;
                }
                ClearForWorld(host);
            }
            else if (_leaving) host.ClearSelectionFigures(out _leaving);
            DrawnLookCache.OnWorldTick(host, LastSelectedGuid);
            return;
        }

        var returnedFromWorld = false;
        lock (Gate)
        {
            if (_session != 0)
            {
                _session = 0;
                returnedFromWorld = true;
                _lastGen = 0;
                _lastCatalogVersion = -1;
            }
        }
        if (returnedFromWorld) DrawnLookCache.OnLeftWorld();

        if (_leaving) host.ClearSelectionFigures(out _leaving);
        if (!host.SelectionSlotsAvailable) return;
        var slots = host.GetSelectionSlots(out var gen, out var selectedSlot);
        if (slots is null) return;

        var creatorSlot = ushort.MaxValue;
        if (mode == CharacterEditorMode.Creation && host.ReadState(out var st) == 0 && st.Mode == CharacterEditorNative.ModeCreator)
            creatorSlot = st.Slot;

        var catalogVersion = ModLooks.Version + BodyPlaceCatalog.Version + StandInItems.Version + BoneCatalog.Version;
        var sidecarVersion = Volatile.Read(ref _sidecarVersion);
        var hasEventSubs = Events.HasSubscribers<CharacterLookDisplayingEvent>();

        lock (Gate)
        {
            if (!returnedFromWorld &&
                gen == _lastGen &&
                catalogVersion == _lastCatalogVersion &&
                sidecarVersion == _lastSidecarVersion &&
                creatorSlot == _lastCreatorSlot &&
                hasEventSubs == _lastHadEventSubs)
                return;
            _lastSelectedGuid = SelectedGuid(slots, selectedSlot);
            _lastGen = gen;
            _lastCatalogVersion = catalogVersion;
            _lastSidecarVersion = sidecarVersion;
            _lastCreatorSlot = creatorSlot;
            _lastHadEventSubs = hasEventSubs;
        }

        Reconcile(host, slots, creatorSlot, catalogVersion, hasEventSubs);
    }

    private static Guid SelectedGuid(IReadOnlyList<SelectionSlotInfo>? slots, ushort selected)
    {
        if (slots is not null && selected != ushort.MaxValue)
            foreach (var slot in slots)
                if (slot.Slot == selected && slot.State is >= 2 and <= 4) return slot.CharacterId;
        return Guid.Empty;
    }

    private static void ClearForWorld(ICharacterEditorHost host)
    {
        bool hadAny;
        lock (Gate)
        {
            hadAny = Applied.Count > 0 || _leaving;
            Applied.Clear();
            _lastGen = 0;
            _lastCreatorSlot = ushort.MaxValue;
        }
        if (!hadAny) return;
        host.ClearSelectionShapes();
        host.ClearSelectionFigures(out _leaving);
    }

    private static void Reconcile(ICharacterEditorHost host, IReadOnlyList<SelectionSlotInfo> slots, ushort creatorSlot,
        int catalogVersion, bool hasEventSubs)
    {
        var liveSlots = new HashSet<ushort>();
        var toClear = new List<ushort>();
        var work = new List<SelectionSlotInfo>();
        foreach (var s in slots)
        {
            if (s.State < 2 || s.State > 4 || s.CharacterId == Guid.Empty || s.Slot == creatorSlot) continue;
            liveSlots.Add(s.Key);
            work.Add(s);
        }

        lock (Gate)
        {
            foreach (var oldSlot in Applied.Keys)
                if (!liveSlots.Contains(oldSlot)) toClear.Add(oldSlot);
        }
        var anyLeft = false;
        foreach (var gone in toClear)
        {
            host.ShowSelectionShape(gone, DrawnShape.Game);
            host.ShowSelectionFigure(gone, null, out var left);
            lock (Gate) Applied.Remove(gone);
            anyLeft |= left;
        }

        foreach (var info in work)
        {
            var baseLook = info.Setup44.Length == CharacterLook.ComponentSize && info.Setup44.AsSpan().IndexOfAnyExcept((byte)0) >= 0
                ? CharacterLook.DecodeComponent(info.Setup44)
                : new CharacterLook();
            var (overlay, extraColors, hideHair, hideBeard, carried) = DrawnLookCache.ResolveForDisplay(info.CharacterId);
            var fp = new SlotFingerprint(
                info.CharacterId,
                baseLook.GetHashCode(),
                HashOverlay(overlay),
                extraColors, hideHair, hideBeard,
                catalogVersion,
                hasEventSubs);

            AppliedSlot prev;
            bool hadPrev;
            lock (Gate) hadPrev = Applied.TryGetValue(info.Key, out prev);
            if (hadPrev && prev.Fingerprint == fp) continue;

            var knownLook = overlay is not null && !overlay.IsEmpty ? overlay.Over(baseLook) : baseLook;
            if (hideHair) knownLook = knownLook with { Hair = default };
            if (hideBeard) knownLook = knownLook with { Beard = default };
            var displayLook = knownLook;
            if (hasEventSubs)
            {
                var ev = new CharacterLookDisplayingEvent(info.CharacterId, CharacterDisplayPlace.CharacterList, knownLook, carried);
                Events.Post(ev);
                displayLook = ev.Look;
            }

            var (shape, figure) = BuildDisplay(baseLook, overlay, extraColors, knownLook, displayLook, hideHair, hideBeard);

            if (hadPrev ? !prev.Shape.Equals(shape) : !shape.IsGame)
                host.ShowSelectionShape(info.Key, shape);

            var figChanged = hadPrev ? !Equals(prev.Figure, figure) : figure is not null;
            if (figChanged)
            {
                host.ShowSelectionFigure(info.Key, figure, out var left);
                anyLeft |= left;
            }

            lock (Gate)
                Applied[info.Key] = new AppliedSlot(fp, shape, figure);
        }

        // Only retry native cleanup while no replacement figure uses the links.
        lock (Gate) _leaving = (_leaving || anyLeft) && !Applied.Values.Any(a => a.Figure is not null);
    }

    internal static (DrawnShape Shape, SelectionFigureParts? Figure) BuildDisplay(
        CharacterLook baseLook,
        LookOverlayValue? savedOverlay,
        DrawnBodyColors extraColors,
        CharacterLook knownLook,
        CharacterLook displayLook,
        bool hideHair,
        bool hideBeard)
    {
        var shape = DrawnShape.Of(displayLook.Shape);

        // Split displayLook against baseLook so vanilla differences (e.g. from CharacterLookDisplayingEvent) AND mod
        // overlays both flow cleanly into native selection_figure.
        var (splitGame, splitLayer) = AppearanceRuntime.Split(displayLook, baseLook);
        // Preserve code-hidden regions (BodyRegions.Hide) from savedOverlay unless preset changed completely.
        if (savedOverlay?.Regions is { Count: > 0 } savedRegions &&
            displayLook.Preset == knownLook.Preset)
        {
            splitLayer.Regions = [.. savedRegions];
        }

        uint flags = 0;
        uint presetId = 0;
        if (splitGame.Preset != baseLook.Preset && CharacterCatalog.IsGamePreset(splitGame.Preset))
        {
            flags |= CharacterEditorPartsNative.SlotBasePreset;
            presetId = splitGame.Preset.Value;
        }

        var parts = new SortedDictionary<uint, uint>();

        // Hair & Beard: overlay mod style wins, else explicit difference in displayLook (e.g. from event).
        if (hideHair && displayLook.Hair.IsNone) parts[(uint)VisualSlot.Hair] = 0;
        else if (splitLayer.Hair != 0 && !StandInItems.Has(splitLayer.Hair))
            parts[(uint)VisualSlot.Hair] = splitLayer.Hair;
        else if (displayLook.Hair != baseLook.Hair && !StandInItems.Has(displayLook.Hair.Value))
            parts[(uint)VisualSlot.Hair] = displayLook.Hair.Value;

        if (hideBeard && displayLook.Beard.IsNone) parts[(uint)VisualSlot.Beard] = 0;
        else if (splitLayer.Beard != 0 && !StandInItems.Has(splitLayer.Beard))
            parts[(uint)VisualSlot.Beard] = splitLayer.Beard;
        else if (displayLook.Beard != baseLook.Beard && !StandInItems.Has(displayLook.Beard.Value))
            parts[(uint)VisualSlot.Beard] = displayLook.Beard.Value;

        // Remaining 13 humanoid body slots (BodyHead..BodyFeet): missing/stand-in items fall back quietly to game's part.
        for (var k = 0; k < VisualsNative.BodyPartSlotCount; k++)
        {
            var slot = VisualsNative.ExtraBodyPartSlots[k];
            if (!displayLook.Parts.TryGetValue(slot, out var itemRef)) continue;
            if (itemRef.Value != 0 && StandInItems.Has(itemRef.Value)) continue;
            parts[(uint)VisualSlot.BodyHead + (uint)k] = itemRef.Value;
        }

        // Skin / EyeBrows / Eyes tint overrides (keen::Color 0xAABBGGRR).
        uint skinAbgr = 0, browAbgr = 0, eyeAbgr = 0;
        if (ResolveBodyTint(displayLook.Skin, baseLook.Skin, extraColors.SkinAbgr, displayLook.Skin != knownLook.Skin, out skinAbgr))
            flags |= CharacterEditorPartsNative.SlotSkinColor;
        if (ResolveBodyTint(displayLook.EyeBrows, baseLook.EyeBrows, extraColors.EyeBrowAbgr, displayLook.EyeBrows != knownLook.EyeBrows, out browAbgr))
            flags |= CharacterEditorPartsNative.SlotEyeBrowColor;
        if (ResolveBodyTint(displayLook.Eyes, baseLook.Eyes, extraColors.EyeAbgr, displayLook.Eyes != knownLook.Eyes, out eyeAbgr))
            flags |= CharacterEditorPartsNative.SlotEyeColor;

        // Hair / Beard gradient overrides (ColorPresetId).
        uint hairColorId = 0, beardColorId = 0;
        if (ResolveGradientPreset(displayLook.HairColor, baseLook.HairColor, extraColors.HairColorId, displayLook.HairColor != knownLook.HairColor, out hairColorId))
            flags |= CharacterEditorPartsNative.SlotHairGradient;
        if (ResolveGradientPreset(displayLook.BeardColor, baseLook.BeardColor, extraColors.BeardColorId, displayLook.BeardColor != knownLook.BeardColor, out beardColorId))
            flags |= CharacterEditorPartsNative.SlotBeardGradient;

        var draw = AppearanceRuntime.PlacedDrawOf(splitLayer);
        var items = parts.Count == 0 ? [] : parts.Select(kv => (kv.Key, kv.Value)).ToArray();
        var figure = flags == 0 && items.Length == 0 && draw is null
            ? null
            : new SelectionFigureParts(flags, presetId, skinAbgr, browAbgr, eyeAbgr, hairColorId, beardColorId, items, draw);

        return (shape, figure);
    }

    private static bool ResolveBodyTint(CharacterColorRef display, CharacterColorRef baseColor, uint? extraAbgr, bool editedByEvent,
        out uint abgr)
    {
        abgr = 0;
        if (!display.IsNone && ModLooks.Color(display.Value) is { } modColor)
        {
            abgr = VisualsNative.ColorsData.Keen(modColor.Color);
            return true;
        }
        if (display != baseColor && !display.IsNone && CharacterCatalog.Color(display) is { } catColor)
        {
            abgr = VisualsNative.ColorsData.Keen(catColor.Tint);
            return true;
        }
        if (!editedByEvent && extraAbgr is { } cached)
        {
            abgr = cached;
            return true;
        }
        return false;
    }

    private static bool ResolveGradientPreset(CharacterColorRef display, CharacterColorRef baseColor, uint extraPreset, bool editedByEvent,
        out uint presetId)
    {
        presetId = 0;
        if (!display.IsNone && ModLooks.Color(display.Value) is { } modColor)
        {
            var baseRef = modColor.Kind is CharacterColorKind.Hair or CharacterColorKind.Beard
                ? ModLooks.BaseOf(modColor)
                : CharacterCatalog.Nearest(CharacterColorKind.Hair, modColor.Color)?.Id ?? CharacterColorRef.None;
            if (!baseRef.IsNone)
            {
                presetId = baseRef.Value;
                return true;
            }
        }
        if (display != baseColor && !display.IsNone && CharacterCatalog.IsGameColor(display))
        {
            presetId = display.Value;
            return true;
        }
        if (!editedByEvent && extraPreset != 0)
        {
            presetId = extraPreset;
            return true;
        }
        return false;
    }

    private static int HashOverlay(LookOverlayValue? o)
    {
        if (o is null || o.IsEmpty) return 0;
        var hc = new HashCode();
        hc.Add(o.Body);
        hc.Add(o.Preset);
        hc.Add(o.Voice);
        hc.Add(o.Hair);
        hc.Add(o.Beard);
        hc.Add(o.HairColor);
        hc.Add(o.BeardColor);
        hc.Add(o.Skin);
        hc.Add(o.EyeBrows);
        hc.Add(o.Eyes);
        hc.Add(o.ShapeOf());
        if (o.Parts is { Count: > 0 })
            foreach (var (k, v) in o.Parts.OrderBy(kv => kv.Key, StringComparer.OrdinalIgnoreCase))
            {
                hc.Add(k, StringComparer.OrdinalIgnoreCase);
                hc.Add(v);
            }
        if (o.Places is { Count: > 0 })
            foreach (var (k, v) in o.Places.OrderBy(kv => kv.Key, StringComparer.Ordinal))
            {
                hc.Add(k, StringComparer.Ordinal);
                hc.Add(v.Part);
                if (v.Colors is not null)
                    foreach (var c in v.Colors) hc.Add(c);
            }
        if (o.Regions is { Count: > 0 })
            foreach (var r in o.Regions.OrderBy(static r => r, StringComparer.Ordinal))
                hc.Add(r, StringComparer.Ordinal);
        return hc.ToHashCode();
    }

    internal static void ResetForTests()
    {
        lock (Gate)
        {
            Applied.Clear();
            _lastGen = 0;
            _lastCatalogVersion = -1;
            _sidecarVersion = 0;
            _lastSidecarVersion = -1;
            _lastCreatorSlot = ushort.MaxValue;
            _lastHadEventSubs = false;
            _session = 0;
            _leaving = false;
            _lastSelectedGuid = Guid.Empty;
        }
    }
}
