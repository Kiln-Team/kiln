// Made by tools/docs-site/snippets.py from docs/kiln/modding/world-blocks.md: do not edit; edit the page or
// tools/docs-site/snippets.json and run python3 -I tools/docs-site/snippets.py
#pragma warning disable CS1591

namespace DocSnippets.docs_modding_world_blocks_5
{
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 139 "docs/kiln/modding/world-blocks.md"
Blocks.Define("oak-table", new PropBlock
{
    Name = "Oak Table",
    Description = "A sturdy oak table.",
    Texts = new Dictionary<string, ItemTexts>
    {
        ["fr"] = new() { Name = "Table en chêne", Description = "Une table en chêne solide." },
        ["de"] = new() { Name = "Eichentisch" },
    },
    Visual = new VisualBlock { Like = "Prop_Decoration_Comfort1_T0_Table_Medium" },
});
#line default
        }
    }
}
