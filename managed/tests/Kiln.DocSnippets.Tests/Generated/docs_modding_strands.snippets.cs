// Made by tools/docs-site/snippets.py from docs/kiln/modding/strands.md: do not edit; edit the page or
// tools/docs-site/snippets.json and run python3 -I tools/docs-site/snippets.py
#pragma warning disable CS1591

namespace DocSnippets.docs_modding_strands_1
{
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 364 "docs/kiln/modding/strands.md"
Blocks.Define("long_beard", new BoneSetBlock
{
    Model = "models/beard.glb",
    Strands =
    [
        new StrandBlock { RootJoint = "outer_L_00", TipJoint = "outer_L_09", Preset = "beard" },
        new StrandBlock { RootJoint = "inner_L_00", TipJoint = "inner_L_09", Preset = "beard" },
        new StrandBlock // this one shows how to change fields
        {
            RootJoint = "centre_00", TipJoint = "centre_09", Preset = "beard",
            BendStiffness = new StrandCurve(14, 10, 6), Wind = 0.4, Colliders = StrandColliders.Body,
        },
        new StrandBlock { RootJoint = "inner_R_00", TipJoint = "inner_R_09", Preset = "beard" },
        new StrandBlock { RootJoint = "outer_R_00", TipJoint = "outer_R_09", Preset = "beard" },
    ],
});
Blocks.Define("long_locks", new BeardBlock
{
    Name = "Long Locks",
    Look = new WornLook { Model = "models/beard.glb", Bones = "long_beard" },
});
#line default
        }
    }
}
