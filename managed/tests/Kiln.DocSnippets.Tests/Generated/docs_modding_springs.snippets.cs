// Made by tools/docs-site/snippets.py from docs/kiln/modding/springs.md: do not edit; edit the page or
// tools/docs-site/snippets.json and run python3 -I tools/docs-site/snippets.py
#pragma warning disable CS1591

namespace DocSnippets.docs_modding_springs_1
{
    public sealed partial class Snippet : Mod
    {
#line 169 "docs/kiln/modding/springs.md"
// 0.6 is a short ear, 1 the one you made, 1.8 a long one
private static void SetEars(float length)
{
    if (!CharacterEditor.Available || CharacterEditor.CurrentLook is not { } look) return;
    var ear = new BoneAdjustment { Scale = new(1, length, 1) };
    var bones = new Dictionary<string, BoneAdjustment>(look.Shape.OwnBones)
    {
        ["elf-ears:ear-bones/ear_L"] = ear,
        ["elf-ears:ear-bones/ear_R"] = ear,
    };
    CharacterEditor.SetDraft(look with { Shape = look.Shape with { OwnBones = bones } });
}
#line default
    }
}

namespace DocSnippets.docs_modding_springs_2
{
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 261 "docs/kiln/modding/springs.md"
_ = CharacterBones.SetSpringStrength("ear-bones", 0.5f);    // half as far; 0 switches them off
#line default
        }
    }
}

namespace DocSnippets.docs_modding_springs_3
{
    using Kiln;
#line 275 "docs/kiln/modding/springs.md"


public sealed class SpringSettings
{
    [Comment("How stiff the ears are. 1: as they were made. Higher: smaller, quicker swings."), Range(0.25, 4, 0.05)]
    public float Springiness { get; set; } = 1;

    [Comment("How much the ears bounce. 1: as they were made. Higher: they swing on for longer."), Range(0.25, 4, 0.05)]
    public float Bounce { get; set; } = 1;
}

public sealed class ElfEars : Mod
{
    private ModConfig<SpringSettings> _settings = null!;

    public override void OnLoad()
    {
        if (!Client.IsClient) return;                                      // a dedicated server draws nothing
        _settings = Config.Register<SpringSettings>(ConfigKind.Client);    // Kiln makes the sliders and the file
        _settings.Changed += _ => Tune();                                  // while the player drags
        Tune();                                                            // what they chose last time
    }

    private void Tune() => CharacterBones.SetSpringTuning("ear-bones", new SpringTuning
    {
        Stiffness = _settings.Value.Springiness,
        Damping = 1 / _settings.Value.Bounce,                              // less damping is more bounce
    });
}
#line default
}

namespace DocSnippets.docs_modding_springs_4
{
    public sealed partial class Snippet : Mod
    {
        public async Task Run()
        {
#line 408 "docs/kiln/modding/springs.md"
Blocks.Define("ear-bones", new BoneSetBlock
{
    Name = "Elf Ears", Model = "models/elf_ears.glb",
    FollowProportions = true,
    Adjustable = true,
    Bones = new Dictionary<string, BoneRules> { ["horn"] = new() { FollowProportions = false } },
    Springs =
    [
        new SpringBlock { Bone = "ear_L", Stiffness = 26, Damping = 0.6, Tilt = 10, MaxTilt = 12, MinOffset = new(-0.004f, -0.01f, -0.01f), MaxOffset = new(0.004f, 0.006f, 0.01f) },
        new SpringBlock { Bone = "ear_R", Stiffness = 26, Inertia = new SpringInertia { Angular = 0.6 } },
    ],
});
foreach (var set in CharacterBones.Sets)
    Log.Info($"{set.DisplayName}: {set.AdjustableBones.Count} bone(s) for sliders, {set.Springs.Count} spring(s)");
#line default
        }
    }
}
