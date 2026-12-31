// Made by tools/docs-site/snippets.py from docs/kiln/modding/materials.md: do not edit; edit the page or
// tools/docs-site/snippets.json and run python3 -I tools/docs-site/snippets.py
#pragma warning disable CS1591

namespace DocSnippets.docs_modding_materials_2
{
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 113 "docs/kiln/modding/materials.md"
Blocks.Define("coat-cloth", new MaterialBlock { Kind = MaterialKind.Cloth, Albedo = "textures/coat.png", TintMask = "textures/coat_mask.png" });
Blocks.Define("coat", new CosmeticBlock
{
    Name = "Coat", Slot = CosmeticSlot.UpperBody, Dyes = true,
    Look = new WornLook { Model = "models/coat.glb", Materials = { ["*"] = "coat-cloth" } },
});
#line default
        }
    }
}

namespace DocSnippets.docs_modding_materials_3
{
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 169 "docs/kiln/modding/materials.md"
Blocks.Define("strands", new MaterialBlock
{
    Kind = MaterialKind.Dithered, Albedo = "textures/strands.png", Normal = "textures/strands_n.png", Roughness = 0.45f,
    Gradient = true, Anisotropy = new() { Map = "textures/strands_d.png", Strength = 0.5f },
    DoubleSided = true, FlipBackNormals = false,
});
Blocks.Define("long-braid", new HairBlock { Name = "Long Braid", Look = new WornLook { Model = "models/braid.glb", Materials = { ["*"] = "strands" } } });
#line default
        }
    }
}

namespace DocSnippets.docs_modding_materials_5
{
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 364 "docs/kiln/modding/materials.md"
Blocks.Define("woven_cloth", new MaterialBlock
{
    Kind = MaterialKind.Cloth,
    Tint = "#2a2f3a",
    Detail = new MaterialDetailBlock { Normal = "textures/weave_n.png", Occlusion = "textures/weave_ao.png", UvScale = 8 },
});

Blocks.Define("frosted_steel", new MaterialBlock
{
    Kind = MaterialKind.Metal,
    Albedo = "textures/steel.png",
    Normal = "textures/steel_n.png",
    MetallicRoughness = "textures/steel_mr.png",
    Height = "textures/steel_h.png",
    SecondLayer = new MaterialLayerBlock
    {
        Blend = new MaterialBlendBlock { Map = "textures/frost_mask.png", HeightRange = 0.35f },
        Tint = "#d8ecff",
        Roughness = 0.85f,
        Metallic = 0f,
    },
});
#line default
        }
    }
}

namespace DocSnippets.docs_modding_materials_6
{
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 650 "docs/kiln/modding/materials.md"
var plate = Blocks.Define("rusty_plate", new MaterialBlock
{
    Kind = MaterialKind.Metal,
    Albedo = "textures/plate.png",
    Shader = "surfaces/build/painted_rust.spv",
    ShaderConstants = [2f, 0.5f],
    Pictures = ["textures/rust.png", new MaterialPicture("textures/noise.png", Color: false)],
});
#line default
        }
    }
}

namespace DocSnippets.docs_modding_materials_7
{
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 780 "docs/kiln/modding/materials.md"
Blocks.Define("burning_blade", new MaterialBlock
{
    Kind = MaterialKind.Metal,
    Albedo = "textures/steel.png",
    Normal = "textures/steel_n.png",
    MetallicRoughness = "textures/steel_mr.png",
    Tint = "#9fdcff",
    AlphaTest = true,
    Shader = "surfaces/build/burning_blade.spv",
    ShaderConstants = [1.05f, 0.8f, 4f, 12f],
    Pictures = ["textures/runes.png", new MaterialPicture("textures/burn_noise.png", Color: false)],
});
#line default
        }
    }
}
