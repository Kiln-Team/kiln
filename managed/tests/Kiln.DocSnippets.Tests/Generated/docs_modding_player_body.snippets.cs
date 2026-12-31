// Made by tools/docs-site/snippets.py from docs/kiln/modding/player-body.md: do not edit; edit the page or
// tools/docs-site/snippets.json and run python3 -I tools/docs-site/snippets.py
#pragma warning disable CS1591

namespace DocSnippets.docs_modding_player_body_1
{
    using static DocSnippets.docs_modding_player_body_1.Stubs;
    internal static class Stubs
    {
        public static Player player => default!;
    }
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 51 "docs/kiln/modding/player-body.md"
BodyPlaces.Set(player.Entity, "my-mod:back", "my-mod:fin");             // worn from now on, saved with the character
foreach (var (place, part) in BodyPlaces.Of(player.Entity))
    Log.Info($"{place.DisplayName}: {part.DisplayName}");

BodyRegions.Hide(player.Entity, "my-mod:human-ears");                   // a region of the game's body, with no part at all
foreach (var hidden in BodyRegions.HiddenOn(player.Entity)) Log.Info(hidden.DisplayName);

CharacterBones.SetPlace(player.Entity, "fin-up", 0.5f);                 // a clip held half way: any value of yours can drive it
var playing = CharacterBones.Playing(player.Entity);

var shape = CharacterBody.Of(player.Entity) ?? BodyShape.Normal;        // keep the height somebody else set
CharacterBody.Set(player.Entity, shape with { Proportions = new() { Legs = new(Length: 1.15f) } });

BodyPlaces.Clear(player.Entity, "my-mod:back");                         // and back again
BodyRegions.Show(player.Entity, "my-mod:human-ears");
CharacterBones.Stop(player.Entity, "fin-up");
CharacterBody.Set(player.Entity, shape with { Proportions = null });
#line default
        }
    }
}

namespace DocSnippets.docs_modding_player_body_2
{
    public sealed partial class Snippet : Mod
    {
#line 89 "docs/kiln/modding/player-body.md"
private IDisposable? _elfTab;

[Subscribe]
private void EditorOpened(CharacterEditorOpenedEvent e) => ShowElfTab();

[Subscribe]
private void DraftReset(CharacterEditorDraftResetEvent e) => ShowElfTab();     // the sliders go back with the draft

private void ShowElfTab()
{
    if (!CharacterEditor.NativeTabsAvailable || CharacterEditor.CurrentLook is not { } look) return;
    float Size(string bone) => look.Shape.OwnBones.TryGetValue(bone, out var a) ? a.Scale.Y : 1f;

    _elfTab = CharacterEditor.SetTab(new EditorTab("elf", "Elf",
    [
        new EditorSliderRow("ears", "Ear Length", 0.6f, 1.8f, Size("my-mod:elf/ear_L"),
            OnChange: v => Adjust(new() { Scale = new(1, v, 1) }, "my-mod:elf/ear_L", "my-mod:elf/ear_R")),
        new EditorSliderRow("horns", "Horn Size", 0.5f, 2f, Size("my-mod:elf/horn_L"),
            OnChange: v => Adjust(new() { Scale = new(v, v, v) }, "my-mod:elf/horn_L", "my-mod:elf/horn_R")),
    ], CharacterEditorShow.Both, Camera: CharacterEditorCamera.Head));
}

private static void Adjust(BoneAdjustment change, params string[] names)
{
    if (!CharacterEditor.Available || CharacterEditor.CurrentLook is not { } look) return;
    var bones = new Dictionary<string, BoneAdjustment>(look.Shape.OwnBones);   // the other sliders and mods keep theirs
    foreach (var name in names) bones[name] = change;
    CharacterEditor.SetDraft(look with { Shape = look.Shape with { OwnBones = bones } });
}
#line default
    }
}

namespace DocSnippets.docs_modding_player_body_3
{
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 167 "docs/kiln/modding/player-body.md"
var parts = Capabilities.Is(BodyPlaces.Capability);                     // parts in places
var regions = Capabilities.Is(BodyRegions.Capability);                  // hidden regions
var bones = Capabilities.Is(CharacterBones.OwnBonesCapability);         // bones of mods' own
var layer = Capabilities.Is(CharacterBones.LayerCapability);            // clips and turns on the player's bones
var sizes = Capabilities.Is(CharacterBody.ProportionsCapability);       // proportions
if (!parts) Log.Info(Capabilities.Why(BodyPlaces.Capability));          // the reason, for your log
#line default
        }
    }
}

namespace DocSnippets.docs_modding_player_body_4
{
    using static DocSnippets.docs_modding_player_body_4.Stubs;
    internal static class Stubs
    {
        public static Player player => default!;
    }
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 187 "docs/kiln/modding/player-body.md"
var holster = new PlayerAttachment("j15_Chest", EquipmentSlot.RangedWeapon)
{
    Offset = new System.Numerics.Vector3(0.08f, 0, -0.18f),
    Rotation = System.Numerics.Quaternion.CreateFromAxisAngle(System.Numerics.Vector3.UnitZ, 0.7f),
    Scale = 0.9f, HideWhenDrawn = true, HideOriginal = true
};
PlayerAttachments.Set(player.Entity, "my-mod:back", holster);
if (PlayerAttachments.Of(player.Entity, "my-mod:back") is { } current)
    Log.Info(current.DisplayName);
#line default
        }
    }
}

namespace DocSnippets.docs_modding_player_body_5
{
    using static DocSnippets.docs_modding_player_body_5.Stubs;
    internal static class Stubs
    {
        public static Player player => default!;
        public static float radians => default!;
        public static bool doingTrick => default!;
    }
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 229 "docs/kiln/modding/player-body.md"
var roll = System.Numerics.Quaternion.CreateFromAxisAngle(System.Numerics.Vector3.UnitZ, radians);
if (doingTrick)
    GliderWing.Set(player.Entity, roll);
else
    GliderWing.Clear(player.Entity);
var lastTurn = GliderWing.Of(player.Entity);
#line default
        }
    }
}

namespace DocSnippets.docs_modding_player_body_6
{
    using static DocSnippets.docs_modding_player_body_6.Stubs;
    internal static class Stubs
    {
        public static Player player => default!;
        public static bool castingStarted => default!;
        public static bool interrupted => default!;
    }
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 252 "docs/kiln/modding/player-body.md"
if (castingStarted)
    CharacterBones.Play(player.Entity, "cast", new() { Fade = 0.08f });
if (interrupted)
    CharacterBones.Stop(player.Entity, "cast", 0.1f);
var clips = CharacterBones.Playing(player.Entity);
#line default
        }
    }
}
