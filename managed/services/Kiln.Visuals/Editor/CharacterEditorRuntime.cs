// SPDX-License-Identifier: MIT
// Managed runtime for CharacterEditor (0.2.0-dev.33.18): wraps native kiln.character_editor v2, dispatches
// creator/barber lifecycle events on the tick and row callbacks as input arrives, manages custom RGBA image
// uploads, bridges Visuals.SetLocalPreview on body slots into layer 0, splits non-vanilla SetDraft looks via
// AppearanceRuntime.Split, and writes newly created characters' look overlays to the client CharacterSidecar.
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;

namespace Kiln;

internal interface ICharacterEditorHost
{
    bool NativeAvailable { get; }
    bool HooksAvailable { get; }
    bool NativeTabsAvailable { get; }
    bool PreviewAvailable { get; }
    bool OpenAvailable { get; }
    /// <summary>The game's preview can draw a body shape here.</summary>
    bool PreviewShapeAvailable { get; }
    /// <summary>Draws the preview's figure in this shape. False: native didn't take it.</summary>
    bool ShowPreviewShape(DrawnShape shape);
    /// <summary>The game's preview can wear mods' body parts here.</summary>
    bool PreviewPartsAvailable { get; }
    /// <summary>Puts the parts on the preview's figure. False: native didn't take them. <paramref name="left"/>: the last ones
    /// are not off yet; the call has to come again.</summary>
    bool ShowPreviewParts(FigureParts parts, out bool left);
    /// <summary>What a character of this client's world wears of mods' parts.</summary>
    WornParts PartsOf(EntityId character);
    /// <summary>Body tints and hair/beard gradient presets drawn on a character of this client's world.</summary>
    DrawnBodyColors BodyColorsOf(EntityId character) => DrawnBodyColors.None;
    /// <summary>True while any mod holds an open local <see cref="UiCharacterPreview"/>.</summary>
    bool HasLocalPreview => false;
    /// <summary>True when native main-menu character-selection slot discovery is available.</summary>
    bool SelectionSlotsAvailable => false;
    /// <summary>Reads the currently observed main-menu character-selection save slots.</summary>
    IReadOnlyList<SelectionSlotInfo>? GetSelectionSlots(out ulong generation, out ushort selectedSlot)
    {
        generation = 0;
        selectedSlot = ushort.MaxValue;
        return null;
    }
    /// <summary>Sets or clears one main-menu character-selection slot's drawn body shape.</summary>
    bool ShowSelectionShape(ushort saveSlot, DrawnShape shape) => true;
    /// <summary>Clears all main-menu character-selection slot body shapes.</summary>
    bool ClearSelectionShapes() => true;
    /// <summary>Sets or clears one main-menu character-selection slot's parts, places, tints, and gradients.</summary>
    bool ShowSelectionFigure(ushort saveSlot, SelectionFigureParts? parts, out bool left)
    {
        left = false;
        return true;
    }
    /// <summary>Clears all main-menu character-selection slot figures.</summary>
    bool ClearSelectionFigures(out bool left)
    {
        left = false;
        return true;
    }
    /// <summary>Mods' presets can be tiles of the game's own list here.</summary>
    bool PresetTilesAvailable { get; }
    /// <summary>The game's list makes room for more tiles than it was built for.</summary>
    bool PresetTilesGrow { get; }
    /// <summary>The tiles after the game's; the list replaces the last one.</summary>
    int SetPresets(ulong owner, ReadOnlySpan<PresetTile> tiles);
    /// <summary>The tile of the draft's preset (0: none), as the answer to a pick.</summary>
    int MarkPreset(ulong key, ulong pick, uint flags);
    /// <summary><see cref="SetDraft"/> as the answer to a pick: refused once the player picked again.</summary>
    int DraftPreset(ReadOnlySpan<byte> setup44, ulong pick);
    /// <summary>The mod preset a character of this game's own world has (0: none).</summary>
    uint HeldPreset(EntityId player);
    /// <summary>The shape the local player's character has in the world.</summary>
    BodyShape OwnShape { get; }
    /// <summary>The same as it is drawn: a joined client gets the bones resolved.</summary>
    DrawnShape OwnDrawnShape { get; }
    uint ClientWorldSession { get; }
    bool InGame { get; }
    bool IsDedicatedServer { get; }
    bool IsHosting { get; }
    EntityId LocalPlayer { get; }
    (CharacterKey Key, ulong Visit) IdentityOf(EntityId player);

    int ReadState(out CharacterEditorNative.StateStruct state);
    int SetTab(ulong owner, string modId, ulong tabKey, EditorTab tab);
    int RemoveTab(ulong owner, ulong tabKey);
    int SetTabOrder(ulong owner, string modId, ulong orderId, CharacterEditorShow modes, IReadOnlyList<EditorTabRef> order);
    int RemoveTabOrder(ulong owner, ulong orderId);
    IReadOnlyList<EditorTabRef> GetTabOrder();
    int SetHiddenTabs(ulong owner, ulong hideId, CharacterEditorShow modes, uint tabMask);
    int RemoveHiddenTabs(ulong owner, ulong hideId);
    IReadOnlyList<EditorTabRef> GetHiddenTabs();
    int ClearOwner(ulong owner);
    int SetPreview(ulong owner, uint layer, in CharacterEditorNative.PreviewStruct preview);
    int ClearPreview(ulong owner, uint layer);
    int SetDraft(ReadOnlySpan<byte> setup44);
    int SupplyImage(ulong owner, ulong imageKey, int width, int height, ReadOnlySpan<byte> rgba8);
    /// <summary>The same from a PNG file's bytes: native reads it and cuts it to that shape. Not on the UI thread.</summary>
    int SupplyPng(ulong owner, ulong imageKey, ReadOnlySpan<byte> png, int width, int height);
    int ReleaseImage(ulong owner, ulong imageKey);
    int PollEvents(Span<CharacterEditorNative.EventStruct> buffer, out int count);
    int Open(ulong owner, out ulong id);
    int CancelOpen(ulong owner, ulong id);
    bool IsDead(EntityId player);

    void SaveNewCharacterOverlay(Guid characterId, LookOverlayValue overlay);
    bool? ApplyBarberOverlay(EntityId player, LookOverlayValue overlay, CharacterLook finalGameLook, bool retry, long opening);
    void Log(LogLevel level, string text);
}

internal static unsafe class CharacterEditorRuntime
{
    private const int Ok = 0;
    internal const int ErrInvalidArgument = 1;
    private const int ErrUnavailable = 3;
    private const int ErrBufferTooSmall = 5;
    private const int ErrRevoked = 6;
    private const int MaxEventsPerPump = 64;
    // Only the active pump touches the buffer, its cursor and the queue. Keep the cursor across
    // posts so either thread can resume a partially dispatched buffer without polling past it.
    private static readonly CharacterEditorNative.EventStruct[] PumpBuffer = new CharacterEditorNative.EventStruct[16];
    private static int _nextEvent, _eventCount;
    // An Opened handler can subscribe to Finished while the UI is already closing the page.
    // Resolve subscribers at delivery. High-frequency row actions never enter this queue.
    private static readonly Queue<(long Screen, KilnEvent Event)> PendingEvents = new();
    [ThreadStatic] private static long? _eventScreen;
    private const ulong InternalDraftOwnerFallback = 0x4b494c4e44524146ul; // "KILNDRAF"

    internal static readonly JsonSerializerOptions OverlayJsonOptions = new()
    {
        IncludeFields = true,
        WriteIndented = false,
    };

    private sealed class LiveCharacterEditorHost : ICharacterEditorHost
    {
        public static readonly LiveCharacterEditorHost Instance = new();

        public bool NativeAvailable => CharacterEditorNative.T != null;

        public bool HooksAvailable => ReadAvailBit(CharacterEditorNative.AvailHooks);
        public bool NativeTabsAvailable => ReadAvailBit(CharacterEditorNative.AvailNativeTabs);
        public bool PreviewAvailable => ReadAvailBit(CharacterEditorNative.AvailPreview);
        public bool OpenAvailable => CharacterEditorNative.OpenTable != null && ReadAvailBit(CharacterEditorNative.AvailOpen);
        public uint ClientWorldSession => Client.Available ? Client.ClientWorldSession : 0u;
        public bool InGame => Client.InGame;
        public bool PreviewShapeAvailable => PlayerBonesNative.PreviewDrawn;
        public bool ShowPreviewShape(DrawnShape shape)
        {
            if (!PlayerBonesNative.ShowInPreview(shape.Height, shape.Bones)) return false;
            OwnBonesNative.ShowInPreview(shape.Own);
            return true;
        }

        public bool PreviewPartsAvailable => CharacterEditorPartsNative.T != null && Capabilities.Is(CharacterEditor.PreviewPartsCapability);
        public bool ShowPreviewParts(FigureParts parts, out bool left) => CharacterEditorPartsNative.Show(parts, out left);
        public WornParts PartsOf(EntityId character)
        {
            var items = VisualsRuntime.BodyItemsOn(character);
            var draw = BodyPlacesClient.DrawnOn(character.Value);
            return items.Count == 0 && draw is null ? WornParts.None : new(items, draw);
        }
        public DrawnBodyColors BodyColorsOf(EntityId character) => VisualsRuntime.BodyColorsOn(character);
        public bool HasLocalPreview => UiCharacterPreview.HasLiveLocal;
        public bool SelectionSlotsAvailable => CharacterEditorNative.SlotsTable != null;
        private ulong _cachedSlotsGen;
        private ushort _cachedSelectedSlot = ushort.MaxValue;
        private IReadOnlyList<SelectionSlotInfo> _cachedSlots = [];
        public IReadOnlyList<SelectionSlotInfo>? GetSelectionSlots(out ulong generation, out ushort selectedSlot)
        {
            generation = 0;
            selectedSlot = ushort.MaxValue;
            var t = CharacterEditorNative.SlotsTable;
            if (t == null) return null;
            ulong gen = 0;
            uint count = 0;
            ushort sel = ushort.MaxValue;
            if (t->GetSlots(&gen, &sel, null, 0, &count) != Ok) return null;
            generation = gen;
            selectedSlot = sel;
            if (gen == _cachedSlotsGen && sel == _cachedSelectedSlot && (count == 0 ? _cachedSlots.Count == 0 : _cachedSlots.Count > 0))
                return _cachedSlots;
            if (count == 0)
            {
                _cachedSlotsGen = gen;
                _cachedSelectedSlot = sel;
                _cachedSlots = [];
                return _cachedSlots;
            }
            var buf = new CharacterEditorNative.SlotStruct[CharacterEditorNative.MaxSlots];
            fixed (CharacterEditorNative.SlotStruct* p = buf)
            {
                if (t->GetSlots(&gen, &sel, p, (uint)buf.Length, &count) != Ok) return null;
            }
            generation = gen;
            selectedSlot = sel;
            var result = new SelectionSlotInfo[Math.Min(count, (uint)buf.Length)];
            fixed (CharacterEditorNative.SlotStruct* p = buf)
            {
                for (var i = 0; i < result.Length; i++)
                {
                    var s = p + i;
                    var guid = s->HasGuid != 0 ? new Guid(new ReadOnlySpan<byte>(s->CharacterGuid, 16)) : Guid.Empty;
                    var setup = new ReadOnlySpan<byte>(s->Setup, CharacterEditorNative.SetupBytes).ToArray();
                    result[i] = new SelectionSlotInfo(s->Slot, s->State, guid, setup, (ushort)s->DisplayId);
                }
            }
            _cachedSlotsGen = gen;
            _cachedSelectedSlot = sel;
            _cachedSlots = result;
            return result;
        }
        public bool ShowSelectionShape(ushort saveSlot, DrawnShape shape)
        {
            if (!PlayerBonesNative.PreviewSlotDrawn) return shape.IsGame;
            if (!PlayerBonesNative.ShowInPreviewSlot(saveSlot, shape.Height, shape.Bones)) return false;
            OwnBonesNative.ShowInPreviewSlot(saveSlot, shape.Own);
            return true;
        }
        public bool ClearSelectionShapes()
        {
            OwnBonesNative.ClearPreviewSlots();
            return PlayerBonesNative.ClearPreviewSlots();
        }
        public bool ShowSelectionFigure(ushort saveSlot, SelectionFigureParts? parts, out bool left)
        {
            left = false;
            if (CharacterEditorPartsNative.TSelection == null || !Capabilities.Is(CharacterEditor.PreviewPartsCapability))
                return parts is null || parts.IsEmpty;
            return CharacterEditorPartsNative.ShowSelectionSlot(saveSlot, parts, out left);
        }
        public bool ClearSelectionFigures(out bool left) => CharacterEditorPartsNative.ClearSelectionSlots(out left);

        public bool PresetTilesAvailable => CharacterEditorNative.OpenTable != null && ReadAvailBit(CharacterEditorNative.AvailPresets);
        public bool PresetTilesGrow => ReadAvailBit(CharacterEditorNative.AvailPresetsGrow);
        public uint HeldPreset(EntityId player) => AppearanceRuntime.HeldPreset(player);

        public int SetPresets(ulong owner, ReadOnlySpan<PresetTile> tiles)
        {
            var t = CharacterEditorNative.OpenTable;
            if (t == null) return ErrUnavailable;
            var rows = new CharacterEditorNative.PresetTileStruct[tiles.Length];
            var names = new GCHandle[tiles.Length];
            try
            {
                for (var i = 0; i < tiles.Length; i++)
                {
                    var name = Encoding.UTF8.GetBytes(tiles[i].Name);
                    names[i] = GCHandle.Alloc(name, GCHandleType.Pinned);
                    rows[i] = new()
                    {
                        Size = (uint)sizeof(CharacterEditorNative.PresetTileStruct),
                        BasePreset = tiles[i].Base,
                        Key = tiles[i].Id,
                        Flags = (tiles[i].Locked ? CharacterEditorNative.TileLocked : 0) | (tiles[i].BaseKnown ? CharacterEditorNative.TileBaseKnown : 0),
                        ImageKey = tiles[i].Image,
                        Name = new() { Ptr = (byte*)names[i].AddrOfPinnedObject(), Len = (nuint)name.Length },
                    };
                }
                fixed (CharacterEditorNative.PresetTileStruct* p = rows) return t->SetPresets(owner, p, (uint)rows.Length);
            }
            finally
            {
                foreach (var name in names)
                    if (name.IsAllocated) name.Free();
            }
        }

        public int MarkPreset(ulong key, ulong pick, uint flags)
        {
            var t = CharacterEditorNative.OpenTable;
            return t == null ? ErrUnavailable : t->MarkPreset(key, pick, flags);
        }

        public int DraftPreset(ReadOnlySpan<byte> setup44, ulong pick)
        {
            var t = CharacterEditorNative.OpenTable;
            if (t == null || setup44.Length < CharacterEditorNative.SetupBytes) return ErrUnavailable;
            fixed (byte* p = setup44) return t->DraftPreset(p, pick);
        }

        public BodyShape OwnShape
        {
            get
            {
                var player = LocalPlayer;
                if (player.IsNone) return BodyShape.Normal;
                if (IsHosting) return AppearanceRuntime.HeldShape(player);
                var told = CharacterEditorDraftNet.OwnShape ?? BodyShapeSync.ClientShapeOf(player) ?? BodyShape.Normal;
                // Own bones that didn't fit in the server's word are here as everybody's rows, by the names this game has for them.
                return told.OwnBones.Count == 0 && OwnBoneShapeSync.ClientRowsOf(player) is { Length: > 0 } rows
                    ? told with { OwnBones = OwnBoneNames.Named(rows) } : told;
            }
        }

        public DrawnShape OwnDrawnShape
        {
            get
            {
                var player = LocalPlayer;
                if (player.IsNone) return DrawnShape.Game;
                return IsHosting ? DrawnShape.Of(AppearanceRuntime.HeldShape(player))
                    : new(BodyShapeSync.ClientShapeOf(player)?.Height ?? 1f, ProportionSync.ClientRowsOf(player), OwnBoneShapeSync.ClientRowsOf(player));
            }
        }

        public bool IsDedicatedServer => Client.Available && !Client.IsClient;
        public bool IsHosting => Client.Available && Client.IsHosting;
        public EntityId LocalPlayer => Client.Available && Client.HasLocalPlayer ? Client.LocalPlayer : EntityId.None;
        public (CharacterKey Key, ulong Visit) IdentityOf(EntityId player) => LiveAppearanceHost.Instance.IdentityOf(player);

        private static bool ReadAvailBit(uint bit)
        {
            var t = CharacterEditorNative.T;
            if (t == null || t->Status == null) return false;
            CharacterEditorNative.StatusStruct st = default;
            st.Size = (uint)sizeof(CharacterEditorNative.StatusStruct);
            return t->Status(&st) == Ok && (st.Flags & bit) != 0;
        }

        public int ReadState(out CharacterEditorNative.StateStruct state)
        {
            state = default;
            state.Size = (uint)sizeof(CharacterEditorNative.StateStruct);
            var t = CharacterEditorNative.T;
            if (t == null || t->State == null) return ErrUnavailable;
            fixed (CharacterEditorNative.StateStruct* p = &state)
                return t->State(p);
        }

        // All strings and arrays survive the synchronous call, including a placement's target.
        private sealed class TabPins : IDisposable
        {
            private readonly List<GCHandle> _handles = [];

            public CharacterEditorNative.KilnStr Text(string? s)
            {
                if (string.IsNullOrEmpty(s)) return default;
                var bytes = Encoding.UTF8.GetBytes(s);
                var handle = GCHandle.Alloc(bytes, GCHandleType.Pinned);
                _handles.Add(handle);
                return new() { Ptr = (byte*)handle.AddrOfPinnedObject(), Len = (nuint)bytes.Length };
            }

            // The name is optional. Long tab ids still match on the full hash and are
            // recovered from the managed registration when reading the order.
            public CharacterEditorNative.KilnStr TabName(string id) =>
                Encoding.UTF8.GetByteCount(id) <= CharacterEditorNative.IdCap ? Text(id) : default;

            public CharacterEditorNative.TabRefStruct Reference(EditorTabRef target)
            {
                var result = new CharacterEditorNative.TabRefStruct { Size = (uint)sizeof(CharacterEditorNative.TabRefStruct) };
                if (target.GameTab is { } game)
                {
                    result.Kind = CharacterEditorNative.TabRefGame;
                    result.GameTab = (uint)game;
                }
                else
                {
                    result.Kind = CharacterEditorNative.TabRefMod;
                    result.TabId = target.NativeKey != 0 ? target.NativeKey : HashId(target.TabId!);
                    result.Owner = target.NativeOwner;
                    if (result.Owner == 0) result.ModId = Text(target.ModId);
                    result.TabName = TabName(target.TabId!);
                }
                return result;
            }

            public void Dispose()
            {
                foreach (var handle in _handles) handle.Free();
            }
        }

        public int SetTab(ulong owner, string modId, ulong tabKey, EditorTab tab)
        {
            var t = CharacterEditorNative.T;
            if (t == null || t->SetTab == null) return ErrUnavailable;
            using (var pins = new TabPins())
            {
                var rowCount = tab.Rows.Count;
                var nativeRows = rowCount > 0 ? new CharacterEditorNative.RowStruct[rowCount] : [];
                var itemArrays = rowCount > 0 ? new CharacterEditorNative.ItemStruct[rowCount][] : [];
                var itemHandles = new List<GCHandle>();

                try
                {
                    for (var i = 0; i < rowCount; i++)
                    {
                        var row = tab.Rows[i];
                        var nr = new CharacterEditorNative.RowStruct
                        {
                            Size = (uint)sizeof(CharacterEditorNative.RowStruct),
                            RowId = HashId(row.Id),
                            Label = pins.Text(row.Label),
                            Flags = row.Disabled ? CharacterEditorNative.RowFlagDisabled : 0u,
                            SelectedIndex = -1,
                            TileAspect = 1.0f,
                        };

                        switch (row)
                        {
                            case EditorLabelRow lr:
                                nr.Kind = CharacterEditorNative.RowLabel;
                                nr.ColorRgba = lr.Color?.Rgba ?? 0u;
                                if (lr.Small) nr.Flags |= CharacterEditorNative.RowFlagSmall;
                                break;
                            case EditorSwatchesRow sr:
                                nr.Kind = CharacterEditorNative.RowSwatches;
                                nr.Columns = (uint)Math.Clamp(sr.Columns, 1, 16);
                                nr.SelectedIndex = sr.SelectedIndex;
                                if (sr.Swatches.Count > 0)
                                {
                                    var items = new CharacterEditorNative.ItemStruct[sr.Swatches.Count];
                                    for (var j = 0; j < sr.Swatches.Count; j++)
                                    {
                                        items[j] = new CharacterEditorNative.ItemStruct
                                        {
                                            Size = (uint)sizeof(CharacterEditorNative.ItemStruct),
                                            ColorRgba = sr.Swatches[j].Color.Rgba,
                                            ImageKey = 0,
                                            Label = pins.Text(sr.Swatches[j].Label),
                                        };
                                    }
                                    itemArrays[i] = items;
                                    var ih = GCHandle.Alloc(items, GCHandleType.Pinned);
                                    itemHandles.Add(ih);
                                    nr.Items = (CharacterEditorNative.ItemStruct*)ih.AddrOfPinnedObject();
                                    nr.ItemCount = (uint)items.Length;
                                }
                                break;
                            case EditorTilesRow tr:
                                nr.Kind = CharacterEditorNative.RowTiles;
                                if (tr.TextTabs) nr.Flags |= CharacterEditorNative.RowFlagTextTabs;
                                nr.Columns = (uint)Math.Clamp(tr.Columns, 1, 10);  // native draws 1..10 tile columns
                                nr.TileAspect = tr.TileAspect;
                                nr.SelectedIndex = tr.SelectedIndex;
                                if (tr.Tiles.Count > 0)
                                {
                                    var items = new CharacterEditorNative.ItemStruct[tr.Tiles.Count];
                                    for (var j = 0; j < tr.Tiles.Count; j++)
                                    {
                                        items[j] = new CharacterEditorNative.ItemStruct
                                        {
                                            Size = (uint)sizeof(CharacterEditorNative.ItemStruct),
                                            ColorRgba = tr.Tiles[j].Color?.Rgba ?? 0u,
                                            ImageKey = tr.TextTabs ? 0ul : (tr.Tiles[j].Image?.ContentKey ?? 0ul),
                                            Label = pins.Text(tr.Tiles[j].Label),
                                        };
                                    }
                                    itemArrays[i] = items;
                                    var ih = GCHandle.Alloc(items, GCHandleType.Pinned);
                                    itemHandles.Add(ih);
                                    nr.Items = (CharacterEditorNative.ItemStruct*)ih.AddrOfPinnedObject();
                                    nr.ItemCount = (uint)items.Length;
                                }
                                break;
                            case EditorChoiceRow choice:
                            {
                                nr.Kind = CharacterEditorNative.RowChoice;
                                nr.SelectedIndex = choice.SelectedIndex;
                                if (choice.Small) nr.Flags |= CharacterEditorNative.RowFlagSmall;
                                var items = new CharacterEditorNative.ItemStruct[choice.Choices.Count];
                                for (var j = 0; j < items.Length; ++j)
                                {
                                    items[j].Size = (uint)sizeof(CharacterEditorNative.ItemStruct);
                                    items[j].Label = pins.Text(choice.Choices[j]);
                                }
                                itemArrays[i] = items;
                                var ih = GCHandle.Alloc(items, GCHandleType.Pinned);
                                itemHandles.Add(ih);
                                nr.Items = (CharacterEditorNative.ItemStruct*)ih.AddrOfPinnedObject();
                                nr.ItemCount = (uint)items.Length;
                                break;
                            }
                            case EditorSliderRow sl:
                                if (sl.Small) nr.Flags |= CharacterEditorNative.RowFlagSmall;
                                nr.Kind = CharacterEditorNative.RowSlider;
                                nr.MinValue = sl.Min;
                                nr.MaxValue = sl.Max;
                                nr.Step = sl.Step;
                                nr.Value = sl.Value;
                                nr.ColorRgba = sl.Color?.Rgba ?? 0u;
                                break;
                            case EditorToggleRow tg:
                                if (tg.Small) nr.Flags |= CharacterEditorNative.RowFlagSmall;
                                nr.Kind = CharacterEditorNative.RowToggle;
                                nr.Checked = tg.Checked ? 1u : 0u;
                                break;
                            case EditorButtonRow bt:
                                if (bt.Small) nr.Flags |= CharacterEditorNative.RowFlagSmall;
                                nr.Kind = CharacterEditorNative.RowButton;
                                nr.ColorRgba = bt.Color?.Rgba ?? 0u;
                                break;
                            default:
                                return ErrInvalidArgument;
                        }

                        nativeRows[i] = nr;
                    }

                    fixed (CharacterEditorNative.RowStruct* pRows = nativeRows)
                    {
                        var place = tab.Place;
                        var nt = new CharacterEditorNative.TabStruct
                        {
                            Size = CharacterEditorNative.TabOrderTable == null
                                ? (uint)CharacterEditorNative.BaseTabSize : (uint)sizeof(CharacterEditorNative.TabStruct),
                            Modes = (uint)tab.Modes,
                            TabId = tabKey,
                            Title = pins.Text(tab.Title),
                            Order = tab.Order,
                            Icon = (uint)tab.Icon,
                            Camera = (uint)tab.Camera,
                            IconImageKey = tab.IconImage?.ContentKey ?? 0ul,
                            Rows = rowCount > 0 ? pRows : null,
                            RowCount = (uint)rowCount,
                            ModId = pins.Text(modId),
                            TabName = pins.TabName(tab.Id),
                            PlaceKind = place is null ? 0u : (uint)place.Kind,
                            PlaceTarget = place?.Target is { } target ? pins.Reference(target) : default,
                        };
                        return t->SetTab(owner, &nt);
                    }
                }
                finally
                {
                    foreach (var ih in itemHandles) ih.Free();
                }
            }
        }

        public int RemoveTab(ulong owner, ulong tabKey)
        {
            var t = CharacterEditorNative.T;
            if (t == null || t->RemoveTab == null) return ErrUnavailable;
            return t->RemoveTab(owner, tabKey);
        }

        public int SetTabOrder(ulong owner, string modId, ulong orderId, CharacterEditorShow modes, IReadOnlyList<EditorTabRef> order)
        {
            var t = CharacterEditorNative.TabOrderTable;
            if (t == null) return ErrUnavailable;

            using var pins = new TabPins();
            var refs = new CharacterEditorNative.TabRefStruct[order.Count];
            for (var i = 0; i < refs.Length; ++i) refs[i] = pins.Reference(order[i]);
            fixed (CharacterEditorNative.TabRefStruct* pRefs = refs)
            {
                var native = new CharacterEditorNative.TabOrderStruct
                {
                    Size = (uint)sizeof(CharacterEditorNative.TabOrderStruct),
                    Modes = (uint)modes,
                    OrderId = orderId,
                    ModId = pins.Text(modId),
                    Tabs = pRefs,
                    TabCount = (uint)refs.Length,
                };
                return t->SetTabOrder(owner, &native);
            }
        }

        public int RemoveTabOrder(ulong owner, ulong orderId)
        {
            var t = CharacterEditorNative.TabOrderTable;
            if (t == null) return ErrUnavailable;
            return t->RemoveTabOrder(owner, orderId);
        }

        public IReadOnlyList<EditorTabRef> GetTabOrder()
        {
            var t = CharacterEditorNative.TabOrderTable;
            if (t == null) return [];
            // MODE_NONE resolves the current mode under the same lock as the order.
            // A retry uses the hard maximum so concurrent additions cannot truncate it.
            var buf = new CharacterEditorNative.TabOrderEntryStruct[32];
            uint total = 0;
            while (true)
            {
                fixed (CharacterEditorNative.TabOrderEntryStruct* p = buf)
                {
                    if (t->GetTabOrder(CharacterEditorNative.ModeNone, p, (uint)buf.Length, &total) != Ok ||
                        total == 0 || total > CharacterEditorNative.MaxOrderEntries) return [];
                    if (total <= buf.Length) break;
                }
                buf = new CharacterEditorNative.TabOrderEntryStruct[CharacterEditorNative.MaxOrderEntries];
            }
            var list = new List<EditorTabRef>((int)total);
            fixed (CharacterEditorNative.TabOrderEntryStruct* entries = buf)
            {
                for (var i = 0; i < total; ++i)
                {
                    var e = entries + i;
                    if (e->Size < sizeof(CharacterEditorNative.TabOrderEntryStruct)) return [];
                    if (e->Kind == CharacterEditorNative.TabRefGame && e->GameTab <= (uint)CharacterEditorTabIcon.Name)
                    {
                        list.Add(EditorTabRef.Game((CharacterEditorTabIcon)e->GameTab));
                        continue;
                    }
                    if (e->Kind != CharacterEditorNative.TabRefMod || e->ModIdLen > CharacterEditorNative.IdCap ||
                        e->TabNameLen > CharacterEditorNative.IdCap) return [];
                    var modId = Encoding.UTF8.GetString(e->ModId, e->ModIdLen);
                    var tabName = Encoding.UTF8.GetString(e->TabName, e->TabNameLen);
                    if (tabName.Length == 0)
                    {
                        lock (Gate)
                            if (Tabs.TryGetValue((e->Owner, e->TabId), out var entry)) tabName = entry.TabId;
                    }
                    var byOwner = modId.Length == 0;
                    if (byOwner) modId = ModContext.ModOfOwner(e->Owner)?.Id ?? $"owner-{e->Owner}";
                    if (string.IsNullOrWhiteSpace(tabName)) tabName = $"tab-{e->TabId}";
                    list.Add(EditorTabRef.FromNative(modId, tabName, e->TabId, byOwner ? e->Owner : 0));
                }
            }
            return list;
        }

        public int SetHiddenTabs(ulong owner, ulong hideId, CharacterEditorShow modes, uint tabMask)
        {
            var t = CharacterEditorNative.HiddenTabsTable;
            if (t == null) return ErrUnavailable;
            var native = new CharacterEditorNative.HiddenTabsStruct
            {
                Size = (uint)sizeof(CharacterEditorNative.HiddenTabsStruct),
                Modes = (uint)modes,
                HideId = hideId,
                TabMask = tabMask,
            };
            return t->SetHiddenTabs(owner, &native);
        }

        public int RemoveHiddenTabs(ulong owner, ulong hideId)
        {
            var t = CharacterEditorNative.HiddenTabsTable;
            if (t == null) return ErrUnavailable;
            return t->RemoveHiddenTabs(owner, hideId);
        }

        public IReadOnlyList<EditorTabRef> GetHiddenTabs()
        {
            var t = CharacterEditorNative.HiddenTabsTable;
            if (t == null) return [];
            uint mask = 0;
            if (t->GetHiddenTabs(CharacterEditorNative.ModeNone, &mask) != Ok) return [];
            mask &= CharacterEditorNative.HideableGameTabsMask;
            if (mask == 0) return [];
            return MaskToGameTabs(mask);
        }

        public int ClearOwner(ulong owner)
        {
            var t = CharacterEditorNative.T;
            if (t == null || t->ClearOwner == null) return ErrUnavailable;
            return t->ClearOwner(owner);
        }

        public int SetPreview(ulong owner, uint layer, in CharacterEditorNative.PreviewStruct preview)
        {
            var t = CharacterEditorNative.T;
            if (t == null || t->SetPreview == null) return ErrUnavailable;
            var copy = preview;
            copy.Size = (uint)sizeof(CharacterEditorNative.PreviewStruct);
            return t->SetPreview(owner, layer, &copy);
        }

        public int ClearPreview(ulong owner, uint layer)
        {
            var t = CharacterEditorNative.T;
            if (t == null || t->SetPreview == null) return ErrUnavailable;
            return t->SetPreview(owner, layer, null);
        }

        public int SetDraft(ReadOnlySpan<byte> setup44)
        {
            if (setup44.Length < CharacterEditorNative.SetupBytes) return ErrInvalidArgument;
            var t = CharacterEditorNative.T;
            if (t == null || t->SetDraft == null) return ErrUnavailable;
            fixed (byte* p = setup44)
                return t->SetDraft(p);
        }

        public int SupplyPng(ulong owner, ulong imageKey, ReadOnlySpan<byte> png, int width, int height)
        {
            var t = CharacterEditorNative.OpenTable;
            if (t == null) return ErrUnavailable;
            fixed (byte* p = png) return t->SupplyPng(owner, imageKey, p, (ulong)png.Length, (uint)width, (uint)height);
        }

        public int SupplyImage(ulong owner, ulong imageKey, int width, int height, ReadOnlySpan<byte> rgba8)
        {
            var t = CharacterEditorNative.T;
            if (t == null || t->SupplyImage == null) return ErrUnavailable;
            fixed (byte* p = rgba8)
                return t->SupplyImage(owner, imageKey, (uint)width, (uint)height, p, (uint)(width * 4));
        }

        public int ReleaseImage(ulong owner, ulong imageKey)
        {
            var t = CharacterEditorNative.T;
            if (t == null || t->ReleaseImage == null) return ErrUnavailable;
            return t->ReleaseImage(owner, imageKey);
        }

        public int PollEvents(Span<CharacterEditorNative.EventStruct> buffer, out int count)
        {
            count = 0;
            var t = CharacterEditorNative.T;
            if (t == null || t->PollEvents == null) return ErrUnavailable;
            uint n = 0;
            fixed (CharacterEditorNative.EventStruct* p = buffer)
            {
                var rc = t->PollEvents(p, (uint)buffer.Length, &n);
                count = (int)n;
                return rc;
            }
        }

        public int Open(ulong owner, out ulong id)
        {
            id = 0;
            var t = CharacterEditorNative.OpenTable;
            if (t == null) return ErrUnavailable;
            fixed (ulong* p = &id) return t->Open(owner, p);
        }

        public int CancelOpen(ulong owner, ulong id)
        {
            var t = CharacterEditorNative.OpenTable;
            return t == null ? ErrUnavailable : t->CancelOpen(owner, id);
        }

        public bool IsDead(EntityId player) => !player.IsNone && PlayerStates.Is(player, PlayerStateId.Dead);

        public void SaveNewCharacterOverlay(Guid characterId, LookOverlayValue overlay)
        {
            if (characterId == Guid.Empty || overlay.IsEmpty) return;
            try
            {
                // held by another program: its revision is not known, and a lower one would lose to every server's copy
                if (CharacterSidecar.TryLoad(characterId) is not { } existing)
                    throw new IOException("the character's file is held by another program");
                var element = JsonSerializer.SerializeToElement(overlay, OverlayJsonOptions);
                var changes = new Dictionary<string, Dictionary<string, JsonElement?>>(StringComparer.Ordinal)
                {
                    [LiveAppearanceHost.Owner] = new(StringComparer.Ordinal)
                    {
                        [LiveAppearanceHost.KeyName] = element,
                    },
                };
                CharacterSidecar.Apply(characterId, existing.Revision + 1, changes, world: null);
                CharacterSelectionLooks.NotifySidecarSaved();
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException or InvalidOperationException or JsonException)
            {
                Log(LogLevel.Warn, $"could not persist look overlay for new character {characterId}: {e.Message}");
            }
        }

        public bool? ApplyBarberOverlay(EntityId player, LookOverlayValue overlay, CharacterLook finalGameLook, bool retry, long opening) =>
            AppearanceRuntime.ApplyBarberDraft(player, overlay, finalGameLook, retry, opening);

        public void Log(LogLevel level, string text) => Backend.Current.Log(0, level, "character_editor: " + text);
    }

    private sealed class RowBinding
    {
        public Action<int>? OnSelect;
        public Action<float>? OnChange;
        public Action<bool>? OnToggle;
        public Action? OnClick;
    }

    private sealed class TabEntry
    {
        public required ulong Owner;
        public required ulong TabKey;
        public required string TabId;
        public required long Token;
        public ModContext? Mod;
        public required Dictionary<ulong, RowBinding> Rows;
        public required HashSet<ulong> ImageKeys;
    }

    private sealed class OwnerPreviewState
    {
        public CharacterLook? Look;
        public long LookSet;  // the higher, the later
        public readonly Dictionary<VisualSlot, VisualOverride> BodySlots = new();
    }

    /// <summary>The handle of a tab that was never registered (a late call): its Dispose matches no tab.</summary>
    private static IDisposable InertTab() => new TabRegistration(0, 0, 0);

    private sealed class TabRegistration(ulong owner, ulong tabKey, long token) : IDisposable
    {
        private int _disposed;

        public void Dispose()
        {
            if (Interlocked.Exchange(ref _disposed, 1) != 0) return;
            RemoveTabIfToken(owner, tabKey, token);
        }
    }

    private sealed class TabOrderRegistration(ulong owner, ulong orderId) : IDisposable
    {
        private int _disposed;

        public void Dispose()
        {
            if (Interlocked.Exchange(ref _disposed, 1) != 0) return;
            if (_host.NativeAvailable) _host.RemoveTabOrder(owner, orderId);
        }
    }

    // Also CharacterEditorOpening's: a request's id and its events are matched under this one lock.
    internal static readonly object Gate = new();
    private static ICharacterEditorHost _host = LiveCharacterEditorHost.Instance;
    private static bool _started;
    private static int _startGeneration = -1;
    private static bool _uiTickHooked;
    private static IDisposable? _serviceTickSub;
    private static int _pumping;
    private static long _nextToken = 1;
    private static ulong _draftOverlayOwner;

    private static readonly Dictionary<(ulong Owner, ulong TabKey), TabEntry> Tabs = new();
    private static readonly Dictionary<ulong, HashSet<ulong>> OwnerUploadedImages = new();
    private static readonly Dictionary<ulong, OwnerPreviewState> EditorPreviews = new();
    // The body's part slots mods show on their own (Item 0: hidden), the last one set at the end. Local: Visuals.SetLocalPreview's in
    // the creator, where no character wears them; they lie under CharacterEditor.SetPreview's.
    private static readonly List<(ulong Owner, VisualSlot Slot, uint Item, bool Local)> PreviewedParts = [];
    private static readonly Dictionary<ulong, Dictionary<VisualSlot, VisualOverride>> VisualsLocalPreviews = new();
    // World session each owner's layer-0 copy was last set in (Visuals drops its local previews on a session change).
    private static readonly Dictionary<ulong, uint> VisualsLocalPreviewSessions = new();
    private static readonly HashSet<ModContext> WatchedMods = new(ReferenceEqualityComparer.Instance);

    private static volatile CharacterEditorMode _cachedMode;
    private static CharacterKey _cachedCharacter;
    private static string _cachedName = "";
    private static CharacterLook? _cachedLook;
    private static long _screen;  // changes at either edge, including an opening after a missed close
    private static CharacterLook? _openedLook;  // the game's fields when the editor that is open was opened
    // FINISHED for one creator can still be queued when the next character reads or edits its draft.
    private sealed record Draft(LookOverlayValue Overlay, CharacterLook Game);
    private readonly record struct DraftKey(uint Mode, Guid Character, ushort Slot, uint Session = 0,
        EntityId Player = default, bool Hosting = false, (CharacterKey Key, ulong Visit) Occupant = default)
    {
        // The barber has no creator guid. A hosted player id can be reused within a world.
        internal static DraftKey Barber
        {
            get
            {
                var player = _host.LocalPlayer;
                var hosting = _host.IsHosting;
                var now = new DraftKey(CharacterEditorNative.ModeBarber, Guid.Empty, 0, _host.ClientWorldSession, player,
                    hosting, hosting && !player.IsNone ? _host.IdentityOf(player) : default);
                if (!now.Occupant.Key.IsNone && now.Occupant.Visit != 0)
                    MoveDrafts(now with { Occupant = (CharacterKey.None, now.Occupant.Visit) }, now);
                return now;
            }
        }

        // Native state keeps the identity from OPENED until close. A creator is its guid and its slot; FINISHED can
        // supply the guid later.
        internal static DraftKey For(uint mode, Guid character, ushort slot) =>
            mode == CharacterEditorNative.ModeBarber ? Barber : new(mode, character, slot);

        internal static DraftKey For(in CharacterEditorNative.StateStruct st) =>
            For(st.Mode, st.Mode == CharacterEditorNative.ModeCreator ? ReadCharacterKey(in st).Id : Guid.Empty, st.Slot);
    }
    private static readonly Dictionary<DraftKey, Draft> Staged = [];
    private static DraftKey _openedDraft;
    private static long _barberOpening;
    internal static long BarberOpening => Volatile.Read(ref _barberOpening);
    private static (DraftKey Owner, Draft Draft, long Opening)? _pendingBarberDraft;
    // Set with every draft. False: neither a staged nor a finished one, so the ticks need no lock to know.
    private static volatile bool _drafts;

    // The player's character can become known while the barber is open (the world's saved
    // data is read, the id comes). What was staged in this visit before that stays theirs.
    private static void MoveDrafts(DraftKey unknown, DraftKey known)
    {
        lock (Gate)
        {
            if (Staged.Remove(unknown, out var draft)) Staged.TryAdd(known, draft);
            if (_openedDraft == unknown) _openedDraft = known;
            if (_pendingBarberDraft is { } finish && finish.Owner == unknown) _pendingBarberDraft = finish with { Owner = known };
        }
    }

    // Test seams (matched to VisualsRuntime).
    internal static Func<ulong>? CallerOwnerOverride;
    internal static Func<string>? CallerModIdOverride;
    internal static ICharacterEditorHost Host => _host;

    internal static void ResetForTests(ICharacterEditorHost? host = null)
    {
        lock (Gate)
        {
            _serviceTickSub?.Dispose();
            _serviceTickSub = null;
            if (_uiTickHooked)
            {
                try { Ui.Screens.UiTick -= OnUiTick; }
                catch { /* best effort in tests */ }
                _uiTickHooked = false;
            }
            _host = host ?? LiveCharacterEditorHost.Instance;
            _started = false;
            _startGeneration = -1;
            _draftOverlayOwner = 0;
            Tabs.Clear();
            OwnerUploadedImages.Clear();
            EditorPreviews.Clear();
            PreviewedParts.Clear();
            VisualsLocalPreviews.Clear();
            VisualsLocalPreviewSessions.Clear();
            WatchedMods.Clear();
            _cachedMode = CharacterEditorMode.None;
            _cachedCharacter = CharacterKey.None;
            _cachedName = "";
            _cachedLook = null;
            _openedLook = null;
            Staged.Clear();
            _drafts = false;
            _openedDraft = default;
            _pendingBarberDraft = null;
            CallerOwnerOverride = null;
            CharacterEditorOpening.ResetForTests();
            CallerModIdOverride = null;
            CharacterEditorShape.ResetForTests();
            CharacterEditorParts.ResetForTests();
            CharacterEditorPresets.ResetForTests();
            CharacterSelectionLooks.ResetForTests();
            CharacterEditorNative.ResetCache();
        }
        PendingEvents.Clear();
        _nextEvent = _eventCount = 0;
    }

    internal static void EnsureStarted()
    {
        var gen = ServiceTick.Generation;
        lock (Gate)
        {
            if (_started && _startGeneration == gen) return;
            _started = true;
            _startGeneration = gen;
        }

        if (!ReferenceEquals(_host, LiveCharacterEditorHost.Instance)) return;

        var outer = ModContext.CurrentMod;
        ModContext.CurrentMod = null;
        try
        {
            if (!_uiTickHooked)
            {
                try
                {
                    Ui.Screens.UiTick += OnUiTick;
                    _uiTickHooked = true;
                }
                catch (Exception e) when (e is KilnUnavailableException or InvalidOperationException)
                {
                    // Ui.Screens may not be available in headless/test runs; ServiceTick fallback still covers in-game.
                }
            }
            _serviceTickSub?.Dispose();
            _serviceTickSub = ServiceTick.Add("kiln character editor", OnServiceTick);
        }
        catch (Exception e)
        {
            _host.Log(LogLevel.Warn, $"startup hookup failed: {e.Message}");
        }
        finally
        {
            ModContext.CurrentMod = outer;
        }
    }

    private static void OnUiTick(GameScreen screen) => OnUiFrame(screen.Hud);

    internal static void OnUiFrame(HudScreen hud)
    {
        // UI frames run on the game's UI thread (off the server tick thread while hosting and outside HostRuntime's
        // drive lock): keep row callbacks, previews and drafts immediate, and deliver public events on ServiceTick.
        Pump(deferEvents: true);
        var mode = _cachedMode;
        if (mode != CharacterEditorMode.None && _drafts && Volatile.Read(ref _draftStandIns) != StandInItems.Version)
            RefreshDraftStyles();
        CharacterEditorPresets.OnUiFrame(mode);
        CharacterEditorShape.OnUiFrame(hud, mode);
        CharacterEditorParts.OnUiFrame(hud, mode);
    }

    /// <summary>The shape the open editor's preview is asked to show: a mod's look in the preview (the one set last), else what
    /// the staged draft names. Null: neither.</summary>
    internal static BodyShape? PreviewedShape()
    {
        lock (Gate)
        {
            if (_host.ReadState(out var st) != Ok || st.Mode == CharacterEditorNative.ModeNone) return null;
            var key = DraftKey.For(in st);
            // a preset's look, say, has no size of its own: the draft's or the character's stays
            if (key == _openedDraft && EditorPreviews.Values.Where(p => p.Look is not null).MaxBy(p => p.LookSet)
                is { Look: { ShapeNamed: true } look }) return look.Shape;
            return Staged.TryGetValue(key, out var draft) && draft.Overlay.Shape is not null ? draft.Overlay.ShapeOf() : null;
        }
    }

    // A queued notification can outlive its page. Check both the managed opening and native
    // identity, since the game can switch pages before we poll the corresponding close.
    internal static bool EventPageGone => _eventScreen is { } screen && !SameEditor(screen);

    internal static bool SameEditor(long? screen = null)
    {
        lock (Gate) return (screen is null || screen == _screen) && _host.ReadState(out var st) == Ok &&
            st.Mode != CharacterEditorNative.ModeNone && DraftKey.For(in st) == _openedDraft;
    }

    /// <summary>What the player can change in the game's own controls and a mod's parts depend on, with the creator's slot.</summary>
    internal static (uint Preset, uint Hair, uint Beard, ushort Slot) PickedNow()
    {
        if (_host.ReadState(out var st) != Ok || st.Mode == CharacterEditorNative.ModeNone) return default;
        var game = DecodeSetup(st.DraftSetup);
        return (game.Preset.Value, game.Hair.Value, game.Beard.Value, st.Slot);
    }

    /// <summary>The mod preset the open page's draft is (0: one of the game's), where the character has <paramref name="held"/>,
    /// and whether a barber's draft has something the game's own fields don't show.</summary>
    internal static (uint Preset, bool More) ChosenPreset(uint held)
    {
        lock (Gate)
        {
            if (_openedLook is not { } opened || _host.ReadState(out var st) != Ok || st.Mode == CharacterEditorNative.ModeNone) return default;
            var key = DraftKey.For(in st);
            if (key != _openedDraft) return default;
            var game = DecodeSetup(st.DraftSetup);
            var staged = ResolveEffectiveOverlay(Staged.GetValueOrDefault(key), game);
            var preset = staged is { Preset: not 0 } ? staged.Preset : staged is { GamePreset: true } || game.Preset != opened.Preset ? 0 : held;
            return (preset, st.Mode == CharacterEditorNative.ModeBarber && staged is not null);
        }
    }

    // The player picked a tile of the first tab while mods' tiles stand there. The game has applied the tile's own preset
    // already (a mod's tile is its base's for the game), so this lays the rest of the mod's preset over it as a draft.
    private static void OnPresetPicked(in CharacterEditorNative.EventStruct ev)
    {
        var barber = ev.Mode == CharacterEditorNative.ModeBarber;
        var held = barber ? CharacterEditorPresets.Held(_host) : 0;  // before the lock: it takes the look layer's
        var picked = new CharacterPresetRef((uint)ev.TabId);
        CharacterEditorPresets.Picked(ev.TabId, ev.RowId);
        bool staged;
        lock (Gate)
        {
            if (_host.ReadState(out var st) != Ok || st.Mode != ev.Mode) return;
            var key = DraftKey.For(in st);
            if (key != _openedDraft) return;
            var game = DecodeEventSetup(in ev);
            var overlay = new LookOverlayValue();
            if (ModLooks.Preset(picked.Value) is not null && AppearanceRuntime.Split(game.WithPreset(picked), game) is var (split, layer) &&
                CharacterCatalog.IsGamePreset(split.Preset))
            {
                var setup44 = new Span<byte>(st.DraftSetup, CharacterEditorNative.SetupBytes);
                split.EncodeComponent(setup44);
                if (_host.DraftPreset(setup44, ev.RowId) != Ok) return;  // the player picked again: that pick's event follows
                (game, overlay) = (split, layer);
            }
            else overlay.GamePreset = held != 0;  // the game's choice of a preset can be the very base the character's bytes have
            // as with the game's tiles: another preset keeps the size
            if (Staged.GetValueOrDefault(key)?.Overlay is { } was) (overlay.Shape, overlay.NormalShape) = (was.Shape, was.NormalShape);
            staged = !overlay.IsEmpty;
            if (staged) (Staged[key], _drafts) = (new Draft(overlay, game), true);
            else Staged.Remove(key);
            _cachedLook = overlay.Over(game);
            SyncDraftOverlayPreview(overlay);
        }
        DraftChanged(barber, staged);
    }

    // The barber's Reset: the draft is what the page opened with, for the mods' part of it too.
    private static void OnReset(in CharacterEditorNative.EventStruct ev)
    {
        var game = DecodeEventSetup(in ev);
        CharacterEditorPresets.Picked(0, ev.RowId);
        lock (Gate)
        {
            Staged.Remove(_openedDraft);
            _cachedLook = game;
            SyncDraftOverlayPreview(null);
        }
        DraftChanged(ev.Mode == CharacterEditorNative.ModeBarber, staged: false);
        // Use the snapshot from Reset even if another pick is already queued. A handler's new draft must survive.
        var restored = DraftLook(ev.Mode, game, null, _host.OwnShape);
        PendingEvents.Enqueue((_screen, new CharacterEditorDraftResetEvent(ToMode(ev.Mode), restored)));
    }

    private static void DraftChanged(bool barber, bool staged)
    {
        CharacterEditorPresets.Mark(_host);
        CharacterEditorShape.Refresh();
        CharacterEditorParts.Refresh();
        if (barber && !_host.IsHosting) CharacterEditorDraftNet.Staged(BarberOpening, staged);
    }

    /// <summary>The look the open editor's figure shows, for its parts: a mod's in the preview (the one set last), else the
    /// staged draft as it would be applied now; over either the parts mods show slot by slot. Null: no editor is open, or its
    /// opening is not known yet.</summary>
    internal static EditedLook? Edited()
    {
        CharacterLook? previewed;
        CharacterLook game, opened;
        LookOverlayValue? layer;
        bool hair, beard;
        ushort? slot;
        (ulong Owner, VisualSlot Slot, uint Item, bool Local)[] parts;
        lock (Gate)
        {
            if (_openedLook is not { } first || _host.ReadState(out var st) != Ok || st.Mode == CharacterEditorNative.ModeNone) return null;
            opened = first;
            game = DecodeSetup(st.DraftSetup);
            slot = st.Mode == CharacterEditorNative.ModeCreator ? st.Slot : null;
            var key = DraftKey.For(in st);
            // Native may already be on another character while the UI still holds the last OPENED.
            if (key != _openedDraft) return null;
            layer = ResolveEffectiveOverlay(Staged.GetValueOrDefault(key), game);
            previewed = EditorPreviews.Values.Where(p => p.Look is not null).MaxBy(p => p.LookSet)?.Look;
            hair = Shows(VisualSlot.Hair);
            beard = Shows(VisualSlot.Beard);
            parts = [.. PreviewedParts.Where(p => !p.Local || previewed is null).OrderBy(p => !p.Local)];
        }
        if (previewed is not null) (game, layer) = AppearanceRuntime.Split(previewed, game);
        // In the figure's own copy of the look, so everything about a part of the draft holds for these too.
        if (parts.Length != 0) (layer ??= new()).Parts ??= new(StringComparer.OrdinalIgnoreCase);
        foreach (var p in parts) layer!.Parts![VisualsNative.ExtraBodyPartSlots[p.Slot - VisualSlot.BodyHead].ToString()] = p.Item;
        return new(slot, layer is { IsEmpty: false } ? layer : null, game, opened, hair, beard);

        // a style a mod shows on its own (SetPreview(VisualOverride)) is in the game's setup already
        static bool Shows(VisualSlot style) => EditorPreviews.Values.Any(p =>
            p.BodySlots.TryGetValue(style, out var entry) && (entry.Hidden || entry.Item is not null));
    }

    // Visuals can run before the editor service. Decide a finished hosted draft as a
    // whole before the appearance pump treats its game bytes as a separate barber pick.
    internal static bool BeforeAppearance(EntityId player = default)
    {
        if (!_drafts) return true;
        lock (Gate)
            if (_pendingBarberDraft is null && Staged.Count == 0)
            {
                _drafts = false;
                return true;
            }
        if (!_host.IsHosting || (!player.IsNone && player != _host.LocalPlayer)) return true;
        return DispatchBarberDraft(retry: !player.IsNone);
    }

    internal static void OnServiceTick(in TickInfo _)
    {
        DispatchBarberDraft(retry: false);
        CharacterEditorPresets.AskRules(_cachedMode);
        CharacterSelectionLooks.OnServiceTick(_host, _cachedMode);
    }

    // The game sends Apply before native queues FINISHED (three frames without
    // the page). Until then the staged draft still owns its vanilla update.
    internal static CharacterLook? StagedBarberGame(EntityId player)
    {
        if (!_drafts) return null;
        lock (Gate)
        {
            if ((Staged.Count == 0 && _pendingBarberDraft is null) || !_host.IsHosting || player != _host.LocalPlayer) return null;
            var owner = DraftKey.Barber;
            if (_pendingBarberDraft is { } finish && finish.Owner == owner && finish.Draft.Overlay.OneDecision)
                return finish.Draft.Game;
            if (!Staged.TryGetValue(owner, out var draft) || !draft.Overlay.OneDecision ||
                _host.ReadState(out var state) != Ok || state.Mode != CharacterEditorNative.ModeBarber) return null;
            var game = DecodeSetup(state.DraftSetup);
            // A later vanilla preset or style discards the staged one, as at finish.
            return ResolveEffectiveOverlay(draft, game) is { OneDecision: true } ? game : null;
        }
    }

    private static bool DispatchBarberDraft(bool retry)
    {
        Pump();
        if (!_drafts) return true;
        (DraftKey Owner, Draft Draft, long Opening)? pending;
        DraftKey player = default;
        lock (Gate)
        {
            if (_pendingBarberDraft is not null && _host.IsHosting) player = DraftKey.Barber;   // before the draft is taken: it can move
            pending = _pendingBarberDraft;
            _pendingBarberDraft = null;
        }
        if (pending is { } item && _host.IsHosting && !item.Owner.Player.IsNone && item.Owner == player)
        {
            try
            {
                if (_host.ApplyBarberOverlay(item.Owner.Player, item.Draft.Overlay, item.Draft.Game, retry, item.Opening) is null)
                {
                    // No decision yet. Keep this finish with its owner until the layer
                    // can be read. A newer finish or a different occupant takes priority.
                    lock (Gate)
                    {
                        _pendingBarberDraft ??= item;
                        _drafts = true;
                    }
                    return false;
                }
            }
            catch (Exception e) when (e is KilnUnavailableException or InvalidOperationException)
            {
                _host.Log(LogLevel.Warn, $"could not apply barber look overlay on host: {e.Message}");
            }
        }
        return true;
    }

    // ---- Availability & live state ----

    internal static bool IsAvailable()
    {
        EnsureStarted();
        return !_host.IsDedicatedServer && _host.NativeAvailable && _host.HooksAvailable;
    }

    internal static bool IsNativeTabsAvailable()
    {
        EnsureStarted();
        return !_host.IsDedicatedServer && _host.NativeAvailable && _host.NativeTabsAvailable;
    }

    internal static bool IsPreviewAvailable()
    {
        EnsureStarted();
        return !_host.IsDedicatedServer && _host.NativeAvailable && _host.PreviewAvailable;
    }

    internal static bool IsPreviewShapeAvailable()
    {
        EnsureStarted();
        return !_host.IsDedicatedServer && _host.PreviewShapeAvailable;
    }

    internal static bool IsPreviewPartsAvailable()
    {
        EnsureStarted();
        return !_host.IsDedicatedServer && _host.PreviewPartsAvailable;
    }

    internal static bool IsPresetTilesAvailable()
    {
        EnsureStarted();
        return CharacterEditorPresets.Available(_host);
    }

    internal static bool IsOpen() => CurrentMode() != CharacterEditorMode.None;

    internal static CharacterEditorMode CurrentMode()
    {
        EnsureStarted();
        if (_host.IsDedicatedServer || !_host.NativeAvailable || EventPageGone) return CharacterEditorMode.None;
        if (_host.ReadState(out var st) == Ok)
            return ToMode(st.Mode);
        lock (Gate) return _cachedMode;
    }

    internal static CharacterKey CurrentCharacter()
    {
        EnsureStarted();
        if (_host.IsDedicatedServer || !_host.NativeAvailable || EventPageGone) return CharacterKey.None;
        if (_host.ReadState(out var st) == Ok)
            return st.Mode == CharacterEditorNative.ModeCreator ? ReadCharacterKey(in st) : CharacterKey.None;
        lock (Gate) return _cachedCharacter;
    }

    internal static string CurrentName()
    {
        EnsureStarted();
        if (_host.IsDedicatedServer || !_host.NativeAvailable || EventPageGone) return "";
        if (_host.ReadState(out var st) == Ok)
            return st.Mode == CharacterEditorNative.ModeCreator ? ReadFixedString(st.Name, st.NameLen) : "";
        lock (Gate) return _cachedName;
    }

    internal static CharacterLook? CurrentLook()
    {
        EnsureStarted();
        if (_host.IsDedicatedServer || !_host.NativeAvailable || EventPageGone) return null;
        var own = _host.OwnShape;  // before the lock: it takes the look layer's
        lock (Gate)
        {
            if (_host.ReadState(out var st) != Ok) return _cachedLook;
            if (st.Mode == CharacterEditorNative.ModeNone) return null;
            var game = DecodeSetup(st.DraftSetup);
            var key = DraftKey.For(in st);
            Staged.TryGetValue(key, out var draft);
            var eff = ResolveEffectiveOverlay(draft, game);
            // Once a new preset has been observed the old parts are gone, even
            // if the player subsequently picks the original vanilla base again.
            if (draft is not null && draft.Game.Preset != game.Preset)
            {
                if (eff is null) Staged.Remove(key);
                else Staged[key] = new Draft(eff, game);
            }
            return DraftLook(st.Mode, game, eff, own);
        }
    }

    private static CharacterLook DraftLook(uint mode, CharacterLook game, LookOverlayValue? eff, BodyShape own)
    {
        var look = eff is not null ? eff.Over(game) : game;
        if (mode != CharacterEditorNative.ModeBarber) return look;
        // The size the character has: a slider starts there. A draft made from this look names it only when a mod sets one.
        if (eff?.Shape is null && !own.IsNormal)
            look = look with { Shape = own, ShapeNamed = false };
        if (!_host.IsHosting) return look;
        // A picker can copy CurrentLook to change a colour or proportions.
        // Keep the player's styles distinct from ones the mod supplied.
        return look with
        {
            BarberHair = eff is { Hair: not 0 } ? eff.BarberHair : !CharacterCatalog.IsGameStyle(game.Hair),
            BarberBeard = eff is { Beard: not 0 } ? eff.BarberBeard : !CharacterCatalog.IsGameStyle(game.Beard),
        };
    }

    // ---- Native tabs ----

    internal static IDisposable SetTab(EditorTab tab, Assembly callerAssembly)
    {
        const string api = "CharacterEditor.SetTab";
        if (!ModContext.TryCallerOrRetired(api, out _)) return InertTab();
        ArgumentNullException.ThrowIfNull(tab);
        RequireClientSide(api);
        EnsureStarted();
        var owner = RequireOwner(api, callerAssembly, out var mod);
        ValidateTab(tab, api);

        if (!_host.NativeAvailable || !_host.NativeTabsAvailable)
            throw ServiceCaps.Unavailable(CharacterEditor.NativeTabsCapability, "kiln.character_editor native tabs are unavailable");
        if (Unloaded(api, mod) || !WatchMod(mod)) return InertTab();

        var tabKey = HashId(tab.Id);
        var rows = new Dictionary<ulong, RowBinding>(tab.Rows.Count);
        var neededImages = new Dictionary<ulong, EditorImage>();

        if (tab.IconImage is { } iconImg)
            neededImages[iconImg.ContentKey] = iconImg;

        foreach (var row in tab.Rows)
        {
            var rowKey = HashId(row.Id);
            var binding = new RowBinding();
            switch (row)
            {
                case EditorSwatchesRow sr:
                    binding.OnSelect = sr.OnSelect;
                    break;
                case EditorTilesRow tr:
                    binding.OnSelect = tr.OnSelect;
                    if (tr.TextTabs) break;
                    foreach (var tile in tr.Tiles)
                    {
                        if (tile.Image is { } tileImg)
                            neededImages[tileImg.ContentKey] = tileImg;
                    }
                    break;
                case EditorChoiceRow choice:
                    binding.OnSelect = choice.OnSelect;
                    break;
                case EditorSliderRow sl:
                    binding.OnChange = sl.OnChange;
                    break;
                case EditorToggleRow tg:
                    binding.OnToggle = tg.OnToggle;
                    break;
                case EditorButtonRow bt:
                    binding.OnClick = bt.OnClick;
                    break;
            }
            rows[rowKey] = binding;
        }

        // Hand any new RGBA images for this owner to native before registering the tab. Native keeps the pixels and
        // uploads them once its image pool exists (made for the first image), so this never waits for the pool.
        if (neededImages.Count > 0)
        {
            foreach (var (imgKey, img) in neededImages)
            {
                bool alreadyUploaded;
                lock (Gate)
                    alreadyUploaded = OwnerUploadedImages.TryGetValue(owner, out var set) && set.Contains(imgKey);
                if (!alreadyUploaded)
                {
                    var irc = _host.SupplyImage(owner, imgKey, img.Width, img.Height, img.Rgba8.Span);
                    if (irc == ErrRevoked)
                        throw new InvalidOperationException("the mod is unloading");
                    if (irc == Ok)
                    {
                        lock (Gate)
                        {
                            if (!OwnerUploadedImages.TryGetValue(owner, out var set))
                                OwnerUploadedImages[owner] = set = [];
                            set.Add(imgKey);
                        }
                    }
                }
            }
        }

        var modId = ResolveModId(owner, mod);
        var rc = _host.SetTab(owner, modId, tabKey, tab);
        CheckNativeResult(rc, CharacterEditor.NativeTabsCapability, api);

        long token;
        List<ulong>? unusedImages;
        lock (Gate)
        {
            // the mod went while the tab was made (its own thread): keep none of it; native takes back its owner's tab
            if (mod is { Gone: true }) return InertTab();
            token = Interlocked.Increment(ref _nextToken);
            Tabs[(owner, tabKey)] = new TabEntry
            {
                Owner = owner,
                TabKey = tabKey,
                TabId = tab.Id,
                Token = token,
                Mod = mod,
                Rows = rows,
                ImageKeys = [.. neededImages.Keys],
            };
            unusedImages = CollectUnusedOwnerImagesLocked(owner);
        }

        ReleaseImages(owner, unusedImages);
        return new TabRegistration(owner, tabKey, token);
    }

    internal static void RemoveTab(string tabId, Assembly callerAssembly)
    {
        const string api = "CharacterEditor.RemoveTab";
        if (!ModContext.TryCallerOrRetired(api, out _)) return;
        if (string.IsNullOrWhiteSpace(tabId))
            throw new ArgumentException($"{api}: tabId must not be empty", nameof(tabId));
        RequireClientSide(api);
        EnsureStarted();
        var owner = RequireOwner(api, callerAssembly, out var mod);
        if (Unloaded(api, mod) || !WatchMod(mod)) return;

        var tabKey = HashId(tabId);
        List<ulong>? unusedImages;
        lock (Gate)
        {
            Tabs.Remove((owner, tabKey));
            unusedImages = CollectUnusedOwnerImagesLocked(owner);
        }
        if (_host.NativeAvailable)
            _host.RemoveTab(owner, tabKey);
        ReleaseImages(owner, unusedImages);
    }

    private static void RemoveTabIfToken(ulong owner, ulong tabKey, long token)
    {
        List<ulong>? unusedImages = null;
        var removed = false;
        lock (Gate)
        {
            if (Tabs.TryGetValue((owner, tabKey), out var entry) && entry.Token == token)
            {
                Tabs.Remove((owner, tabKey));
                unusedImages = CollectUnusedOwnerImagesLocked(owner);
                removed = true;
            }
        }
        if (removed && _host.NativeAvailable)
            _host.RemoveTab(owner, tabKey);
        ReleaseImages(owner, unusedImages);
    }

    internal static void ClearTabs(Assembly callerAssembly)
    {
        const string api = "CharacterEditor.ClearTabs";
        if (!ModContext.TryCallerOrRetired(api, out _)) return;
        RequireClientSide(api);
        EnsureStarted();
        var owner = RequireOwner(api, callerAssembly, out var mod);
        if (Unloaded(api, mod) || !WatchMod(mod)) return;

        List<ulong> removedTabs = [];
        List<ulong>? unusedImages;
        lock (Gate)
        {
            foreach (var key in Tabs.Keys.ToArray())
            {
                if (key.Owner == owner)
                {
                    Tabs.Remove(key);
                    removedTabs.Add(key.TabKey);
                }
            }
            unusedImages = CollectUnusedOwnerImagesLocked(owner);
        }
        if (_host.NativeAvailable)
        {
            foreach (var tabKey in removedTabs)
                _host.RemoveTab(owner, tabKey);
        }
        ReleaseImages(owner, unusedImages);
    }

    internal static IDisposable SetTabOrder(IReadOnlyList<EditorTabRef> order, CharacterEditorShow modes, Assembly callerAssembly)
    {
        const string api = "CharacterEditor.SetTabOrder";
        if (!ModContext.TryCallerOrRetired(api, out _)) return InertTab();
        ArgumentNullException.ThrowIfNull(order);
        if (modes == 0 || (modes & ~CharacterEditorShow.Both) != 0)
            throw new ArgumentException($"{api}: modes must be Creation, Barber or Both", nameof(modes));
        if ((uint)order.Count > CharacterEditorNative.MaxOrderEntries)
            throw new ArgumentException($"{api}: a list can contain up to {CharacterEditorNative.MaxOrderEntries} tabs", nameof(order));
        var copy = new EditorTabRef[order.Count];
        for (var i = 0; i < copy.Length; ++i)
            copy[i] = order[i] ?? throw new ArgumentException($"{api}: order must not contain null entries", nameof(order));

        RequireClientSide(api);
        EnsureStarted();
        var owner = RequireOwner(api, callerAssembly, out var mod);
        if (!_host.NativeAvailable || !_host.NativeTabsAvailable)
            throw ServiceCaps.Unavailable(CharacterEditor.NativeTabsCapability, "kiln.character_editor native tabs are unavailable");

        if (Unloaded(api, mod) || !WatchMod(mod)) return InertTab();
        var orderId = (ulong)Interlocked.Increment(ref _nextToken);
        var modId = ResolveModId(owner, mod);
        var rc = _host.SetTabOrder(owner, modId, orderId, modes, copy);
        CheckNativeResult(rc, CharacterEditor.NativeTabsCapability, api);

        return new TabOrderRegistration(owner, orderId);
    }

    internal static void ClearTabOrder(Assembly callerAssembly)
    {
        const string api = "CharacterEditor.ClearTabOrder";
        if (!ModContext.TryCallerOrRetired(api, out _)) return;
        RequireClientSide(api);
        EnsureStarted();
        var owner = RequireOwner(api, callerAssembly, out var mod);
        if (Unloaded(api, mod)) return;
        if (_host.NativeAvailable) _host.RemoveTabOrder(owner, 0);
    }

    internal static IReadOnlyList<EditorTabRef> GetTabOrder()
    {
        EnsureStarted();
        if (_host.IsDedicatedServer || !_host.NativeAvailable || !_host.NativeTabsAvailable || EventPageGone) return [];
        return _host.GetTabOrder();
    }

    internal static EditorTabHideResult HideTabs(IReadOnlyList<EditorTabRef> tabs, CharacterEditorShow modes, Assembly callerAssembly)
    {
        const string api = "CharacterEditor.HideTabs";
        if (!ModContext.TryCaller(api, out _))
            return new EditorTabHideResult(false, "The mod is unloading.", [], modes, null);
        ArgumentNullException.ThrowIfNull(tabs);
        if (modes == 0 || (modes & ~CharacterEditorShow.Both) != 0)
            throw new ArgumentException($"{api}: modes must be Creation, Barber or Both", nameof(modes));

        // Refuse the whole list before touching the service, even on builds without native tabs.
        uint mask = 0;
        for (var i = 0; i < tabs.Count; ++i)
        {
            var entry = tabs[i] ?? throw new ArgumentException($"{api}: tabs must not contain null entries", nameof(tabs));
            if (entry.GameTab is not { } gameTab)
                return new EditorTabHideResult(false, $"Only the game's own tabs can be hidden ('{entry.DisplayName}' is a mod tab).", [], modes, null);
            if (gameTab == CharacterEditorTabIcon.Name)
                return new EditorTabHideResult(false, "The Name tab cannot be hidden because a character cannot be finished without it.", [], modes, null);
            var bitIndex = (int)gameTab;
            if (bitIndex < 0 || bitIndex >= (int)CharacterEditorTabIcon.Name)
                return new EditorTabHideResult(false, $"Unknown built-in editor tab '{entry.DisplayName}'.", [], modes, null);
            mask |= 1u << bitIndex;
        }

        RequireClientSide(api);
        if (mask == 0)
            return new EditorTabHideResult(true, null, [], modes, null);

        EnsureStarted();
        var owner = RequireOwner(api, callerAssembly, out var mod);
        if (!_host.NativeAvailable || !_host.NativeTabsAvailable)
            throw ServiceCaps.Unavailable(CharacterEditor.NativeTabsCapability, "kiln.character_editor native tabs are unavailable");

        if (Unloaded(api, mod) || !WatchMod(mod))
            return new EditorTabHideResult(false, "The mod is unloading.", [], modes, null);
        var hideId = (ulong)Interlocked.Increment(ref _nextToken);
        var rc = _host.SetHiddenTabs(owner, hideId, modes, mask);
        // The native tabs capability predates hiding. An older DLL or a bar limited to the default
        // order can still add tabs, so the capability check above can pass without hiding support.
        if (rc != Ok)
        {
            var reason = rc switch
            {
                ErrUnavailable => "This version of Kiln or the game does not support hiding built-in tabs.",
                ErrBufferTooSmall => "The character editor already has 256 active requests to hide tabs.",
                ErrRevoked => "The mod is unloading.",
                _ => "The character editor refused the request to hide tabs.",
            };
            return new EditorTabHideResult(false, reason, [], modes, null);
        }

        var hidden = MaskToGameTabs(mask);
        return new EditorTabHideResult(true, null, hidden, modes, () =>
        {
            if (_host.NativeAvailable) _host.RemoveHiddenTabs(owner, hideId);
        });
    }

    internal static void ClearHiddenTabs(Assembly callerAssembly)
    {
        const string api = "CharacterEditor.ClearHiddenTabs";
        if (!ModContext.TryCaller(api, out _)) return;
        RequireClientSide(api);
        EnsureStarted();
        var owner = RequireOwner(api, callerAssembly, out var mod);
        if (Unloaded(api, mod)) return;
        if (_host.NativeAvailable) _host.RemoveHiddenTabs(owner, 0);
    }

    internal static IReadOnlyList<EditorTabRef> GetHiddenTabs()
    {
        EnsureStarted();
        if (_host.IsDedicatedServer || !_host.NativeAvailable || !_host.NativeTabsAvailable || EventPageGone) return [];
        return _host.GetHiddenTabs();
    }

    internal static IReadOnlyList<EditorTabRef> MaskToGameTabs(uint mask)
    {
        mask &= CharacterEditorNative.HideableGameTabsMask;
        if (mask == 0) return [];
        var list = new List<EditorTabRef>(9);
        for (var i = 0; i < (int)CharacterEditorTabIcon.Name; ++i)
        {
            if ((mask & (1u << i)) != 0)
                list.Add(EditorTabRef.Game((CharacterEditorTabIcon)i));
        }
        return list;
    }

    // ---- 3D Draft Preview ----

    private static long Screen()
    {
        lock (Gate) return _screen;
    }

    internal static void SetPreview(CharacterLook? look, Assembly callerAssembly)
    {
        const string api = "CharacterEditor.SetPreview";
        if (!ModContext.TryCallerOrRetired(api, out _)) return;
        RequireClientSide(api);
        EnsureStarted();
        var screen = Screen();
        if (EventPageGone) return;
        var owner = RequireOwner(api, callerAssembly, out var mod);
        if (look is null)
        {
            ClearPreviewCore(owner, mod, api, screen);
            return;
        }
        if (!_host.NativeAvailable || !_host.PreviewAvailable)
            throw ServiceCaps.Unavailable(CharacterEditor.PreviewCapability, "kiln.character_editor draft preview is unavailable");
        if (Unloaded(api, mod) || !WatchMod(mod)) return;

        CharacterEditorNative.PreviewStruct native;
        lock (Gate)
        {
            if (mod is { Gone: true } || screen != _screen) return;
            if (!EditorPreviews.TryGetValue(owner, out var state))
                EditorPreviews[owner] = state = new OwnerPreviewState();
            state.Look = look;
            state.LookSet = Interlocked.Increment(ref _nextToken);
            native = BuildPreviewStruct(state.Look, state.BodySlots);
            // Native just copies the row. Keep its write in the same order as the managed choices and clears.
            var rc = _host.SetPreview(owner, CharacterEditorNative.PreviewLayerEditor, in native);
            if (rc == ErrRevoked && mod is { Gone: true }) return;
            CheckNativeResult(rc, CharacterEditor.PreviewCapability, api);
        }
        CharacterEditorShape.Refresh();
        CharacterEditorParts.Refresh();
    }

    internal static void SetPreview(VisualOverride entry, Assembly callerAssembly)
    {
        const string api = "CharacterEditor.SetPreview";
        if (!ModContext.TryCallerOrRetired(api, out _)) return;
        RequireClientSide(api);
        EnsureStarted();
        var screen = Screen();
        if (EventPageGone) return;
        var owner = RequireOwner(api, callerAssembly, out var mod);
        if (!IsBodySlot(entry.Slot))
            throw new ArgumentException($"{api}: slot {entry.Slot} is not a character body slot (use Skin, EyeBrows, Eyes, Hair, Beard, or BodyHead to BodyFeet)", nameof(entry));
        if (VisualsNative.IsBodyPartSlot((uint)entry.Slot))
        {
            SetPreviewPart(entry, owner, mod, screen, api);
            return;
        }

        var isClear = !entry.Hidden && entry.Item is null && entry.Colors is null && entry.GradientColor.IsNone;
        if (!isClear && (!_host.NativeAvailable || !_host.PreviewAvailable))
            throw ServiceCaps.Unavailable(CharacterEditor.PreviewCapability, "kiln.character_editor draft preview is unavailable");

        if (!isClear)
            ValidateBodyOverride(entry, api);
        if (Unloaded(api, mod) || !WatchMod(mod)) return;

        CharacterEditorNative.PreviewStruct native;
        bool hasAny;
        lock (Gate)
        {
            if (mod is { Gone: true } || screen != _screen) return;
            if (!EditorPreviews.TryGetValue(owner, out var state))
            {
                if (isClear) return;
                EditorPreviews[owner] = state = new OwnerPreviewState();
            }

            if (isClear)
                state.BodySlots.Remove(entry.Slot);
            else
                state.BodySlots[entry.Slot] = entry;

            native = BuildPreviewStruct(state.Look, state.BodySlots);
            hasAny = native.Flags != 0;
            if (!hasAny) EditorPreviews.Remove(owner);
            if (!_host.NativeAvailable) return;
            var rc = hasAny
                ? _host.SetPreview(owner, CharacterEditorNative.PreviewLayerEditor, in native)
                : _host.ClearPreview(owner, CharacterEditorNative.PreviewLayerEditor);
            if (rc == ErrRevoked && mod is { Gone: true }) return;
            CheckNativeResult(rc, CharacterEditor.PreviewCapability, api);
        }
        CharacterEditorParts.Refresh();
    }

    // A body part in one of the game's slots. The previews' own table in native has no row for it: the figure wears it as it wears
    // a part of the draft (Edited).
    private static void SetPreviewPart(VisualOverride entry, ulong owner, ModContext? mod, long screen, string api)
    {
        if (entry.Colors is not null || !entry.GradientColor.IsNone)
            throw new ArgumentException($"{api}: {entry.Slot} cannot carry colours (body parts take the character's skin, eyebrow and " +
                "eye colours: use VisualOverride.Recolor with Skin, EyeBrows or Eyes)", nameof(entry));
        var row = VisualsNative.ToNative(new EntityId(1), entry, localPreview: true, api);  // the world's rules for everything else
        if (row.Mode != VisualsNative.ModeNone && !_host.PreviewPartsAvailable)
            throw ServiceCaps.Unavailable(CharacterEditor.PreviewPartsCapability, "the game's character preview can't wear mods' body parts here");

        WatchMod(mod);
        lock (Gate)
        {
            if (mod is { Alive: false } || screen != _screen) return;
            SetPreviewedPartLocked(owner, entry, local: false);
        }
        CharacterEditorParts.Refresh();
    }

    private static void SetPreviewedPartLocked(ulong owner, VisualOverride entry, bool local)
    {
        PreviewedParts.RemoveAll(p => p.Owner == owner && p.Slot == entry.Slot && p.Local == local);
        if (entry.Hidden || entry.Item is not null) PreviewedParts.Add((owner, entry.Slot, entry.Item?.Value ?? 0, local));
    }

    internal static void ClearPreview(Assembly callerAssembly)
    {
        const string api = "CharacterEditor.ClearPreview";
        if (!ModContext.TryCallerOrRetired(api, out _)) return;
        RequireClientSide(api);
        EnsureStarted();
        var screen = Screen();
        if (EventPageGone) return;
        var owner = RequireOwner(api, callerAssembly, out var mod);
        ClearPreviewCore(owner, mod, api, screen);
    }

    private static void ClearPreviewCore(ulong owner, ModContext? mod, string api, long screen)
    {
        if (Unloaded(api, mod) || !WatchMod(mod)) return;
        lock (Gate)
        {
            if (mod is { Gone: true } || screen != _screen) return;
            EditorPreviews.Remove(owner);
            PreviewedParts.RemoveAll(p => p.Owner == owner && !p.Local);
            if (_host.NativeAvailable)
                _host.ClearPreview(owner, CharacterEditorNative.PreviewLayerEditor);
        }
        CharacterEditorShape.Drop(owner);
        CharacterEditorShape.Refresh();
        CharacterEditorParts.Refresh();
    }

    // ---- Visuals.SetLocalPreview bridge (layer 0) ----

    internal static void SyncVisualsLocalPreview(ulong owner, VisualOverride entry)
    {
        if (owner == 0 || !IsBodySlot(entry.Slot)) return;
        if (VisualsNative.IsBodyPartSlot((uint)entry.Slot))
        {
            lock (Gate)
            {
                // At the barber the character itself wears it, and the figure what the character wears.
                if (_cachedMode != CharacterEditorMode.Creation) return;
                SetPreviewedPartLocked(owner, entry, local: true);
            }
            CharacterEditorParts.Refresh();
            return;
        }
        var isClear = !entry.Hidden && entry.Item is null && entry.Colors is null && entry.GradientColor.IsNone;

        CharacterEditorNative.PreviewStruct native = default;
        bool hasAny;
        lock (Gate)
        {
            if (!VisualsLocalPreviews.TryGetValue(owner, out var slots))
            {
                if (isClear) return;
                VisualsLocalPreviews[owner] = slots = new Dictionary<VisualSlot, VisualOverride>(5);
            }
            if (isClear) slots.Remove(entry.Slot);
            else slots[entry.Slot] = entry;

            if (slots.Count == 0)
            {
                VisualsLocalPreviews.Remove(owner);
                VisualsLocalPreviewSessions.Remove(owner);
                hasAny = false;
            }
            else
            {
                native = BuildPreviewStruct(null, slots);
                hasAny = native.Flags != 0;
                VisualsLocalPreviewSessions[owner] = _host.ClientWorldSession;
            }
        }

        if (!_host.NativeAvailable || !_host.PreviewAvailable) return;
        if (hasAny) _host.SetPreview(owner, CharacterEditorNative.PreviewLayerVisuals, in native);
        else _host.ClearPreview(owner, CharacterEditorNative.PreviewLayerVisuals);
    }

    internal static void SyncVisualsLocalPreviewClearSlot(ulong owner, VisualSlot slot)
    {
        if (owner == 0 || !IsBodySlot(slot)) return;
        SyncVisualsLocalPreview(owner, VisualOverride.Clear(slot));
    }

    internal static void SyncVisualsLocalPreviewClearOwner(ulong owner)
    {
        if (owner == 0) return;
        bool had, part;
        lock (Gate)
        {
            had = VisualsLocalPreviews.Remove(owner);
            VisualsLocalPreviewSessions.Remove(owner);
            part = PreviewedParts.RemoveAll(p => p.Owner == owner && p.Local) != 0;
        }
        if (part) CharacterEditorParts.Refresh();
        if (had && _host.NativeAvailable && _host.PreviewAvailable)
            _host.ClearPreview(owner, CharacterEditorNative.PreviewLayerVisuals);
    }

    // Native drops every layer-0 preview when the creator opens and closes; the copies here follow so a later
    // SetLocalPreview for one slot does not bring back the others.
    private static void ForgetVisualsLocalPreviewsLocked()
    {
        VisualsLocalPreviews.Clear();
        VisualsLocalPreviewSessions.Clear();
    }

    // Visuals drops its in-world local previews when the world session changes; native layer 0 does not know sessions.
    // When the barber opens, previews kept from another session are cleared so they do not show on its model.
    private static List<ulong>? TakeOtherSessionVisualsPreviewsLocked(uint session)
    {
        List<ulong>? stale = null;
        foreach (var (owner, setIn) in VisualsLocalPreviewSessions)
        {
            if (setIn != session)
                (stale ??= []).Add(owner);
        }
        if (stale is null) return null;
        foreach (var owner in stale)
        {
            VisualsLocalPreviews.Remove(owner);
            VisualsLocalPreviewSessions.Remove(owner);
        }
        return stale;
    }

    // ---- Live Draft Editing (with vanilla split + sidecar/barber overlay staging) ----

    internal static void SetDraft(CharacterLook look, Assembly callerAssembly)
    {
        const string api = "CharacterEditor.SetDraft";
        if (!ModContext.TryCallerOrRetired(api, callerAssembly, out var mod)) return;
        ArgumentNullException.ThrowIfNull(look);
        RequireClientSide(api);
        EnsureStarted();
        if (!_host.NativeAvailable || !_host.HooksAvailable)
            throw ServiceCaps.Unavailable(CharacterEditor.Capability, "kiln.character_editor is unavailable");

        var screen = Screen();
        if (EventPageGone) return;
        if (_host.ReadState(out var st) != Ok || st.Mode == CharacterEditorNative.ModeNone)
            throw new InvalidOperationException($"{api}: no character editor is open");

        var currentGame = DecodeSetup(st.DraftSetup);
        var (gameLook, overlay) = AppearanceRuntime.Split(look, currentGame);
        // A picker may edit a colour or proportions before it adds the first
        // part. Keep the tile's source through those intermediate copies.
        if (st.Mode == CharacterEditorNative.ModeBarber && _host.IsHosting)
        {
            overlay.BarberHair = look.BarberHair;
            overlay.BarberBeard = look.BarberBeard;
        }
        // A copied size isn't a choice. An explicit reset is, even before the server tells us our current size.
        if (!look.ShapeNamed) overlay.Shape = null;
        else if (look.Shape.IsNormal && st.Mode == CharacterEditorNative.ModeBarber)
            (overlay.Shape, overlay.NormalShape) = (new LookShapeValue(), true);
        var key = DraftKey.For(in st);

        // EncodeComponent writes the look fields only. Keep the remaining bytes of the current setup.
        var setup44 = new Span<byte>(st.DraftSetup, CharacterEditorNative.SetupBytes);
        gameLook.EncodeComponent(setup44);
        if (Unloaded(api, mod)) return;

        lock (Gate)
        {
            if (screen != _screen || mod is { Gone: true }) return;
            var rc = _host.SetDraft(setup44);
            CheckNativeResult(rc, CharacterEditor.Capability, api);
            if (overlay.IsEmpty) Staged.Remove(key);
            else (Staged[key], _drafts) = (new Draft(overlay, gameLook), true);
            _cachedLook = overlay.IsEmpty ? gameLook : overlay.Over(gameLook) with
            {
                BarberHair = overlay.BarberHair, BarberBeard = overlay.BarberBeard,
            };
            // Layer 0 shows the draft's styles until a mod previews something on layer 1.
            SyncDraftOverlayPreview(overlay);
        }

        DraftChanged(st.Mode == CharacterEditorNative.ModeBarber, !overlay.IsEmpty);
    }

    private static int _draftStandIns;
    private static uint _shownHair, _shownBeard;

    // Only change the draft's preview when its own items changed. Rewriting an unrelated layer would
    // give it precedence over a newer preview. A later choice in the game's controls still wins.
    private static void RefreshDraftStyles()
    {
        lock (Gate)
        {
            _draftStandIns = StandInItems.Version;
            if (!Staged.TryGetValue(_openedDraft, out var draft) || (draft.Overlay.Hair == 0 && draft.Overlay.Beard == 0) ||
                _host.ReadState(out var st) != Ok || st.Mode == CharacterEditorNative.ModeNone || DraftKey.For(in st) != _openedDraft) return;
            var layer = ResolveEffectiveOverlay(draft, DecodeSetup(st.DraftSetup));
            if (ShownStyle(layer?.Hair ?? 0) != _shownHair || ShownStyle(layer?.Beard ?? 0) != _shownBeard)
                SyncDraftOverlayPreview(layer);
        }
    }

    private static uint ShownStyle(uint item) => StandInItems.Has(item) ? 0 : item;

    private static void SyncDraftOverlayPreview(LookOverlayValue? overlay)
    {
        _draftStandIns = StandInItems.Version;
        if (!_host.NativeAvailable || !_host.PreviewAvailable) return;
        var draftOwner = GetDraftOverlayOwner();
        CharacterEditorNative.PreviewStruct p = default;
        p.Size = (uint)sizeof(CharacterEditorNative.PreviewStruct);
        if (overlay is not null)
        {
            p.HairItem = ShownStyle(overlay.Hair);
            p.BeardItem = ShownStyle(overlay.Beard);
            if (p.HairItem != 0) p.Flags |= CharacterEditorNative.PreviewHairItem;
            if (p.BeardItem != 0) p.Flags |= CharacterEditorNative.PreviewBeardItem;
            // A mod's skin, eyebrow or eye colour, as Kiln draws it in game. A mod's hair or beard colour shows as the game
            // colour the draft's bytes keep for it (the preview takes a game hair colour).
            if (ModLooks.Color(overlay.Skin) is { } skin)
            {
                p.Flags |= CharacterEditorNative.PreviewSkinColor;
                p.SkinRgba = skin.Color.Rgba;
            }
            if (ModLooks.Color(overlay.EyeBrows) is { } brows)
            {
                p.Flags |= CharacterEditorNative.PreviewEyeBrowColor;
                p.EyeBrowRgba = brows.Color.Rgba;
            }
            if (ModLooks.Color(overlay.Eyes) is { } eyes)
            {
                p.Flags |= CharacterEditorNative.PreviewEyeColor;
                p.EyeRgba = eyes.Color.Rgba;
            }
        }
        (_shownHair, _shownBeard) = (p.HairItem, p.BeardItem);
        if (p.Flags == 0)
        {
            _host.ClearPreview(draftOwner, CharacterEditorNative.PreviewLayerVisuals);
            return;
        }
        _host.SetPreview(draftOwner, CharacterEditorNative.PreviewLayerVisuals, in p);
    }

    /// <summary>Kiln's own native owner: the staged draft's preview, and screens a server's mod opens.</summary>
    internal static ulong GetDraftOverlayOwner()
    {
        var o = Volatile.Read(ref _draftOverlayOwner);
        if (o != 0) return o;
        lock (Gate)
        {
            if (_draftOverlayOwner == 0)
            {
                var created = ReferenceEquals(_host, LiveCharacterEditorHost.Instance)
                    ? Backend.Current.OwnerCreate("kiln.character_editor.draft")
                    : InternalDraftOwnerFallback;
                _draftOverlayOwner = created != 0 ? created : InternalDraftOwnerFallback;
            }
            return _draftOverlayOwner;
        }
    }

    // ---- Event Pumping ----

    internal static void Pump() => Pump(deferEvents: !Game.IsTickThread);

    private static void Pump(bool deferEvents)
    {
        // A handler can read Appearance, which pumps the editor again. Finish this post first.
        if (_eventScreen.HasValue) return;
        var budget = MaxEventsPerPump;
        while (Interlocked.Exchange(ref _pumping, 1) == 0)
        {
            (long Screen, KilnEvent Event) next;
            try
            {
                // Deliver earlier UI notifications before handling new input on the tick. On the UI
                // thread keep going so slider callbacks and the preview never wait for a tick.
                while (deferEvents || PendingEvents.Count == 0)
                {
                    if (_nextEvent == _eventCount)
                    {
                        if (budget <= 0 || !_host.NativeAvailable ||
                            _host.PollEvents(PumpBuffer, out var count) != Ok || count <= 0) return;
                        _nextEvent = 0;
                        _eventCount = Math.Min(count, PumpBuffer.Length);
                        budget = count < PumpBuffer.Length ? 0 : budget - count;
                    }
                    ref var ev = ref PumpBuffer[_nextEvent++];
                    try { DispatchEvent(in ev); }
                    catch (Exception e) { LogEventFailure($"kind {ev.Kind}", e); }
                }
                next = PendingEvents.Dequeue();
            }
            finally
            {
                Volatile.Write(ref _pumping, 0);
            }

            // Neither the editor lock nor the pump is held across a post. A UI frame can
            // finish the native buffer while the tick is in a mod's handler.
            _eventScreen = next.Screen;
            try { Events.Post(next.Event); }
            catch (Exception e) { LogEventFailure(next.Event.GetType().Name, e); }
            finally { _eventScreen = null; }
        }
    }

    private static void LogEventFailure(string what, Exception e)
    {
        try { _host.Log(LogLevel.Error, $"event {what} failed: {e}"); }
        catch { /* Logging must never break event pumping. */ }
    }

    private static void DispatchEvent(in CharacterEditorNative.EventStruct ev)
    {
        var mode = ToMode(ev.Mode);
        switch (ev.Kind)
        {
            case CharacterEditorNative.EvOpened:
            {
                var key = mode == CharacterEditorMode.Creation ? ReadCharacterKey(in ev) : CharacterKey.None;
                var name = mode == CharacterEditorMode.Creation ? ReadEventName(in ev) : "";
                var look = DecodeEventSetup(in ev);
                List<ulong>? staleVisuals = null;
                var openedBy = mode == CharacterEditorMode.Barber ? CharacterEditorOpening.OnOpened(ev.TabId) : null;
                LookOverlayValue? staged;
                bool replaced;
                lock (Gate)
                {
                    if (mode == CharacterEditorMode.Creation)
                        ForgetVisualsLocalPreviewsLocked();
                    else if (mode == CharacterEditorMode.Barber)
                    {
                        Interlocked.Increment(ref _barberOpening);
                        staleVisuals = TakeOtherSessionVisualsPreviewsLocked(_host.ClientWorldSession);
                    }
                    // A missed close must not leave a draft alive past the next open. Keep entries
                    // staged before their own OPENED was pumped, including a later creator's.
                    var opened = DraftKey.For(ev.Mode, key.Id, ev.Slot);
                    replaced = _cachedMode != CharacterEditorMode.None;
                    if (replaced && _openedDraft != opened) Staged.Remove(_openedDraft);
                    _openedDraft = opened;
                    _screen++;
                    _cachedMode = mode;
                    _cachedCharacter = key;
                    _cachedName = name;
                    _cachedLook = look;
                    _openedLook = look;
                    // A SetDraft already made for this session (its OPENED was still queued) stays.
                    staged = Staged.GetValueOrDefault(opened)?.Overlay;
                    EditorPreviews.Clear();
                    PreviewedParts.Clear();
                }
                if (staleVisuals is not null && _host.PreviewAvailable)
                {
                    foreach (var owner in staleVisuals)
                        _host.ClearPreview(owner, CharacterEditorNative.PreviewLayerVisuals);
                }
                SyncDraftOverlayPreview(staged);
                CharacterEditorPresets.Picked(0, ev.RowId);
                CharacterEditorPresets.Mark(_host);
                if (replaced) CharacterEditorShape.OnClosed();
                else CharacterEditorShape.Refresh();
                CharacterEditorParts.Refresh();
                if (mode == CharacterEditorMode.Barber && !_host.IsHosting) ReportOpened();
                PendingEvents.Enqueue((_screen, new CharacterEditorOpenedEvent(mode, key, name, look, openedBy)));
                break;
            }
            case CharacterEditorNative.EvFinished:
            case CharacterEditorNative.EvCancelled:
            {
                var applied = ev.Kind == CharacterEditorNative.EvFinished && ev.Applied != 0;
                var key = mode == CharacterEditorMode.Creation ? ReadCharacterKey(in ev) : CharacterKey.None;
                var name = mode == CharacterEditorMode.Creation ? ReadEventName(in ev) : "";
                var gameLook = DecodeEventSetup(in ev);

                var openedBy = mode == CharacterEditorMode.Barber ? CharacterEditorOpening.OnClosed(ev.TabId) : null;

                LookOverlayValue? effectiveOverlay = null;
                lock (Gate)
                {
                    // Only this session's staged overlay: one staged for the next session (SetDraft ran before this
                    // event was pumped) is neither written into this character nor dropped.
                    var closing = DraftKey.For(ev.Mode, key.Id, ev.Slot);
                    var staleBarber = mode == CharacterEditorMode.Barber && _openedDraft.Mode == ev.Mode && _openedDraft != closing;
                    if (staleBarber) closing = _openedDraft;
                    if (mode == CharacterEditorMode.Creation && _openedDraft.Mode == ev.Mode &&
                        _openedDraft.Character == Guid.Empty && (_openedDraft.Slot == ev.Slot || _openedDraft.Slot == ushort.MaxValue))
                        closing = _openedDraft;
                    if (Staged.Remove(closing, out var draft) && applied && !staleBarber)
                        effectiveOverlay = ResolveEffectiveOverlay(draft, gameLook);
                    // A newer applied vanilla choice also supersedes a waiting draft.
                    if (mode == CharacterEditorMode.Barber && applied && !staleBarber && _host.IsHosting)
                        _pendingBarberDraft = effectiveOverlay is { IsEmpty: false }
                            ? (closing, new Draft(effectiveOverlay, gameLook), BarberOpening) : null;
                    _openedDraft = default;
                    if (mode == CharacterEditorMode.Creation)
                        ForgetVisualsLocalPreviewsLocked();
                    EditorPreviews.Clear();
                    PreviewedParts.Clear();
                    _screen++;
                    _cachedMode = CharacterEditorMode.None;
                    _cachedCharacter = CharacterKey.None;
                    _cachedName = "";
                    _cachedLook = null;
                    _openedLook = null;
                }

                SyncDraftOverlayPreview(null);
                CharacterEditorShape.OnClosed();
                CharacterEditorParts.OnClosed();

                if (mode == CharacterEditorMode.Barber && !_host.IsHosting)
                {
                    var own = effectiveOverlay?.Shape is null ? null : _host.OwnShape;
                    fixed (byte* setup = ev.Setup)
                        CharacterEditorDraftNet.Finished(BarberOpening, effectiveOverlay, new(setup, CharacterEditorNative.SetupBytes), own);
                }

                var finalLook = effectiveOverlay is { IsEmpty: false } ? effectiveOverlay.Over(gameLook) : gameLook;
                if (mode == CharacterEditorMode.Creation && key.Id != Guid.Empty && effectiveOverlay is { IsEmpty: false })
                    _host.SaveNewCharacterOverlay(key.Id, effectiveOverlay);

                PendingEvents.Enqueue((_screen, new CharacterEditorFinishedEvent(mode, applied, key, name, finalLook, openedBy)));
                break;
            }
            case CharacterEditorNative.EvPreset:
                OnPresetPicked(in ev);
                break;
            case CharacterEditorNative.EvReset:
                OnReset(in ev);
                break;
            case CharacterEditorNative.EvOpenResult:
                CharacterEditorOpening.OnResult(ev.TabId, ev.TabIndex);
                break;
            case CharacterEditorNative.EvTabChanged:
            {
                string? tabId = null;
                if (ev.TabId != 0)
                {
                    lock (Gate)
                    {
                        if (Tabs.TryGetValue((ev.Owner, ev.TabId), out var entry))
                            tabId = entry.TabId;
                    }
                }
                PendingEvents.Enqueue((_screen, new CharacterEditorTabChangedEvent(mode, (int)ev.TabIndex, tabId,
                        mode == CharacterEditorMode.Barber ? CharacterEditorOpening.EventOpener() : null)));
                break;
            }
            case CharacterEditorNative.EvRowAction:
            {
                TabEntry? tab;
                RowBinding? binding = null;
                lock (Gate)
                {
                    if (Tabs.TryGetValue((ev.Owner, ev.TabId), out tab))
                        tab.Rows.TryGetValue(ev.RowId, out binding);
                }
                if (tab is null || binding is null) break;
                InvokeRowCallback(tab.Mod, binding, in ev);
                break;
            }
        }
    }

    // A draft staged before this event was pumped belongs to the visit that opens here.
    private static void ReportOpened()
    {
        CharacterEditorDraftNet.Opened(BarberOpening);
        bool staged;
        lock (Gate) staged = Staged.TryGetValue(_openedDraft, out var draft) && !draft.Overlay.IsEmpty;
        if (staged) CharacterEditorDraftNet.Staged(BarberOpening, true);
    }

    /// <summary>What a draft names beyond the game's own fields stays with the character that is edited now.</summary>
    internal static bool KeepsWholeDraft()
    {
        if (!IsAvailable()) return false;
        return _host.IsHosting || CurrentMode() == CharacterEditorMode.Creation || _host.ClientWorldSession == 0 ||
            CharacterEditorDraftNet.ServerTakesDrafts;
    }

    private static void InvokeRowCallback(ModContext? mod, RowBinding binding, in CharacterEditorNative.EventStruct ev)
    {
        if (mod is { Alive: false }) return;
        var outer = ModAttribution.Capture();
        try
        {
            using var admission = ModAttribution.Admit(mod);
            if (admission.Refused) return;
            outer.SwitchTo(mod);
            if (binding.OnSelect is { } onSelect)
                onSelect(ev.ItemIndex);
            else if (binding.OnChange is { } onChange)
                onChange(ev.SliderValue);
            else if (binding.OnToggle is { } onToggle)
                onToggle(ev.ToggleValue != 0);
            else if (binding.OnClick is { } onClick)
                onClick();
        }
        catch (Exception e)
        {
            try
            {
                if (mod is not null) mod.Log.Error(e, "CharacterEditor row callback threw");
                else _host.Log(LogLevel.Error, $"CharacterEditor row callback threw: {e.Message}");
            }
            catch
            {
                // Logging must never break event pumping.
            }
        }
        finally
        {
            outer.Restore();
        }
    }

    // ---- Mod retirement ----

    /// <summary>As Kiln.Visuals' own tracker: false for a mod that is already gone, which is never watched.</summary>
    internal static bool WatchMod(ModContext? mod)
    {
        if (mod is null) return true;
        lock (Gate)
        {
            if (WatchedMods.Contains(mod)) return true;
            if (!mod.TryOnRetiring(() => OnModUnloaded(mod))) return false;
            WatchedMods.Add(mod);
            return true;
        }
    }

    /// <summary>A late call since 1.0 (see Kiln.Visuals): asked after 33.23's checks, it does nothing, logged once.</summary>
    internal static bool Unloaded(string api, ModContext? mod) => mod is not null && ModContext.LateCall(api, mod);

    internal static void OnModUnloaded(ModContext mod)
    {
        lock (Gate)
            WatchedMods.Remove(mod);
        OnOwnerUnloaded(mod.Owner);
    }

    internal static void OnOwnerUnloaded(ulong owner)
    {
        if (owner == 0) return;
        CharacterEditorOpening.OnOwnerUnloaded(owner);
        lock (Gate)
        {
            // Staged belongs to the player. Only the temporary previews belong to the mod.
            foreach (var key in Tabs.Keys.ToArray())
            {
                if (key.Owner == owner) Tabs.Remove(key);
            }
            OwnerUploadedImages.Remove(owner);
            EditorPreviews.Remove(owner);
            PreviewedParts.RemoveAll(p => p.Owner == owner);
            VisualsLocalPreviews.Remove(owner);
            VisualsLocalPreviewSessions.Remove(owner);
        }
        if (_host.NativeAvailable)
            _host.ClearOwner(owner);
        CharacterEditorShape.Drop(owner);
        CharacterEditorShape.Refresh();
        CharacterEditorParts.Refresh();
    }

    // ---- Helpers ----

    private static LookOverlayValue? ResolveEffectiveOverlay(Draft? draft, CharacterLook currentGame)
    {
        if (draft is null) return null;

        // Mirror AppearanceRuntime.Barber: if the player clicked a vanilla control after SetDraft, drop that field from
        // the staged overlay so the player's newer vanilla choice wins.
        var o = draft.Overlay.Copy();
        var s = draft.Game;
        if (currentGame.Body != s.Body) o.Body = null;
        if (currentGame.Preset != s.Preset)
        {
            o.Preset = 0;
            o.GamePreset = false;  // now the game's own bytes say so
            o.Parts = null;   // a new preset replaces the character's body, its custom parts too (as at the barber)
            o.Places = null;
        }
        if (currentGame.Voice != s.Voice) o.Voice = 0;
        if (currentGame.Hair != s.Hair) o.Hair = 0;
        if (currentGame.Beard != s.Beard) o.Beard = 0;
        if (currentGame.HairColor != s.HairColor) o.HairColor = 0;
        if (currentGame.BeardColor != s.BeardColor) o.BeardColor = 0;
        if (currentGame.Skin != s.Skin) o.Skin = 0;
        if (currentGame.EyeBrows != s.EyeBrows) o.EyeBrows = 0;
        if (currentGame.Eyes != s.Eyes) o.Eyes = 0;
        return o.IsEmpty ? null : o;
    }

    private static CharacterEditorNative.PreviewStruct BuildPreviewStruct(
        CharacterLook? look,
        Dictionary<VisualSlot, VisualOverride> bodySlots)
    {
        CharacterEditorNative.PreviewStruct p = default;
        p.Size = (uint)sizeof(CharacterEditorNative.PreviewStruct);

        if (look is not null)
        {
            p.Flags |= CharacterEditorNative.PreviewLook;
            Span<byte> setup = stackalloc byte[CharacterEditorNative.SetupBytes];
            look.EncodeComponent(setup);
            for (var i = 0; i < CharacterEditorNative.SetupBytes; i++)
                p.Setup[i] = setup[i];

            if (!look.Hair.IsNone && !CharacterCatalog.IsGameStyle(look.Hair))
            {
                p.Flags |= CharacterEditorNative.PreviewHairItem;
                p.HairItem = look.Hair.Value;
            }
            if (!look.Beard.IsNone && !CharacterCatalog.IsGameStyle(look.Beard))
            {
                p.Flags |= CharacterEditorNative.PreviewBeardItem;
                p.BeardItem = look.Beard.Value;
            }
        }

        foreach (var (slot, ov) in bodySlots)
        {
            switch (slot)
            {
                case VisualSlot.Skin:
                    if (ov.Colors is { } skinC)
                    {
                        p.Flags |= CharacterEditorNative.PreviewSkinColor;
                        p.SkinRgba = skinC.Color0.Rgba;
                    }
                    break;
                case VisualSlot.EyeBrows:
                    if (ov.Colors is { } browC)
                    {
                        p.Flags |= CharacterEditorNative.PreviewEyeBrowColor;
                        p.EyeBrowRgba = browC.Color0.Rgba;
                    }
                    break;
                case VisualSlot.Eyes:
                    if (ov.Colors is { } eyeC)
                    {
                        p.Flags |= CharacterEditorNative.PreviewEyeColor;
                        p.EyeRgba = eyeC.Color0.Rgba;
                    }
                    break;
                case VisualSlot.Hair:
                    if (ov.Hidden)
                    {
                        p.Flags &= ~CharacterEditorNative.PreviewHairItem;
                        p.Flags |= CharacterEditorNative.PreviewHairHide;
                        p.HairItem = 0;
                    }
                    else if (ov.Item is { } hairItem)
                    {
                        p.Flags &= ~CharacterEditorNative.PreviewHairHide;
                        p.Flags |= CharacterEditorNative.PreviewHairItem;
                        p.HairItem = hairItem.Value;
                    }
                    var hairCol = ResolveHairColorId(ov);
                    if (hairCol != 0)
                    {
                        p.Flags |= CharacterEditorNative.PreviewHairColorId;
                        p.HairColorId = hairCol;
                    }
                    break;
                case VisualSlot.Beard:
                    if (ov.Hidden)
                    {
                        p.Flags &= ~CharacterEditorNative.PreviewBeardItem;
                        p.Flags |= CharacterEditorNative.PreviewBeardHide;
                        p.BeardItem = 0;
                    }
                    else if (ov.Item is { } beardItem)
                    {
                        p.Flags &= ~CharacterEditorNative.PreviewBeardHide;
                        p.Flags |= CharacterEditorNative.PreviewBeardItem;
                        p.BeardItem = beardItem.Value;
                    }
                    var beardCol = ResolveHairColorId(ov);
                    if (beardCol != 0)
                    {
                        p.Flags |= CharacterEditorNative.PreviewBeardColorId;
                        p.BeardColorId = beardCol;
                    }
                    break;
            }
        }

        return p;
    }

    private static uint ResolveHairColorId(VisualOverride ov)
    {
        if (!ov.GradientColor.IsNone) return ov.GradientColor.Value;
        if (ov.Colors is { } c)
            return CharacterCatalog.Nearest(CharacterColorKind.Hair, c.Color0)?.Id.Value ?? 0u;
        return 0u;
    }

    private static void ValidateTab(EditorTab tab, string api)
    {
        if (string.IsNullOrWhiteSpace(tab.Id))
            throw new ArgumentException($"{api}: tab Id must not be empty", nameof(tab));
        if (tab.Title is null)
            throw new ArgumentException($"{api}: tab Title must not be null", nameof(tab));
        if (tab.Rows is null)
            throw new ArgumentException($"{api}: tab Rows must not be null", nameof(tab));
        if ((tab.Modes & CharacterEditorShow.Both) == 0)
            throw new ArgumentException($"{api}: tab Modes must include Creation and/or Barber", nameof(tab));

        var seenRows = new HashSet<ulong>();
        foreach (var row in tab.Rows)
        {
            if (row is null)
                throw new ArgumentException($"{api}: tab Rows must not contain null entries", nameof(tab));
            if (string.IsNullOrWhiteSpace(row.Id))
                throw new ArgumentException($"{api}: every EditorRow must have a non-empty Id", nameof(tab));
            if (!seenRows.Add(HashId(row.Id)))
                throw new ArgumentException($"{api}: duplicate row Id '{row.Id}' in tab '{tab.Id}'", nameof(tab));

            switch (row)
            {
                case EditorLabelRow:
                    break;
                case EditorSwatchesRow sr:
                    if (sr.Swatches is null)
                        throw new ArgumentException($"{api}: Swatches must not be null on row '{row.Id}'", nameof(tab));
                    break;
                case EditorTilesRow tr:
                    if (tr.Tiles is null)
                        throw new ArgumentException($"{api}: Tiles must not be null on row '{row.Id}'", nameof(tab));
                    foreach (var tile in tr.Tiles)
                        if (tile is null || (tr.TextTabs && string.IsNullOrWhiteSpace(tile.Label)))
                            throw new ArgumentException($"{api}: missing tile or text tab label on row '{row.Id}'", nameof(tab));
                    break;
                case EditorChoiceRow choice:
                    if (choice.Choices is null || choice.SelectedIndex < 0 || choice.SelectedIndex >= choice.Choices.Count)
                        throw new ArgumentException($"{api}: select an existing choice on row '{row.Id}'", nameof(tab));
                    foreach (var value in choice.Choices)
                        if (string.IsNullOrWhiteSpace(value))
                            throw new ArgumentException($"{api}: empty choice on row '{row.Id}'", nameof(tab));
                    break;
                case EditorSliderRow sl:
                    if (!float.IsFinite(sl.Min) || !float.IsFinite(sl.Max) || !float.IsFinite(sl.Value) || !float.IsFinite(sl.Step))
                        throw new ArgumentException($"{api}: slider bounds/value/step must be finite on row '{row.Id}'", nameof(tab));
                    if (sl.Max < sl.Min)
                        throw new ArgumentException($"{api}: slider Max ({sl.Max}) must be >= Min ({sl.Min}) on row '{row.Id}'", nameof(tab));
                    if (sl.Step < 0f)
                        throw new ArgumentException($"{api}: slider Step must be >= 0 on row '{row.Id}'", nameof(tab));
                    break;
                case EditorToggleRow:
                case EditorButtonRow:
                    break;
                default:
                    throw new ArgumentException($"{api}: unsupported EditorRow type {row.GetType().Name}", nameof(tab));
            }
        }
    }

    private static void ValidateBodyOverride(VisualOverride entry, string api)
    {
        if (entry.Slot is VisualSlot.Skin or VisualSlot.EyeBrows or VisualSlot.Eyes)
        {
            if (entry.Hidden || entry.Item is not null)
                throw new ArgumentException($"{api}: {entry.Slot} only accepts a colour override (VisualOverride.Recolor)", nameof(entry));
        }
        if (entry.Hidden && (entry.Item is not null || entry.Colors is not null || !entry.GradientColor.IsNone))
            throw new ArgumentException($"{api}: Hidden cannot be combined with Item or Colors", nameof(entry));
    }

    private static List<ulong>? CollectUnusedOwnerImagesLocked(ulong owner)
    {
        if (!OwnerUploadedImages.TryGetValue(owner, out var uploaded) || uploaded.Count == 0) return null;
        var stillUsed = new HashSet<ulong>();
        foreach (var (key, entry) in Tabs)
        {
            if (key.Owner == owner)
                stillUsed.UnionWith(entry.ImageKeys);
        }
        List<ulong>? toRelease = null;
        foreach (var imgKey in uploaded.ToArray())
        {
            if (!stillUsed.Contains(imgKey))
            {
                uploaded.Remove(imgKey);
                (toRelease ??= []).Add(imgKey);
            }
        }
        if (uploaded.Count == 0) OwnerUploadedImages.Remove(owner);
        return toRelease;
    }

    private static void ReleaseImages(ulong owner, List<ulong>? keys)
    {
        if (keys is null || !_host.NativeAvailable) return;
        foreach (var k in keys)
            _host.ReleaseImage(owner, k);
    }

    internal static bool IsBodySlot(VisualSlot slot) =>
        slot is >= VisualSlot.Skin and <= VisualSlot.BodyFeet;

    internal static ulong HashId(string id)
    {
        var bytes = Encoding.UTF8.GetBytes(id);
        var h = 0xcbf29ce484222325ul;
        for (var i = 0; i < bytes.Length; i++)
            h = (h ^ bytes[i]) * 0x100000001b3ul;
        return h == 0 ? 1ul : h;
    }

    private static CharacterEditorMode ToMode(uint mode) => mode switch
    {
        CharacterEditorNative.ModeBarber => CharacterEditorMode.Barber,
        CharacterEditorNative.ModeCreator => CharacterEditorMode.Creation,
        _ => CharacterEditorMode.None,
    };

    private static CharacterKey ReadCharacterKey(in CharacterEditorNative.StateStruct st)
    {
        if (st.HasGuid == 0) return CharacterKey.None;
        fixed (byte* p = st.CharacterGuid)
        {
            var g = new Guid(new ReadOnlySpan<byte>(p, 16));
            return g == Guid.Empty ? CharacterKey.None : new CharacterKey(0, g);
        }
    }

    private static CharacterKey ReadCharacterKey(in CharacterEditorNative.EventStruct ev)
    {
        if (ev.HasGuid == 0) return CharacterKey.None;
        fixed (byte* p = ev.CharacterGuid)
        {
            var g = new Guid(new ReadOnlySpan<byte>(p, 16));
            return g == Guid.Empty ? CharacterKey.None : new CharacterKey(0, g);
        }
    }

    private static string ReadFixedString(byte* ptr, ushort len)
    {
        if (len == 0) return "";
        var n = Math.Min((int)len, CharacterEditorNative.NameCap - 1);
        return Encoding.UTF8.GetString(new ReadOnlySpan<byte>(ptr, n));
    }

    private static string ReadEventName(in CharacterEditorNative.EventStruct ev)
    {
        fixed (byte* p = ev.Name)
            return ReadFixedString(p, ev.NameLen);
    }

    private static CharacterLook DecodeEventSetup(in CharacterEditorNative.EventStruct ev)
    {
        fixed (byte* p = ev.Setup)
            return DecodeSetup(p);
    }

    private static CharacterLook DecodeSetup(byte* ptr)
    {
        var span = new ReadOnlySpan<byte>(ptr, CharacterEditorNative.SetupBytes);
        return span.IndexOfAnyExcept((byte)0) >= 0 ? CharacterLook.DecodeComponent(span) : new CharacterLook();
    }

    internal static void RequireClientSide(string api)
    {
        if (_host.IsDedicatedServer)
            throw new InvalidOperationException($"{api} is client-only and cannot be called on a dedicated server");
    }

    private static string ResolveModId(ulong owner, ModContext? mod)
    {
        if (CallerModIdOverride is { } getModId)
        {
            var id = getModId();
            if (!string.IsNullOrWhiteSpace(id)) return id;
        }
        if (mod is not null && !string.IsNullOrWhiteSpace(mod.Info.Id)) return mod.Info.Id;
        if (ModContext.ModOfOwner(owner) is { Id.Length: > 0 } tracked) return tracked.Id;
        return $"owner-{owner}";
    }

    internal static ulong RequireOwner(string api, Assembly? callerAssembly, out ModContext? mod)
    {
        if (CallerOwnerOverride is { } getOwner)
        {
            mod = ModContext.CurrentMod;
            var testOwner = getOwner();
            if (testOwner == 0)
                throw new InvalidOperationException($"{api}: call it from mod code (character editor state belongs to a mod)");
            return testOwner;
        }

        mod = ModContext.CurrentMod ?? (callerAssembly is not null ? ModAttribution.Calling(api, callerAssembly) : null);
        var owner = mod?.Owner ?? 0;
        if (owner == 0)
            throw new InvalidOperationException($"{api}: call it from mod code (character editor state belongs to a mod)");
        return owner;
    }

    private static void CheckNativeResult(int rc, string capability, string api)
    {
        if (rc == Ok) return;
        switch (rc)
        {
            case ErrRevoked:
                throw new InvalidOperationException("the mod is unloading");
            case ErrUnavailable:
                throw ServiceCaps.Unavailable(capability, $"{api}: kiln.character_editor reported the hook unavailable");
            case ErrInvalidArgument:
                throw new ArgumentException($"{api}: kiln.character_editor rejected the argument as invalid");
            default:
                throw new InvalidOperationException($"{api}: kiln.character_editor failed ({rc})");
        }
    }
}
