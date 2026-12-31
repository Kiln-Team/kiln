// Made by tools/docs-site/snippets.py from docs/kiln/modding/springs.md: do not edit; edit the page or
// tools/docs-site/snippets.json and run python3 -I tools/docs-site/snippets.py
#pragma warning disable CS1591

namespace DocSnippets.docs_modding_springs_3
{
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 290 "docs/kiln/modding/springs.md"
Blocks.Define("ears", new BoneSetBlock
{
    Name = "Elf Ears", Model = "models/elf_ears.glb",
    FollowProportions = true,
    Adjustable = true,
    Bones = new Dictionary<string, BoneRules> { ["horn"] = new() { FollowProportions = false } },
    Springs =
    [
        new SpringBlock { Bone = "ear_L", Omega = 26, Damping = 0.6, Tilt = 10, MaxTilt = 12, MinOffset = new(-0.004f, -0.01f, -0.01f), MaxOffset = new(0.004f, 0.006f, 0.01f) },
        new SpringBlock { Bone = "ear_R", Omega = 26, Inertia = new SpringInertia { Angular = 0.6 } },
    ],
});
foreach (var set in CharacterBones.Sets)
    Log.Info($"{set.DisplayName}: {set.AdjustableBones.Count} bone(s) for sliders, {set.Springs.Count} spring(s)");
#line default
        }
    }
}
