// Made by tools/docs-site/snippets.py from docs/kiln/modding/building-input.md: do not edit; edit the page or
// tools/docs-site/snippets.json and run python3 -I tools/docs-site/snippets.py
#pragma warning disable CS1591

namespace DocSnippets.docs_modding_building_input_1
{
    using System.Numerics;
    using Kiln;
    using static DocSnippets.docs_modding_building_input_1.Stubs;
    internal static class Stubs
    {
        public static ItemId roughWoodBlock => default!;
        public static WorldPosition at => default!;
    }
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 13 "docs/kiln/modding/building-input.md"



if (!BuildingInput.Available) { Log.Info(Capabilities.Why(BuildingInput.Capability)); return; }
var r = BuildingInput.Select(roughWoodBlock, slot: 0);
if (!r.Ok) { Log.Info(r.Reason!); return; }
while (r.Request!.State is BuildingInputState.Queued or BuildingInputState.Pressed) await Client.NextTick();
r = BuildingInput.Place(at, Quaternion.Identity);
#line default
        }
    }
}

namespace DocSnippets.docs_modding_building_input_2
{
    using static DocSnippets.docs_modding_building_input_2.Stubs;
    internal static class Stubs
    {
        public static ItemId palmWoodBlock => default!;
        public static ItemId wallShape => default!;
    }
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 83 "docs/kiln/modding/building-input.md"
if (!BuildMaterials.Available || !BuildingInput.Available) return;   // Capabilities.Why(BuildMaterials.Capability) says why
BuildMaterials.Add(BuildShapeKind.Wall, palmWoodBlock);
var r = BuildingInput.Select(wallShape, slot: 0, material: palmWoodBlock);
if (!r.Ok) Log.Info(r.Reason!);
#line default
        }
    }
}

namespace DocSnippets.docs_modding_building_input_3
{
    using static DocSnippets.docs_modding_building_input_3.Stubs;
    internal static class Stubs
    {
        public static ItemId material => default!;
        public static EntityId player => default!;
    }
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 123 "docs/kiln/modding/building-input.md"
// on the server (or the host), when your mod's client asks for it; `material` is the item the player chose in your mod
var catalog = await Content.LoadVoxelMaterialsAsync();
var chosen = catalog.FirstOrDefault(m => m.PlacingItems.Contains(material));
if (chosen is null || !HammerMaterials.Available) return;
var r = HammerMaterials.Set(player, chosen.CellId);   // until HammerMaterials.Clear(player)
if (!r.Ok) Log.Info(r.Reason!);
#line default
        }
    }
}

namespace DocSnippets.docs_modding_building_input_4
{
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 137 "docs/kiln/modding/building-input.md"
Blocks.Define("cold-walls", new BuildingMaterialPoolBlock
{
    Name = "Cold Walls",
    Materials = [new(GameMaterial: "WoodRough"), new(GameMaterial: "StoneRough")],
});
Blocks.Define("cold-wall", new BlueprintBlock { Name = "Cold Wall", Cells = [["########"], ["########"]], MaterialPool = "cold-walls" });
#line default
        }
    }
}
