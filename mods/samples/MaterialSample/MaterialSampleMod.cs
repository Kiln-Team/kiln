// SPDX-License-Identifier: MIT
using System.Numerics;
using Kiln;

namespace MaterialSample;

/// <summary>
/// Sample: materials written from nothing (docs/kiln/modding/materials.md).
/// <list type="bullet">
/// <item>blocks/materials.json: frost_steel and frost_grip, on the game's shaders with no game material named, and a spark effect whose particles take their look from a material.</item>
/// <item>assets/cook.json: Frost Steel Sword's glTF materials are mapped to those blocks by name, Frosted Sword's to frost_weathered (a second layer) and frost_grip_woven (fine detail), and Burning Sword's blade to burning_blade (a shader that cuts holes, surfaces/burning_blade.hlsl). Ember Sword's blocks are made from its glTF's own materials.</item>
/// <item>The same block as frost_steel in C#, below. A definition from code is there from the next start, as the game lists every material's textures once at boot, so a data file is what a
/// model should name.</item>
/// </list>
/// The code reports what the game ended up with, once data files are compiled: one line per material. Ctrl+9 plays the sparks 3 m ahead.
/// </summary>
public sealed class MaterialSampleMod : Mod
{
    public override void OnLoad()
    {
        var code = Blocks.Define("frost_steel-code", new MaterialBlock
        {
            Kind = MaterialKind.Metal,
            Albedo = "textures/steel.png",
            Normal = "textures/steel_n.png",
            MetallicRoughness = "textures/steel_mr.png",
            Tint = "#dff2ff",
            Emissive = new EmissiveBlock { Map = "textures/runes.png", Color = "#7fd4ff", Strength = 8 },
            Shader = "surfaces/build/blade_runes.spv",
            ShaderConstants = [1.5f, 4.0f, 0.35f],
        });
        Log.Info($"MaterialSample: frost_steel-code is {code.Guid}, {code.Status}");
        var layered = Blocks.Define("frost_weathered-code", new MaterialBlock
        {
            Kind = MaterialKind.Metal,
            Albedo = "textures/steel.png",
            Normal = "textures/steel_n.png",
            MetallicRoughness = "textures/steel_mr.png",
            Height = "textures/steel_h.png",
            Tint = "#dff2ff",
            SecondLayer = new MaterialLayerBlock
            {
                Blend = new MaterialBlendBlock { Map = "textures/frost_mask.png", HeightRange = 0.35f },
                Tint = "#d8ecff",
                Roughness = 0.85f,
                Metallic = 0f,
            },
            Detail = new MaterialDetailBlock { Normal = "textures/weave_n.png", Occlusion = "textures/weave_ao.png", UvScale = 8 },
        });
        Log.Info($"MaterialSample: frost_weathered-code is {layered.Guid}, {layered.Status}");
        if (Content.Available)
            Content.OnReady(_ =>
            {
                foreach (var name in new[] { "frost_steel", "frost_grip", "frost_grip_woven", "frost_weathered", "burning_blade", "ember_sword.blade", "ember_sword.grip" })
                    Log.Info(Blocks.Find(name) is MaterialBlockHandle h ? $"MaterialSample: {name} is {h.Guid}, {h.Status}" : $"MaterialSample: {name} is not defined: run build-assets.sh before deploying");
                foreach (var row in new[] { "vfx.surface_solid", "vfx.surface_cut" })
                    Log.Info($"MaterialSample: {row} is {Capabilities.Get(row).State}: {Capabilities.Get(row).ReasonText}");
            });
        if (Client.Available && Client.IsClient)
            KeyBindings.Register("materialsample.sparks", "Ctrl+9", () => Client.Post(Sparks), "MaterialSample: sparks that take their look from a material");
    }

    // World.Transform belongs to the world's tick thread, and a play from a key to the main thread.
    private void Sparks() => Context.Scheduler.Post(() =>
    {
        if (World.Transform(Client.LocalPlayer) is not { } t || Blocks.Find("frost_sparks") is not VfxBlockHandle sparks) return;
        var ahead = Vector3.Transform(new Vector3(0, 0, 1), t.Rotation) * 3;
        var at = new WorldPosition(t.Position.X + ahead.X, t.Position.Y + 1, t.Position.Z + ahead.Z);
        Client.Post(() => Log.Info($"MaterialSample: sparks at {at}: {Vfx.PlayAt(sparks, at)}"));
    });
}
