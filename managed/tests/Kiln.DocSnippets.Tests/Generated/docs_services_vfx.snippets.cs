// Made by tools/docs-site/snippets.py from docs/kiln/services/vfx.md: do not edit; edit the page or
// tools/docs-site/snippets.json and run python3 -I tools/docs-site/snippets.py
#pragma warning disable CS1591

namespace DocSnippets.docs_services_vfx_4
{
    using static DocSnippets.docs_services_vfx_4.Stubs;
    internal static class Stubs
    {
        public static VfxId dust => default!;
        public static EntityId horse => default!;
    }
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 440 "docs/kiln/services/vfx.md"
if (Vfx.Usage is { } use && use.Simulating.Running < use.Simulating.Max * 3 / 4)
    Vfx.PlayOn(dust, horse, Slot.FootL);                            // the extra dust only while there is room
if (Vfx.Usage is { } now)
    Log.Info($"effects {now.Effects.Running}/{now.Effects.Max}, at most {now.Effects.Peak}; simulating {now.Simulating.Running}/{now.Simulating.Max}");
#line default
        }
    }
}

namespace DocSnippets.docs_services_vfx_5
{
    using static DocSnippets.docs_services_vfx_5.Stubs;
    internal static class Stubs
    {
        public static VfxId storm => default!;
    }
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 457 "docs/kiln/services/vfx.md"
Vfx.Prepare(storm, seconds: 60);                                    // the boss wakes up: its big spell comes within a minute
if (Vfx.LoadInfo(storm) is { } info)
    Log.Info($"storm: {info.State}, kept for the session: {info.Held}, {info.Pictures} textures of {info.PictureBytes / 1024} KB");
if (Vfx.Usage?.Pictures is { TakesTurns: true } pool)
    Log.Info($"effect textures: {pool.FreeBytes / 1048576} of {pool.PoolBytes / 1048576} MB free, mods bring {pool.ModBytes / 1048576} MB");
#line default
        }
    }
}

namespace DocSnippets.docs_services_vfx_6
{
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 484 "docs/kiln/services/vfx.md"
var cloud = VfxId.Of("569d4687-8ca9-4d06-ace8-5b1ee4a52134");
if (Vfx.DrawDistance(cloud) is { } range && range.Game.Max > 1)
{
    bool queued = Vfx.SetDrawDistance(cloud, 0.01f, 0.02f);
    // When the view ends, use Vfx.ClearDrawDistance(cloud).
}
#line default
        }
    }
}
