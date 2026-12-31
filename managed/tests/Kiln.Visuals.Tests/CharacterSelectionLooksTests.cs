// SPDX-License-Identifier: MIT
// Tests for main-menu character-selection look display (CharacterSelectionLooks), client last-drawn cache
// (DrawnLookCache), CharacterLookDisplayingEvent, body-colour preview arming, and local Ui.CreateCharacterPreview
// arming (since 0.2.0-dev.33.45).
using Kiln;
using Kiln.TestKit;
using Xunit;

namespace VisualsTests;

[Collection("VisualsRuntime")]
public sealed class CharacterSelectionLooksTests : IDisposable
{
    private const uint ModHead = 0x72000001;
    private const uint ModChest = 0x72000002;
    private const uint ModHair = 0x72000003;
    private const uint MissingPart = 0x72000099;
    private const uint TailItem = 0x72000010;
    private const uint WingsItem = 0x72000011;
    private const uint ModSkinId = 0x72000100;
    private const uint ModEyeId = 0x72000101;
    private const uint ModHairColorId = 0x72000102;
    private static readonly Guid EarsShape = new(11, 0, 0, new byte[8]);
    private static readonly Guid BellyShape = new(12, 0, 0, new byte[8]);

    private readonly string _tempDir = Directory.CreateTempSubdirectory("kiln-drawn-cache-test").FullName;
    private readonly string _cachePath;
    private readonly CharacterEditorTests.FakeEditorHost _host = new() { SelectionSlotsAvailable = true };
    private readonly Dictionary<Guid, (LookOverlayValue? Overlay, long UpdatedUnixMs)> _sidecars = new();
    private readonly Action<IReadOnlyList<PlacedPartDef>> _oldPublish = BodyPlaceCatalog.Publish;
    private long _nowMs = 1_000_000;

    public CharacterSelectionLooksTests()
    {
        _cachePath = Path.Combine(_tempDir, "drawn.json");
        ModLooks.ResetForTests();
        BodyPlaceCatalog.ResetForTests();
        BodyPlaceCatalog.Publish = static _ => { };
        StandInItems.Set([]);
        DrawnLookCache.ResetForTests(_cachePath);
        DrawnLookCache.SidecarReaderOverride = id => _sidecars.TryGetValue(id, out var v) ? v : (null, 0);
        DrawnLookCache.NowUnixMsOverride = () => _nowMs;
        CharacterEditorRuntime.ResetForTests(_host);

        Assert.True(BodyPlaceCatalog.TryRegister(new ModPlace("m", "tail", "m:tail", "Tail", null, LookUnlock.Always), out _));
        Assert.True(BodyPlaceCatalog.TryRegister(new ModPlace("m", "back", "m:back", "Back", null, LookUnlock.Always), out _));
        RegisterPlaced("fox", TailItem, "m:tail");
        RegisterPlaced("wings", WingsItem, "m:back");
        BodyPlaceCatalog.Register(new ModRegion("m", "ears", "m:ears", "Ears", BodyPartSlot.Head, EarsShape));
        BodyPlaceCatalog.Register(new ModRegion("m", "belly", "m:belly", "Belly", BodyPartSlot.Waist, BellyShape));
        BodyPlaceCatalog.RegisterSlotRegions("m", "head", ModHead, ["m:ears"]);

        var hairBase = CharacterCatalog.HairColors.First().Id;
        ModLooks.Register(new ModColor("m", "pale", ModSkinId, "Pale", CharacterColorKind.Skin, new Color(0xCC, 0xBB, 0xAA, 0xFF), default, default, LookUnlock.Always));
        ModLooks.Register(new ModColor("m", "gold", ModEyeId, "Gold", CharacterColorKind.Eyes, new Color(0xFF, 0xD7, 0x00, 0xFF), default, default, LookUnlock.Always));
        ModLooks.Register(new ModColor("m", "crimson", ModHairColorId, "Crimson", CharacterColorKind.Hair, new Color(0xB0, 0x10, 0x10, 0xFF), default, hairBase, LookUnlock.Always));
    }

    public void Dispose()
    {
        StandInItems.Set([]);
        DrawnLookCache.ResetForTests(null);
        CharacterEditorRuntime.ResetForTests(null);
        BodyPlaceCatalog.ResetForTests();
        BodyPlaceCatalog.Publish = _oldPublish;
        ModLooks.ResetForTests();
        try { Directory.Delete(_tempDir, recursive: true); } catch { /* best effort */ }
    }

    private static void RegisterPlaced(string name, uint item, string place) =>
        BodyPlaceCatalog.Register(new ModPlacedPart("m", name, item, place, name,
            new PlacedPartDef(item, BodyPlaceCatalog.NumberOf(place), 0, 0, 0, 0, 0, 0, [new(0, Guid.Empty, 0)], []), []));

    private static byte[] EncodeSetup(CharacterLook look)
    {
        var bytes = new byte[CharacterLook.ComponentSize];
        look.EncodeComponent(bytes);
        return bytes;
    }

    private static CharacterLook BaseLook => CharacterCatalog.Presets.First(p => p.Offered).Look;

    private static void Tick() => CharacterEditorRuntime.OnServiceTick(default);

    [Fact]
    public void Two_slots_with_different_looks_never_leak_and_steady_ticks_do_no_work()
    {
        var id0 = new Guid(1, 0, 0, new byte[8]);
        var id1 = new Guid(2, 0, 0, new byte[8]);
        var hairBase = CharacterCatalog.HairColors.First(c => CharacterCatalog.IsGameColor(c.Id)).Id;
        var beardColor = CharacterCatalog.HairColors.First(c => CharacterCatalog.IsGameColor(c.Id) && c.Id != BaseLook.BeardColor).Id;

        _sidecars[id0] = (new LookOverlayValue
        {
            Hair = ModHair,
            Skin = ModSkinId,
            HairColor = ModHairColorId,
            Parts = new() { [nameof(BodyPartSlot.Head)] = ModHead },
            Places = new() { ["m:tail"] = new LookPlaceValue { Part = TailItem } },
            Shape = LookShapeValue.From(new BodyShape { Height = 1.25f, Proportions = new() { Legs = new(0.8f, 1.3f) } }),
        }, 100);

        _sidecars[id1] = (new LookOverlayValue
        {
            Eyes = ModEyeId,
            BeardColor = beardColor.Value,
            Parts = new() { [nameof(BodyPartSlot.Chest)] = ModChest },
            Places = new() { ["m:back"] = new LookPlaceValue { Part = WingsItem } },
            Regions = ["m:belly"],
            Shape = LookShapeValue.From(BodyShape.Uniform(0.82f)),
        }, 100);

        _host.SelectionSlots.Add(new(0, 3, id0, EncodeSetup(BaseLook)));
        _host.SelectionSlots.Add(new(1, 3, id1, EncodeSetup(BaseLook)));
        _host.SelectionSlotsGen = 1;
        Tick();

        // Slot 0 has its own shape, head+hair, tail, ears region, skin tint, and hair gradient.
        Assert.Equal(1.25f, _host.AppliedSelectionShapes[0].Height);
        Assert.Contains(_host.AppliedSelectionShapes[0].Bones, b => b.Length == 0.8f && b.Thickness == 1.3f);
        var f0 = _host.AppliedSelectionFigures[0];
        Assert.Contains(((uint)VisualSlot.BodyHead, ModHead), f0.Items);
        Assert.Contains(((uint)VisualSlot.Hair, ModHair), f0.Items);
        Assert.DoesNotContain(f0.Items, p => p.Item == ModChest);
        Assert.Equal(TailItem, Assert.Single(f0.Draw!.Parts).Item);
        Assert.Equal([EarsShape], f0.Draw!.Regions);
        Assert.True((f0.Flags & CharacterEditorPartsNative.SlotSkinColor) != 0);
        Assert.Equal(VisualsNative.ColorsData.Keen(new Color(0xCC, 0xBB, 0xAA, 0xFF)), f0.SkinAbgr);
        Assert.True((f0.Flags & CharacterEditorPartsNative.SlotHairGradient) != 0);
        Assert.Equal(hairBase.Value, f0.HairColorId);

        // Slot 1 has its own distinct shape, chest, wings, belly region, eye tint, and beard gradient.
        Assert.Equal(0.82f, _host.AppliedSelectionShapes[1].Height);
        Assert.Empty(_host.AppliedSelectionShapes[1].Bones);
        var f1 = _host.AppliedSelectionFigures[1];
        Assert.Contains(((uint)VisualSlot.BodyChest, ModChest), f1.Items);
        Assert.DoesNotContain(f1.Items, p => p.Item == ModHead);
        Assert.Equal(WingsItem, Assert.Single(f1.Draw!.Parts).Item);
        Assert.Equal([BellyShape], f1.Draw!.Regions);
        Assert.True((f1.Flags & CharacterEditorPartsNative.SlotEyeColor) != 0);
        Assert.Equal(VisualsNative.ColorsData.Keen(new Color(0xFF, 0xD7, 0x00, 0xFF)), f1.EyeAbgr);
        Assert.Equal(0u, f1.Flags & CharacterEditorPartsNative.SlotSkinColor);
        Assert.True((f1.Flags & CharacterEditorPartsNative.SlotBeardGradient) != 0);
        Assert.Equal(beardColor.Value, f1.BeardColorId);

        // Steady ticks with unchanged generation perform zero redundant native updates.
        var shapeCalls = _host.SelectionShapeCalls;
        var figCalls = _host.SelectionFigureCalls;
        for (var i = 0; i < 10; i++) Tick();
        Assert.Equal(shapeCalls, _host.SelectionShapeCalls);
        Assert.Equal(figCalls, _host.SelectionFigureCalls);
    }

    [Fact]
    public void Own_bones_show_in_the_list_and_follow_their_mod()
    {
        BoneCatalog.Reset();
        try
        {
            var id = new Guid(21, 0, 0, new byte[8]);
            _sidecars[id] = (new LookOverlayValue
            {
                Shape = LookShapeValue.From(new BodyShape { OwnBones = new Dictionary<string, BoneAdjustment> { ["elf:head/horn"] = new() { Scale = new(1, 2, 1) } } }),
            }, 100);
            _host.SelectionSlots.Add(new(4, 3, id, EncodeSetup(BaseLook)));
            _host.SelectionSlotsGen = 1;
            Tick();
            Assert.False(_host.AppliedSelectionShapes.ContainsKey(4));   // its mod isn't here (yet)
            BoneEntries.Set("elf", "head", ["ear_L", "horn"]);
            Tick();
            Assert.Equal(103, Assert.Single(_host.AppliedSelectionShapes[4].Own).Joint);
            var calls = _host.SelectionShapeCalls;
            for (var i = 0; i < 5; i++) Tick();
            Assert.Equal(calls, _host.SelectionShapeCalls);
            BoneCatalog.Forget("elf");
            Tick();
            Assert.False(_host.AppliedSelectionShapes.ContainsKey(4));
        }
        finally
        {
            BoneCatalog.Reset();
        }
    }

    [Fact]
    public void Slot_without_a_look_stays_vanilla()
    {
        var idWithLook = new Guid(3, 0, 0, new byte[8]);
        var idVanilla = new Guid(4, 0, 0, new byte[8]);
        _sidecars[idWithLook] = (new LookOverlayValue { Shape = LookShapeValue.From(BodyShape.Uniform(1.2f)) }, 100);

        _host.SelectionSlots.Add(new(0, 3, idWithLook, EncodeSetup(BaseLook)));
        _host.SelectionSlots.Add(new(2, 3, idVanilla, EncodeSetup(BaseLook)));
        _host.SelectionSlotsGen = 1;
        Tick();

        Assert.True(_host.AppliedSelectionShapes.ContainsKey(0));
        Assert.False(_host.AppliedSelectionShapes.ContainsKey(2));
        Assert.False(_host.AppliedSelectionFigures.ContainsKey(2));
        Assert.Equal(1, _host.SelectionShapeCalls);
        Assert.Equal(0, _host.SelectionFigureCalls);
    }

    [Fact]
    public void Look_with_missing_parts_places_or_mods_falls_back_quietly()
    {
        var id = new Guid(5, 0, 0, new byte[8]);
        StandInItems.Set([MissingPart]);
        _sidecars[id] = (new LookOverlayValue
        {
            Hair = MissingPart,
            Skin = 0xDEADBEEFu, // unknown mod colour
            Parts = new()
            {
                [nameof(BodyPartSlot.Head)] = ModHead,
                [nameof(BodyPartSlot.Chest)] = MissingPart,
            },
            Places = new()
            {
                ["unloaded:horns"] = new LookPlaceValue { Part = 0x72000888 },
                ["m:tail"] = new LookPlaceValue { Part = TailItem },
            },
            Regions = ["unloaded:face"],
        }, 100);

        _host.SelectionSlots.Add(new(0, 3, id, EncodeSetup(BaseLook)));
        _host.SelectionSlotsGen = 1;
        Tick();

        var f = _host.AppliedSelectionFigures[0];
        Assert.Equal([((uint)VisualSlot.BodyHead, ModHead)], f.Items);
        Assert.Equal(TailItem, Assert.Single(f.Draw!.Parts).Item);
        Assert.Equal([EarsShape], f.Draw!.Regions);
        Assert.Equal(0u, f.Flags & CharacterEditorPartsNative.SlotSkinColor);
    }

    [Fact]
    public void Leaving_main_menu_into_world_and_returning_clears_and_reloads()
    {
        var id = new Guid(6, 0, 0, new byte[8]);
        _sidecars[id] = (new LookOverlayValue { Shape = LookShapeValue.From(BodyShape.Uniform(1.15f)) }, 100);
        _host.SelectionSlots.Add(new(0, 3, id, EncodeSetup(BaseLook)));
        _host.SelectedMenuSlot = 0;
        _host.SelectionSlotsGen = 1;
        Tick();

        Assert.Equal(1.15f, _host.AppliedSelectionShapes[0].Height);
        Assert.Equal(id, CharacterSelectionLooks.LastSelectedGuid);

        // Enter world: clears everything immediately and stops polling selection slots.
        _host.ClientWorldSession = 1;
        _host.LocalPlayer = new EntityId(42);
        Tick();
        Assert.Empty(_host.AppliedSelectionShapes);
        Assert.Empty(_host.AppliedSelectionFigures);
        Assert.Equal(1, _host.SelectionShapesCleared);
        Assert.Equal(1, _host.SelectionFiguresCleared);

        // Barber updated the sidecar while in world.
        _sidecars[id] = (new LookOverlayValue { Shape = LookShapeValue.From(BodyShape.Uniform(1.35f)) }, 200);

        // Return to main menu: reloads updated sidecar even if generation stayed the same.
        _host.InGameOverride = false;
        _host.LocalPlayer = EntityId.None;
        Assert.Equal(1u, _host.ClientWorldSession);
        Tick();
        Assert.Equal(1.35f, _host.AppliedSelectionShapes[0].Height);
    }

    [Fact]
    public void Last_removed_figure_retries_cleanup_until_the_game_has_released_it()
    {
        var id = Guid.NewGuid();
        _sidecars[id] = (new LookOverlayValue { Hair = ModHair }, 100);
        _host.SelectionSlots.Add(new(1, 4, id, EncodeSetup(BaseLook)));
        _host.SelectionSlotsGen = 1;
        Tick();
        Assert.Single(_host.AppliedSelectionFigures);
        _host.SelectionCleanupPending = true;
        _host.SelectionSlots.Clear();
        _host.SelectionSlotsGen++;
        Tick();
        _host.SelectionCleanupPending = false;
        Tick();
        Tick();
        Assert.Equal(1, _host.SelectionFiguresCleared);
    }

    [Theory]
    [InlineData(2)]
    [InlineData(ushort.MaxValue)]
    [InlineData(3)]
    public void World_entry_uses_the_final_selection_or_skips_the_cache(int finalSelection)
    {
        var oldId = Guid.NewGuid();
        var picked = Guid.NewGuid();
        _host.SelectionSlots.Add(new(1, 4, oldId, EncodeSetup(BaseLook)));
        _host.SelectionSlots.Add(new(2, 4, picked, EncodeSetup(BaseLook)));
        _host.SelectedMenuSlot = 1;
        _host.SelectionSlotsGen = 1;
        Tick();

        // No menu service tick between the last UI update and first world tick.
        _host.SelectedMenuSlot = (ushort)finalSelection;
        _host.SelectionSlotsGen++;
        _host.ClientWorldSession = 1;
        _host.LocalPlayer = new EntityId(12);
        _host.OwnShape = BodyShape.Uniform(1.27f);
        Tick();
        Assert.Null(DrawnLookCache.TryGet(oldId));
        Assert.Equal(finalSelection == 2, DrawnLookCache.TryGet(picked) is not null);
    }

    [Fact]
    public void A_replacement_with_the_same_look_gets_a_new_display_key()
    {
        var first = Guid.NewGuid();
        var second = Guid.NewGuid();
        _sidecars[first] = _sidecars[second] = (new LookOverlayValue
        {
            Shape = LookShapeValue.From(BodyShape.Uniform(1.21f)),
            Parts = new() { [nameof(BodyPartSlot.Head)] = ModHead },
        }, 100);
        _host.SelectionSlots.Add(new(0x101, 4, first, EncodeSetup(BaseLook), 7));
        _host.SelectionSlotsGen = 1;
        Tick();
        Assert.True(_host.AppliedSelectionFigures.ContainsKey(7));
        _host.SelectionSlots[0] = new(0x101, 4, second, EncodeSetup(BaseLook), 9);
        _host.SelectionSlotsGen++;
        Tick();
        Assert.Equal((ushort)9, Assert.Single(_host.AppliedSelectionFigures).Key);
        Assert.Equal((ushort)9, Assert.Single(_host.AppliedSelectionShapes).Key);
    }

    [Fact]
    public void Deleted_and_newly_created_character_in_same_slot_never_inherits_old_look()
    {
        var oldId = new Guid(7, 0, 0, new byte[8]);
        var newId = new Guid(8, 0, 0, new byte[8]);
        _sidecars[oldId] = (new LookOverlayValue
        {
            Parts = new() { [nameof(BodyPartSlot.Head)] = ModHead },
            Shape = LookShapeValue.From(BodyShape.Uniform(1.3f)),
        }, 100);

        _host.SelectionSlots.Add(new(0, 3, oldId, EncodeSetup(BaseLook)));
        _host.SelectionSlotsGen = 1;
        Tick();
        Assert.Equal(1.3f, _host.AppliedSelectionShapes[0].Height);
        Assert.True(_host.AppliedSelectionFigures.ContainsKey(0));

        // Delete character: slot 0 disappears -> cleared.
        _host.SelectionSlots.Clear();
        _host.SelectionSlotsGen = 2;
        Tick();
        Assert.False(_host.AppliedSelectionShapes.ContainsKey(0));
        Assert.False(_host.AppliedSelectionFigures.ContainsKey(0));

        // New vanilla character created in slot 0 -> stays vanilla.
        _host.SelectionSlots.Add(new(0, 3, newId, EncodeSetup(BaseLook)));
        _host.SelectionSlotsGen = 3;
        Tick();
        Assert.False(_host.AppliedSelectionShapes.ContainsKey(0));
        Assert.False(_host.AppliedSelectionFigures.ContainsKey(0));

        // Direct in-place swap from dressed oldId -> fresh newId also clears old look.
        _host.SelectionSlots[0] = new(0, 3, oldId, EncodeSetup(BaseLook));
        _host.SelectionSlotsGen = 4;
        Tick();
        Assert.Equal(1.3f, _host.AppliedSelectionShapes[0].Height);
        _host.SelectionSlots[0] = new(0, 3, newId, EncodeSetup(BaseLook));
        _host.SelectionSlotsGen = 5;
        Tick();
        Assert.False(_host.AppliedSelectionShapes.ContainsKey(0));
        Assert.False(_host.AppliedSelectionFigures.ContainsKey(0));
    }

    [Fact]
    public void Character_never_in_world_is_dressed_by_CharacterLookDisplayingEvent_display_only()
    {
        var freshId = new Guid(9, 0, 0, new byte[8]);
        var eventCount = 0;
        Guid seenId = Guid.Empty;
        CharacterDisplayPlace seenPlace = default;
        string? seenName = null;

        using var sub = Events.On<CharacterLookDisplayingEvent>(e =>
        {
            eventCount++;
            seenId = e.CharacterId;
            seenPlace = e.Place;
            seenName = e.DisplayName;
            Assert.Throws<ArgumentNullException>(() => e.Look = null!);
            e.Look = e.Look
                .WithPart(BodyPartSlot.Head, new(ModHead))
                .WithPlace("m:tail", new PlacedPart(new(TailItem)))
                with { Shape = BodyShape.Uniform(1.28f) };
        });

        _host.SelectionSlots.Add(new(0, 3, freshId, EncodeSetup(BaseLook)));
        _host.SelectionSlotsGen = 1;
        Tick();

        Assert.Equal(1, eventCount);
        Assert.Equal(freshId, seenId);
        Assert.Equal(CharacterDisplayPlace.CharacterList, seenPlace);
        Assert.False(string.IsNullOrWhiteSpace(seenName));

        // Display got the handler's look:
        Assert.Equal(1.28f, _host.AppliedSelectionShapes[0].Height);
        var f = _host.AppliedSelectionFigures[0];
        Assert.Contains(((uint)VisualSlot.BodyHead, ModHead), f.Items);
        Assert.Equal(TailItem, Assert.Single(f.Draw!.Parts).Item);

        // Display-only: NEVER saved to sidecar or drawn.json!
        DrawnLookCache.FlushPendingForTests();
        Assert.Null(DrawnLookCache.TryGet(freshId));
        Assert.Equal(0, DrawnLookCache.WriteCount);
        Assert.False(File.Exists(_cachePath));
        Assert.Empty(_host.SavedOverlays);

        // Never re-raised on unchanged frames!
        for (var i = 0; i < 10; i++) Tick();
        Assert.Equal(1, eventCount);

        // Padding in the game's component is outside the look.
        _host.SelectionSlots[0].Setup44[^1] = 1;
        _host.SelectionSlotsGen++;
        Tick();
        Assert.Equal(1, eventCount);

        // Re-raised when slot's look changes (e.g. different setup in save slot).
        var otherPreset = CharacterCatalog.Presets.Where(p => p.Offered && p.Id != BaseLook.Preset).First().Look;
        _host.SelectionSlots[0] = new(0, 3, freshId, EncodeSetup(otherPreset));
        _host.SelectionSlotsGen++;
        Tick();
        Assert.Equal(2, eventCount);
    }

    public sealed class BodyChoice
    {
        public bool Off;
    }

    private ModContext Mod(string id) => new(new ModInfo(id, id, "1.0.0", _tempDir), new Logger(1), _tempDir);

    [Fact]
    public void Carried_choices_belong_to_the_calling_mod_and_the_original_picture()
    {
        var root = KilnPaths.Root;
        var outer = ModContext.CurrentMod;
        var bodies = Mod("bodies");
        var other = Mod("other");
        try
        {
            KilnPaths.Root = _tempDir;
            DrawnLookCache.SidecarReaderOverride = null;
            var id = Guid.NewGuid();
            var path = CharacterSidecar.PathOf(id);
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            // No Kiln look layer. Both mods use the same key, and only one has a private key.
            File.WriteAllText(path, """{"mods":{"bodies":{"choice":{"Off":true}},"other":{"choice":{"Off":false},"private":"other"}}}""");
            CharacterLookDisplayingEvent? first = null, second = null;
            BodyChoice? a = null, b = null;
            bool? sawPrivate = null;
            ModContext.CurrentMod = bodies;
            using var one = Events.On<CharacterLookDisplayingEvent>(e =>
            {
                // A second read, even from the first handler, would now see different data.
                CharacterSidecar.Forget();
                File.WriteAllText(path, "{}");
                if (e.TryGetCarried<BodyChoice>("choice", out a)) first = e;
                sawPrivate = e.TryGetCarried<string>("private", out _);
            });
            ModContext.CurrentMod = other;
            using var two = Events.On<CharacterLookDisplayingEvent>(e =>
            {
                if (e.TryGetCarried<BodyChoice>("choice", out b)) second = e;
            });
            ModContext.CurrentMod = null;
            _host.SelectionSlots.Add(new(0, 3, id, EncodeSetup(BaseLook)));
            _host.SelectionSlotsGen++;
            Tick();
            Assert.NotNull(first);
            Assert.Same(first, second);
            Assert.False(sawPrivate);
            Assert.NotNull(a);
            Assert.True(a.Off);
            Assert.NotNull(b);
            Assert.False(b.Off);

            a.Off = false;
            ModContext.CurrentMod = bodies;
            Assert.True(first.TryGetCarried<BodyChoice>("choice", out var again));
            Assert.True(again.Off);
            Assert.False(first.TryGetCarried<string>("choice", out var wrong));
            Assert.Null(wrong);
            Assert.False(first.TryGetCarried<string>("missing", out _));
            Assert.Throws<ArgumentException>(() => first.TryGetCarried<string>(new string('x', 201), out _));
            Assert.Throws<ArgumentException>(() => first.TryGetCarried<string>("mod-values.world.v1", out _));
            ModContext.CurrentMod = other;
            Assert.True(first.TryGetCarried<string>("private", out var own));
            Assert.Equal("other", own);
            ModContext.CurrentMod = null;
            LateCalls.LateCall(other, () => Assert.True(first.TryGetCarried<string>("private", out _)),
                LateCallShapes.OnTick, refused: static _ => false);
            LateCalls.LateCall(other, () => Assert.False(first.TryGetCarried<string>("private", out _)),
                LateCallShapes.NullUnderFlow, refused: static _ => false);
            Assert.Equal("{}", File.ReadAllText(path));
        }
        finally
        {
            ModContext.CurrentMod = outer;
            bodies.Retire();
            other.Retire();
            CharacterSidecar.Forget();
            KilnPaths.Root = root;
        }
    }

    [Theory]
    [InlineData(null)]
    [InlineData("{broken")]
    [InlineData("""{"mods":{"other":{"choice":"off"}}}""")]
    public void No_carried_choice_still_allows_the_mod_to_dress_a_character(string? contents)
    {
        var root = KilnPaths.Root;
        var outer = ModContext.CurrentMod;
        var bodies = Mod("bodies");
        try
        {
            KilnPaths.Root = _tempDir;
            DrawnLookCache.SidecarReaderOverride = null;
            var id = Guid.NewGuid();
            var path = CharacterSidecar.PathOf(id);
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            if (contents is not null) File.WriteAllText(path, contents);
            ModContext.CurrentMod = bodies;
            using var sub = Events.On<CharacterLookDisplayingEvent>(e =>
            {
                if (!e.TryGetCarried<string>("choice", out var choice) && choice is null)
                    e.Look = e.Look with { Shape = BodyShape.Uniform(1.1f) };
            });
            ModContext.CurrentMod = null;
            _host.SelectionSlots.Add(new(0, 3, id, EncodeSetup(BaseLook)));
            _host.SelectionSlotsGen++;
            Tick();
            Assert.Equal(1.1f, _host.AppliedSelectionShapes[0].Height);
            Assert.Equal(contents, File.Exists(path) ? File.ReadAllText(path) : null);
        }
        finally
        {
            ModContext.CurrentMod = outer;
            bodies.Retire();
            CharacterSidecar.Forget();
            KilnPaths.Root = root;
        }
    }

    [Fact]
    public void Picture_only_shape_edits_keep_cached_tints_and_hidden_styles_and_a_reset_beats_an_old_save()
    {
        var id = Guid.NewGuid();
        _sidecars[id] = (new LookOverlayValue { Hair = ModHair }, _nowMs - 1);
        _host.LocalPlayer = new EntityId(42);
        _host.Worn = new(new Dictionary<uint, uint> { [(uint)VisualSlot.Hair] = 0, [(uint)VisualSlot.Beard] = 0 }, null);
        _host.BodyColors = new DrawnBodyColors(0xFF123456u, null, null, 0, 0);
        DrawnLookCache.Record(id, DrawnLookCache.Capture(_host, _host.LocalPlayer));
        using var sub = Events.On<CharacterLookDisplayingEvent>(e => e.Look = e.Look with { Shape = BodyShape.Uniform(1.2f) });
        _host.SelectionSlots.Add(new(1, 4, id, EncodeSetup(BaseLook)));
        _host.SelectionSlotsGen = 1;
        Tick();
        var shown = _host.AppliedSelectionFigures[1];
        Assert.Equal(0xFF123456u, shown.SkinAbgr);
        Assert.Contains(((uint)VisualSlot.Hair, 0u), shown.Items);
        Assert.Contains(((uint)VisualSlot.Beard, 0u), shown.Items);
        DrawnLookCache.Record(id, new());
        DrawnLookCache.ResetForTests(_cachePath);
        DrawnLookCache.SidecarReaderOverride = key => _sidecars[key];
        Assert.Null(DrawnLookCache.ResolveForDisplay(id).Overlay);
    }

    [Fact]
    public void DrawnLookCache_captures_joined_client_writes_once_per_change_and_ignores_corrupt_file()
    {
        var charId = new Guid(10, 0, 0, new byte[8]);
        var hairGrad = CharacterCatalog.HairColors.First().Id.Value;

        // Pick character in main menu, then enter a remote server world (ServerCharacters / no sidecar).
        _host.SelectionSlots.Add(new(0, 3, charId, EncodeSetup(BaseLook)));
        _host.SelectedMenuSlot = 0;
        _host.SelectionSlotsGen = 1;
        Tick();

        _host.IsHosting = false;
        _host.ClientWorldSession = 7;
        _host.LocalPlayer = new EntityId(55);
        _host.OwnShape = new BodyShape { Height = 1.18f, Proportions = new() { Head = new(1.1f, 1.2f) } };
        _host.Worn = new(
            new Dictionary<uint, uint>
            {
                [(uint)VisualSlot.BodyHead] = ModHead,
                [(uint)VisualSlot.Hair] = ModHair,
            },
            new PlacedDraw([new(BodyPlaceCatalog.NumberOf("m:tail"), TailItem, 0, 0, 0, 0)], [BellyShape]));
        _host.BodyColors = new DrawnBodyColors(0xFFAABBCCu, null, 0xFF112233u, hairGrad, 0);

        DrawnLookCache.NotifyChanged();
        Tick();
        DrawnLookCache.FlushPendingForTests();
        Assert.Equal(1, DrawnLookCache.WriteCount);
        Assert.True(File.Exists(_cachePath));

        // Verify file has NO player name and is small JSON.
        var json = File.ReadAllText(_cachePath);
        Assert.DoesNotContain("playerName", json, StringComparison.OrdinalIgnoreCase);

        // Repeated identical notifications/ticks must NOT write again ("at most once per change").
        for (var i = 0; i < 5; i++)
        {
            DrawnLookCache.NotifyChanged();
            Tick();
        }
        DrawnLookCache.FlushPendingForTests();
        Assert.Equal(1, DrawnLookCache.WriteCount);

        // A real change triggers exactly one more background write.
        _nowMs += 5000;
        _host.OwnShape = BodyShape.Uniform(1.30f);
        DrawnLookCache.NotifyChanged();
        Tick();
        DrawnLookCache.FlushPendingForTests();
        Assert.Equal(2, DrawnLookCache.WriteCount);

        // Reload cache from disk and return to main menu: character list draws cached look!
        DrawnLookCache.ResetForTests(_cachePath);
        DrawnLookCache.SidecarReaderOverride = id => _sidecars.TryGetValue(id, out var v) ? v : (null, 0);
        _host.ClientWorldSession = 0;
        _host.LocalPlayer = EntityId.None;
        Tick();

        Assert.Equal(1.30f, _host.AppliedSelectionShapes[0].Height);
        var fig = _host.AppliedSelectionFigures[0];
        Assert.Contains(((uint)VisualSlot.BodyHead, ModHead), fig.Items);
        Assert.Contains(((uint)VisualSlot.Hair, ModHair), fig.Items);
        Assert.Equal(TailItem, Assert.Single(fig.Draw!.Parts).Item);
        Assert.Contains(BellyShape, fig.Draw!.Regions);
        Assert.True((fig.Flags & CharacterEditorPartsNative.SlotSkinColor) != 0);
        Assert.Equal(0xFFAABBCCu, fig.SkinAbgr);
        Assert.True((fig.Flags & CharacterEditorPartsNative.SlotEyeColor) != 0);
        Assert.Equal(0xFF112233u, fig.EyeAbgr);
        Assert.True((fig.Flags & CharacterEditorPartsNative.SlotHairGradient) != 0);
        Assert.Equal(hairGrad, fig.HairColorId);

        // Newer sidecar beats older drawn.json; older sidecar loses to newer drawn.json.
        _sidecars[charId] = (new LookOverlayValue { Shape = LookShapeValue.From(BodyShape.Uniform(0.75f)) }, _nowMs - 1000);
        Assert.Equal(1.30f, DrawnLookCache.ResolveForDisplay(charId).Overlay!.ShapeOf().Height);
        _sidecars[charId] = (new LookOverlayValue { Shape = LookShapeValue.From(BodyShape.Uniform(0.75f)) }, _nowMs);
        Assert.Equal(0.75f, DrawnLookCache.ResolveForDisplay(charId).Overlay!.ShapeOf().Height);

        // Corrupt drawn.json is ignored quietly without throwing.
        File.WriteAllText(_cachePath, "{ this is truncated garbage");
        DrawnLookCache.ResetForTests(_cachePath);
        Assert.Null(DrawnLookCache.TryGet(charId));
    }

    [Fact]
    public void Local_UiCharacterPreview_arms_shape_and_parts_while_hud_is_closed()
    {
        _host.ClientWorldSession = 1;
        _host.LocalPlayer = new EntityId(10);
        _host.OwnShape = BodyShape.Uniform(1.22f);
        _host.Worn = new(new Dictionary<uint, uint> { [(uint)VisualSlot.BodyHead] = ModHead }, null);
        CharacterEditorParts.WornMayHaveChanged(any: true);

        // HUD closed, no local preview -> neither shape nor parts armed.
        CharacterEditorRuntime.OnUiFrame(HudScreen.InGame);
        Assert.Empty(_host.PreviewShapes);
        Assert.Empty(_host.PreviewParts);

        // Open local UiCharacterPreview while HUD stays closed -> both arm Own!
        _host.HasLocalPreview = true;
        CharacterEditorRuntime.OnUiFrame(HudScreen.InGame);
        Assert.Equal(1.22f, Assert.Single(_host.PreviewShapes).Height);
        Assert.Equal(new EntityId(10), Assert.Single(_host.PreviewParts).Own);

        // Dispose local UiCharacterPreview -> both disarm cleanly!
        _host.HasLocalPreview = false;
        CharacterEditorRuntime.OnUiFrame(HudScreen.InGame);
        Assert.True(_host.PreviewShapes[^1].IsGame);
        Assert.True(_host.PreviewParts[^1].IsGame);
    }
}
