// SPDX-License-Identifier: MIT
// Strand blocks on BoneSetBlock, BoneSetInfo.Strands, KST1 reader/writer, canonical SpecBytes, PRESETS.md baking, and refusals.
using System.Buffers.Binary;
using System.Text.Json;
using System.Text.Json.Nodes;
using Xunit;

namespace Kiln.BlockTests;

#pragma warning disable KILNX037

[Collection("VisualsRuntime")]
public sealed class BoneStrandsTests : IDisposable
{
    private const string ModId = "strand-tests";

    private sealed class Folder(ModEntry entry) : IModsBackend
    {
        public IReadOnlyList<ModEntry> All => [entry];
        public ModSide Side => ModSide.Server;
        public ModEntry? Get(string id) => id == entry.Id ? entry : null;
        public ModStats Stats(string id) => default;
        public bool Send(ModContext? sender, string targetId, string method, object? payload) => false;
        public Task<ModOperationResult> Request(ModOperation op, string arg) => throw new NotSupportedException();
        public void Request(ModOperation op, string arg, Action<ModOperationResult> done, ModContext? caller) => throw new NotSupportedException();
    }

    private readonly string _dir = Path.Combine(Path.GetTempPath(), "kiln-bone-strands-" + Guid.NewGuid().ToString("N"));
    private readonly IModsBackend _previous = ModsBackend.Current;
    private readonly ModBlocks _mod = new(ModId, 7) { ManifestClients = "mod" };

    public BoneStrandsTests()
    {
        Directory.CreateDirectory(Path.Combine(_dir, "assets", "cooked"));
        ModsBackend.Current = new Folder(new ModEntry(ModId, ModId, "1.0", _dir, ModSide.Server, ModState.Loaded, null, [], 0, new ModInfo(ModId, ModId, "1.0", _dir)));
        BoneCatalog.Reset();
        Compiler.BonesDrawnHere = () => false;
    }

    public void Dispose()
    {
        _mod.Reset();
        StrandSetFiles.Unloaded(ModId);
        Compiler.BonesDrawnHere = () => BlocksBridge.IsClient;
        BoneCatalog.Reset();
        ModsBackend.Current = _previous;
        Directory.Delete(_dir, true);
    }

    // Armature with j0 -> j1_Pelvis -> j15_Chest -> j17_Head, plus:
    //   c0 -> c1 -> c2 (under j17_Head)
    //   d0 -> d1 (dependent strand under c1)
    //   br -> i0 -> i1 (indirect dependent strand under static bridge bone br on c2)
    //   s0 -> s1 (sibling strand under j17_Head)
    private void WriteStrandGltf(string file)
    {
        var names = new[] { "rig", "j0", "j1_Pelvis", "j15_Chest", "j17_Head", "c0", "c1", "c2", "d0", "d1", "br", "i0", "i1", "s0", "s1" };
        var children = new Dictionary<int, int[]>
        {
            [0] = [1], [1] = [2], [2] = [3], [3] = [4],
            [4] = [5, 13],
            [5] = [6], [6] = [7, 8], [7] = [10],
            [8] = [9],
            [10] = [11], [11] = [12],
            [13] = [14],
        };
        var nodes = new JsonArray(names.Select((n, i) =>
        {
            var node = new JsonObject { ["name"] = n };
            if (children.TryGetValue(i, out var kids)) node["children"] = new JsonArray(kids.Select(k => (JsonNode)k).ToArray());
            return (JsonNode)node;
        }).ToArray());
        var root = new JsonObject { ["asset"] = new JsonObject { ["version"] = "2.0" }, ["nodes"] = nodes };
        File.WriteAllText(Path.Combine(_dir, file), root.ToJsonString());
    }

    private BlockHandle<T> Add<T>(string name, T block) where T : class, IBlock
    {
        var (handle, low, _) = Compiler.Lower(_mod, name, block);
        _mod.Handles[name] = handle;
        low.RunAfterCommitForTests();
        return (BlockHandle<T>)handle;
    }

    private string Refused(BoneSetBlock block, string field, string name = "bad")
    {
        var e = Assert.Throws<BlockError>(() => Compiler.Lower(_mod, name, block));
        Assert.Equal(field, e.Field);
        return e.Problem;
    }

    [Fact]
    public void Skip_unnamed_transform_nodes_in_strand_and_carrier_paths()
    {
        WriteStrandGltf("hair.gltf");
        var path = Path.Combine(_dir, "hair.gltf");
        var doc = JsonNode.Parse(File.ReadAllText(path))!;
        var nodes = doc["nodes"]!.AsArray();
        nodes[6]!["children"] = new JsonArray(nodes.Count);
        nodes.Add(new JsonObject { ["children"] = new JsonArray(7, 8) });
        File.WriteAllText(path, doc.ToJsonString());
        var carrier = new StrandBlock { RootJoint = "c0", TipJoint = "c2" };
        var child = new StrandBlock { RootJoint = "d0", TipJoint = "d1" };
        Add("good", new BoneSetBlock { Model = "hair.gltf", Strands = [carrier, child] });
        Assert.Contains("carrying strand first", Refused(new BoneSetBlock { Model = "hair.gltf", Strands = [child, carrier] }, "strands[0]"));
    }

    [Fact]
    public void Damaged_set_is_left_out_with_one_warning_naming_the_file()
    {
        WriteStrandGltf("hair.gltf");
        Compiler.BonesDrawnHere = () => true;
        File.WriteAllBytes(Path.Combine(_dir, "assets", "cooked", "damaged.kbones"), "KBN1"u8.ToArray());
        Add("damaged", new BoneSetBlock { Model = "hair.gltf",
            Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2" }] });
        var entry = BoneCatalog.FindSet($"{ModId}:damaged");
        Assert.NotNull(entry);
        Assert.Empty(entry.Cooked);
        Assert.Empty(entry.Joints);
        var warning = Assert.Single(_mod.Warnings);
        Assert.Contains("assets/cooked/damaged.kbones", warning);
        Assert.Contains("kiln cook", warning);
    }

    [Fact]
    public void Refuse_extra_rest_bones()
    {
        WriteStrandGltf("hair.gltf");
        var path = Path.Combine(_dir, "rest.gltf");
        var doc = JsonNode.Parse(File.ReadAllText(Path.Combine(_dir, "hair.gltf")))!;
        var nodes = doc["nodes"]!.AsArray();
        nodes[4]!["children"]!.AsArray().Add(nodes.Count);
        nodes.Add(new JsonObject { ["name"] = "extra" });
        File.WriteAllText(path, doc.ToJsonString());
        Assert.Contains("extra", Refused(new BoneSetBlock { Model = "hair.gltf", Rest = "rest.gltf",
            Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2" }] }, "rest"));
    }

    [Theory]
    [InlineData("[null]")]
    [InlineData("[1,1]")]
    [InlineData("[0]")]
    public void Broken_parent_lists_are_file_errors(string children)
    {
        var path = Path.Combine(_dir, "broken.gltf");
        File.WriteAllText(path, "{\"nodes\":[{\"children\":" + children + "},{}]}");
        Assert.Throws<InvalidDataException>(() => BoneGltf.Read(path));
    }

    [Fact]
    public void Json_deserializes_curves_presets_and_colliders_and_populates_BoneSetInfo_Strands()
    {
        WriteStrandGltf("hair.gltf");
        var block = BlockJson.Parse<BoneSetBlock>("""
            {
              "name": "Wizard Beard",
              "model": "hair.gltf",
              "strands": [
                { "rootJoint": "c0", "tipJoint": "c2", "preset": "beard", "bendStiffness": [22, 14, 7], "wind": 0.4, "cohesion": [0.3, 0.2, 0.1], "colliders": "body" },
                { "rootJoint": "d0", "tipJoint": "d1", "preset": "frontLock", "colliders": "none" },
                { "rootJoint": "s0", "tipJoint": "s1", "colliders": [
                  { "type": "sphere", "x": 0, "y": 0.1, "z": 0, "radius": 0.08, "joint": "j17_Head" },
                  { "type": "capsule",
                    "a": { "x": 0, "y": 0, "z": 0, "radius": 0.1, "joint": "j15_Chest" },
                    "b": { "x": 0, "y": 0.2, "z": 0, "radius": 0.1, "joint": "j17_Head" } }
                ] }
              ]
            }
            """);
        Add("wizard_beard", block);
        Assert.True(block.Strands[0].Colliders!.UsesBody);
        Assert.False(block.Strands[1].Colliders!.UsesBody);
        Assert.False(block.Strands[2].Colliders!.UsesBody);
        var info = Assert.Single(CharacterBones.Sets);
        Assert.Equal("strand-tests:wizard_beard", info.Name);
        Assert.Equal(3, info.Strands.Count);
        Assert.Equal(new StrandInfo("c0", "c2", "beard"), info.Strands[0]);
        Assert.Equal(new StrandInfo("d0", "d1", "frontLock"), info.Strands[1]);
        Assert.Equal(new StrandInfo("s0", "s1", "hair"), info.Strands[2]);
    }

    [Fact]
    public void Json_refuses_internal_preset_only_fields()
    {
        foreach (var field in new[] { "delay", "drag", "angular", "maxSlope", "lift", "support" })
        {
            Assert.Throws<JsonException>(() => BlockJson.Parse<BoneSetBlock>(
                $$"""{"model":"hair.gltf","strands":[{"rootJoint":"c0","tipJoint":"c2","{{field}}":0.5}]}"""));
        }
        Assert.Throws<JsonException>(() => BlockJson.Parse<BoneSetBlock>(
            """{"model":"hair.gltf","strands":[{"rootJoint":"c0","tipJoint":"c2","axisResponse":[1,1,1]}]}"""));
        Assert.Throws<JsonException>(() => BlockJson.Parse<BoneSetBlock>(
            """{"model":"hair.gltf","strands":[{"rootJoint":"c0","tipJoint":"c2","outward":[0,0,-1]}]}"""));
        Assert.Throws<JsonException>(() => BlockJson.Parse<BoneSetBlock>(
            """{"model":"hair.gltf","strands":[{"rootJoint":"c0","tipJoint":"c2","leaveOut":[5]}]}"""));
    }

    [Fact]
    public void SpecBytes_normalizes_presets_scalars_negative_zero_and_colliders()
    {
        var a = new StrandBlock { RootJoint = "c0", TipJoint = "c2", BendStiffness = 14, Cohesion = -0.0, Colliders = StrandColliders.Body };
        var b = new StrandBlock { RootJoint = "c0", TipJoint = "c2", Preset = "hair", BendStiffness = new StrandCurve(14, 14, 14), Cohesion = new StrandCurve(0.0, 0.0, 0.0) };
        Assert.Equal(BoneStrands.SpecBytes([a]), BoneStrands.SpecBytes([b]));
        Assert.Equal(BoneStrands.SpecHash([a]), BoneStrands.SpecHash([b]));

        // Omitted bendStiffness gets index variation so it differs from explicit preset values
        var omitted = new StrandBlock { RootJoint = "c0", TipJoint = "c2", Preset = "hair" };
        var explicitPreset = new StrandBlock { RootJoint = "c0", TipJoint = "c2", Preset = "hair", BendStiffness = new StrandCurve(13.3, 9.4, 7.4) };
        Assert.NotEqual(BoneStrands.SpecBytes([omitted]), BoneStrands.SpecBytes([explicitPreset]));

        // Beard leaves out arms [5,6,7,8] when colliders is omitted (0xFE1F), whereas explicit Body restores 0xFFFF
        var beardOmit = new StrandBlock { RootJoint = "c0", TipJoint = "c2", Preset = "beard" };
        var beardBody = new StrandBlock { RootJoint = "c0", TipJoint = "c2", Preset = "beard", Colliders = StrandColliders.Body };
        Assert.NotEqual(BoneStrands.SpecBytes([beardOmit]), BoneStrands.SpecBytes([beardBody]));

        var c = new StrandBlock { RootJoint = "c0", TipJoint = "c2", Colliders = StrandColliders.None };
        var d = new StrandBlock { RootJoint = "c0", TipJoint = "c2", Colliders = StrandColliders.Of([]) };
        Assert.Equal(BoneStrands.SpecBytes([c]), BoneStrands.SpecBytes([d]));
        Assert.NotEqual(BoneStrands.SpecBytes([a]), BoneStrands.SpecBytes([c]));
    }

    [Fact]
    public void Presets_md_warning_thresholds_warn_without_refusing()
    {
        WriteStrandGltf("hair.gltf");
        var block = new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands =
            [
                new StrandBlock
                {
                    RootJoint = "c0",
                    TipJoint = "c2",
                    BendStiffness = new StrandCurve(1.5, 10, 5),
                    Damping = new StrandCurve(8, 0.5, 4),
                    GravityScale = new StrandCurve(1, 3.5, 1),
                    Radius = 0.12,
                },
            ],
        };
        var (_, low, _) = Compiler.Lower(_mod, "warned", block);
        low.RunAfterCommitForTests();
        Assert.Contains(_mod.Warnings, w => w.Contains("strands[0].bendStiffness", StringComparison.Ordinal) && w.Contains("2", StringComparison.Ordinal));
        Assert.Contains(_mod.Warnings, w => w.Contains("strands[0].damping", StringComparison.Ordinal) && w.Contains("1", StringComparison.Ordinal));
        Assert.Contains(_mod.Warnings, w => w.Contains("strands[0].gravityScale", StringComparison.Ordinal) && w.Contains("-3", StringComparison.Ordinal));
        Assert.Contains(_mod.Warnings, w => w.Contains("strands[0].radius", StringComparison.Ordinal) && w.Contains("0.1", StringComparison.Ordinal));
    }

    [Fact]
    public void Fixed_number_baking_for_four_indices_at_three_lengths_and_all_16_presets()
    {
        Assert.Equal(16, BoneStrands.Table.Presets.Count);
        var expectedBend = new[]
        {
            (13.3f, 9.4f, 7.4f),
            (14.018693f, 9.9079485f, 7.7998743f),
            (12.240081f, 8.650885f, 6.8102703f),
            (14.144463f, 9.996838f, 7.8698516f),
        };
        var expectedDelay = new (double L, float[] Delays)[]
        {
            (0.10, [0.1002250f, 0.10917006f, 0.0979200f, 0.09187392f]),
            (0.30, [0.1930650f, 0.21029603f, 0.18862475f, 0.17697817f]),
            (0.50, [0.2743000f, 0.29878122f, 0.26799145f, 0.2514444f]),
        };

        var omitted = BoneStrands.Resolve(new StrandBlock { RootJoint = "r", TipJoint = "t", Preset = "hair" }, "t", "s[0]");
        var expl = BoneStrands.Resolve(new StrandBlock { RootJoint = "r", TipJoint = "t", Preset = "hair", BendStiffness = new StrandCurve(13.3, 9.4, 7.4) }, "t", "s[0]");
        foreach (var (L, delays) in expectedDelay)
        {
            for (var i = 0; i < 4; i++)
            {
                var baked = BoneStrands.BakeSettings(omitted, i, L);
                Assert.Equal(expectedBend[i].Item1, (float)baked[0], 5);
                Assert.Equal(expectedBend[i].Item2, (float)baked[1], 5);
                Assert.Equal(expectedBend[i].Item3, (float)baked[2], 5);
                Assert.Equal(delays[i], (float)baked[BoneStrands.DelayIndex], 6);

                var bakedExp = BoneStrands.BakeSettings(expl, i, L);
                Assert.Equal(13.3f, (float)bakedExp[0], 6);
                Assert.Equal(delays[i], (float)bakedExp[BoneStrands.DelayIndex], 6);
            }
        }

        // Roundtrip all 16 presets from StrandBlock -> EncodeKbones -> BoneCooked.ReadSet
        var presetNames = BoneStrands.Table.Presets.Keys.ToArray();
        var bones = new List<(string, ushort, (double, double, double), (double, double, double, double))>();
        var strands = new List<StrandBlock>();
        for (var i = 0; i < presetNames.Length; i++)
        {
            var r = (ushort)(102 + 2 * i);
            bones.Add(($"p{i}_0", 17, (0, -0.05, 0), (0, 0, 0, 1)));
            bones.Add(($"p{i}_1", r, (0, -0.30, 0), (0, 0, 0, 1)));
            strands.Add(new StrandBlock { RootJoint = $"p{i}_0", TipJoint = $"p{i}_1", Preset = presetNames[i] });
        }
        var bytes = BoneStrands.EncodeKbones(
            new Guid("22334455-6677-8899-aabb-ccddeeff0011"),
            0x3456789au,
            bones,
            strands,
            [(new Guid("cccccccc-dddd-eeee-ffff-000000000000"), new Guid("33333333-4444-5555-6666-777777777777"))]);
        var parsed = BoneCooked.ReadSet(bytes);
        Assert.True(parsed.HasStrands);
        Assert.Equal(16, parsed.Strands.Count);
        for (var i = 0; i < presetNames.Length; i++)
        {
            var pname = presetNames[i];
            var wantMask = pname is "frontCurl" or "beard" or "frontLock" ? (ushort)0xFE1F : BoneStrands.AllBodyShapes;
            Assert.Equal(wantMask, parsed.Strands[i].BodyShapes);
        }

        // When run with KILN_STRAND_PARITY_DIR pointing at cooked_bones.py output, assert exact byte-for-byte parity!
        if (Environment.GetEnvironmentVariable("KILN_STRAND_PARITY_DIR") is { Length: > 0 } parityDir)
        {
            var pyAll = File.ReadAllBytes(Path.Combine(parityDir, "all_presets.kbones"));
            Assert.Equal(pyAll, bytes);
        }
    }

    [Fact]
    public void Refuses_every_invalid_strand_configuration()
    {
        WriteStrandGltf("hair.gltf");

        // swing + strands together
        Assert.Contains("swing and strands cannot both be set",
            Refused(new BoneSetBlock
            {
                Model = "hair.gltf",
                Swing = [new ModelChainBlock { RootJoint = "c0", TipJoint = "c2" }],
                Strands = [new StrandBlock { RootJoint = "s0", TipJoint = "s1" }],
            }, "strands"));

        // missing root/tip & same root/tip
        Assert.Contains("missing", Refused(new BoneSetBlock { Model = "hair.gltf", Strands = [new StrandBlock { TipJoint = "c2" }] }, "strands[0].rootJoint"));
        Assert.Contains("missing", Refused(new BoneSetBlock { Model = "hair.gltf", Strands = [new StrandBlock { RootJoint = "c0" }] }, "strands[0].tipJoint"));
        Assert.Contains("is the root too", Refused(new BoneSetBlock { Model = "hair.gltf", Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c0" }] }, "strands[0].tipJoint"));

        // unknown preset
        Assert.Contains("not a strand preset", Refused(new BoneSetBlock { Model = "hair.gltf", Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", Preset = "velvet" }] }, "strands[0].preset"));

        // out-of-range settings (PRESETS.md hard bounds)
        Assert.Contains("outside", Refused(new BoneSetBlock { Model = "hair.gltf", Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", BendStiffness = -1 }] }, "strands[0].bendStiffness[0]"));
        Assert.Contains("outside", Refused(new BoneSetBlock { Model = "hair.gltf", Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", BendStiffness = 32.1 }] }, "strands[0].bendStiffness[0]"));
        Assert.Contains("outside", Refused(new BoneSetBlock { Model = "hair.gltf", Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", Damping = 30.1 }] }, "strands[0].damping[0]"));
        Assert.Contains("outside", Refused(new BoneSetBlock { Model = "hair.gltf", Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", Lag = 3.1 }] }, "strands[0].lag[0]"));
        Assert.Contains("outside", Refused(new BoneSetBlock { Model = "hair.gltf", Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", Radius = 0.51 }] }, "strands[0].radius[0]"));
        Assert.Contains("outside", Refused(new BoneSetBlock { Model = "hair.gltf", Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", Cohesion = 1.5 }] }, "strands[0].cohesion[0]"));

        // collider bounds [0.01, 0.50] and [-100, 100]
        Assert.Contains("outside", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", Colliders = StrandColliders.Of(new ClothSphereBlock(0, 0, 0, 0.005, "j17_Head")) }],
        }, "strands[0].colliders[0].radius"));
        Assert.Contains("outside", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", Colliders = StrandColliders.Of(new ClothSphereBlock(0, 0, 0, 0.51, "j17_Head")) }],
        }, "strands[0].colliders[0].radius"));
        Assert.Contains("outside", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", Colliders = StrandColliders.Of(new ClothSphereBlock(100.1, 0, 0, 0.1, "j17_Head")) }],
        }, "strands[0].colliders[0].x"));

        // capsule mismatched radii & degenerate same-joint capsule & missing collider joint
        Assert.Contains("same radius", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock
            {
                RootJoint = "c0", TipJoint = "c2",
                Colliders = StrandColliders.Of(new ClothCapsuleBlock(new ClothSphereBlock(0, 0, 0, 0.1, "j15_Chest"), new ClothSphereBlock(0, 0.2, 0, 0.2, "j17_Head"))),
            }],
        }, "strands[0].colliders[0].b.radius"));

        Assert.Contains("at one point on the same joint", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock
            {
                RootJoint = "c0", TipJoint = "c2",
                Colliders = StrandColliders.Of(new ClothCapsuleBlock(new ClothSphereBlock(0, 0.1, 0, 0.1, "j17_Head"), new ClothSphereBlock(0, 0.1, 0, 0.1, "j17_Head"))),
            }],
        }, "strands[0].colliders[0]"));

        Assert.Contains("missing", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", Colliders = StrandColliders.Of(new ClothSphereBlock(0, 0, 0, 0.1, null)) }],
        }, "strands[0].colliders[0].joint"));

        // player bone as strand root
        Assert.Contains("player's bones", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock { RootJoint = "j17_Head", TipJoint = "c2" }],
        }, "strands[0].rootJoint"));

        // sibling branch
        Assert.Contains("does not hang below", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "s1" }],
        }, "strands[0].tipJoint"));

        // shared bone
        Assert.Contains("cannot share a bone", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2" }, new StrandBlock { RootJoint = "c1", TipJoint = "c2" }],
        }, "strands[1]"));

        // dependent strand before carrying strand (direct & indirect)
        var directMsg = Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock { RootJoint = "d0", TipJoint = "d1" }, new StrandBlock { RootJoint = "c0", TipJoint = "c2" }],
        }, "strands[0]");
        Assert.Contains("\"d0\" to \"d1\"", directMsg);
        Assert.Contains("\"c0\" to \"c2\"", directMsg);
        Assert.Contains("\"c1\"", directMsg);

        var indirectMsg = Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock { RootJoint = "i0", TipJoint = "i1" }, new StrandBlock { RootJoint = "c0", TipJoint = "c2" }],
        }, "strands[0]");
        Assert.Contains("\"i0\" to \"i1\"", indirectMsg);
        Assert.Contains("\"c0\" to \"c2\"", indirectMsg);
        Assert.Contains("\"c2\"", indirectMsg);

        // colliderOrder: strand 0 cannot collide against its own bone or a later strand's bone
        Assert.Contains("cannot use a collider", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", Colliders = StrandColliders.Of(new ClothSphereBlock(0, 0, 0, 0.05, "c1")) }],
        }, "strands[0].colliders[0].joint"));

        // unknown collider joint
        Assert.Contains("no bone of the set", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", Colliders = StrandColliders.Of(new ClothSphereBlock(0, 0, 0, 0.1, "missing_bone")) }],
        }, "strands[0].colliders[0].joint"));

        // too many strands (> 76) & too many colliders (> 32)
        Assert.Contains("at most 76", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = Enumerable.Range(0, 77).Select(i => new StrandBlock { RootJoint = $"r{i}", TipJoint = $"t{i}" }).ToArray(),
        }, "strands"));

        Assert.Contains("at most 32", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock
            {
                RootJoint = "c0", TipJoint = "c2",
                Colliders = StrandColliders.Of(Enumerable.Range(0, 33).Select(i => (ClothColliderBlock)new ClothSphereBlock(0, i * 0.1, 0, 0.05, "j17_Head")).ToArray()),
            }],
        }, "strands"));

        // 17 own colliders when another strand uses "body" refused with both 16 and 32
        var bodyLimitMsg = Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands =
            [
                new StrandBlock { RootJoint = "c0", TipJoint = "c2", Colliders = StrandColliders.Body },
                new StrandBlock
                {
                    RootJoint = "s0", TipJoint = "s1",
                    Colliders = StrandColliders.Of(Enumerable.Range(0, 17).Select(i => (ClothColliderBlock)new ClothSphereBlock(0, i * 0.1, 0, 0.05, "j17_Head")).ToArray()),
                },
            ],
        }, "strands");
        Assert.Contains("16", bodyLimitMsg);
        Assert.Contains("32", bodyLimitMsg);

        // 16 own colliders with "body" passes
        Add("body_and_16", new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands =
            [
                new StrandBlock { RootJoint = "c0", TipJoint = "c2", Colliders = StrandColliders.Body },
                new StrandBlock
                {
                    RootJoint = "s0", TipJoint = "s1",
                    Colliders = StrandColliders.Of(Enumerable.Range(0, 16).Select(i => (ClothColliderBlock)new ClothSphereBlock(0, i * 0.1, 0, 0.05, "j17_Head")).ToArray()),
                },
            ],
        });
    }

    [Fact]
    public void Bad_bone_rows_are_refused_before_registering_a_set()
    {
        var bytes = BoneStrands.EncodeKbones(Guid.NewGuid(), 1,
            [("a0", 17, (0, 0, 0), (0, 0, 0, 1)), ("a1", 102, (0, -0.05, 0), (0, 0, 0, 1))],
            [new StrandBlock { RootJoint = "a0", TipJoint = "a1" }], []);
        var bad = new Action<byte[]>[]
        {
            b => b.AsSpan(12, 16).Clear(),
            b => b[96 + 44] = 144,
            b => b[144 + 4] = (byte)'0',
            b => b[144] = 0xff,
            b => BinaryPrimitives.WriteSingleLittleEndian(b.AsSpan(48 + 32), float.NaN),
            b => BinaryPrimitives.WriteSingleLittleEndian(b.AsSpan(48 + 32), 2),
            b => BinaryPrimitives.WriteSingleLittleEndian(b.AsSpan(96 + 24), -0.06f),
        };
        foreach (var corrupt in bad)
        {
            var copy = (byte[])bytes.Clone();
            corrupt(copy);
            Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(copy));
        }
    }

    [Fact]
    public void Managed_reader_roundtrips_KST1_and_refuses_corrupt_files()
    {
        var skel = new Guid("11223344-5566-7788-99aa-bbccddeeff00");
        var r1Src = new Guid("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee");
        var r1Comp = new Guid("11111111-2222-3333-4444-555555555555");
        var r2Src = new Guid("bbbbbbbb-cccc-dddd-eeee-ffffffffffff");
        var r2Comp = new Guid("22222222-3333-4444-5555-666666666666");
        StrandBlock[] strands =
        [
            new StrandBlock { RootJoint = "lock_0", TipJoint = "lock_2", Preset = "hair", BendStiffness = new StrandCurve(25, 15, 8), Cohesion = 0.3, Colliders = StrandColliders.Body },
            new StrandBlock
            {
                RootJoint = "side_0", TipJoint = "side_1", Preset = "ribbon",
                Colliders = StrandColliders.Of(
                    new ClothSphereBlock(0, 0.1, 0, 0.08, "j17_Head"),
                    new ClothCapsuleBlock(new ClothSphereBlock(0, 0, 0, 0.11, "j15_Chest"), new ClothSphereBlock(0, 0.25, 0.02, 0.11, "j17_Head"))),
            },
        ];

        var bytes = BoneStrands.EncodeKbones(
            skel,
            0x23456789u,
            [
                ("lock_0", 17, (0, -0.05, 0), (0, 0, 0, 1)),
                ("lock_1", 102, (0, -0.05, 0), (0, 0, 0, 1)),
                ("lock_2", 103, (0, -0.05, 0), (0, 0, 0, 1)),
                ("side_0", 103, (0, -0.05, 0), (0, 0, 0, 1)),
                ("side_1", 105, (0, -0.05, 0), (0, 0, 0, 1)),
            ],
            strands,
            [(r1Src, r1Comp), (r2Src, r2Comp)]);

        // When run with KILN_STRAND_PARITY_DIR pointing at cooked_bones.py output, assert exact byte-for-byte parity!
        if (Environment.GetEnvironmentVariable("KILN_STRAND_PARITY_DIR") is { Length: > 0 } parityDir)
        {
            var pyBytes = File.ReadAllBytes(Path.Combine(parityDir, "strand.kbones"));
            Assert.Equal(pyBytes, bytes);
            var pySpecHash = File.ReadAllText(Path.Combine(parityDir, "strand.spec.sha256")).Trim();
            Assert.Equal(pySpecHash, BoneStrands.SpecHash(strands));
        }

        var parsed = BoneCooked.ReadSet(bytes);
        Assert.True(parsed.HasStrands);
        Assert.Equal(["lock_0", "lock_1", "lock_2", "side_0", "side_1"], parsed.Bones);
        Assert.Empty(parsed.Swinging);
        Assert.Equal(2, parsed.Strands.Count);
        Assert.Equal((102, 104, 0u, BoneStrands.AllBodyShapes, true), (parsed.Strands[0].RootJoint, parsed.Strands[0].TipJoint, parsed.Strands[0].ColliderMask, parsed.Strands[0].BodyShapes, parsed.Strands[0].UsesBody));
        Assert.True(parsed.Strands[0].UsesBodyShape(0));
        Assert.True(parsed.Strands[0].UsesBodyShape(15));
        Assert.False(parsed.Strands[0].UsesBodyShape(16));
        Assert.Equal((BoneStrands.SupportNone, (byte)0), (parsed.Strands[0].SupportKind, parsed.Strands[0].SupportIndex));
        Assert.Equal((0f, 0f, -1f), (parsed.Strands[0].OutwardX, parsed.Strands[0].OutwardY, parsed.Strands[0].OutwardZ));
        Assert.Equal(25f, parsed.Strands[0].Settings[0], 5);
        Assert.Equal(0.3f, parsed.Strands[0].Settings[21], 5);
        Assert.Equal((float)(0.095 * 1.055), parsed.Strands[0].Settings[BoneStrands.DelayIndex], 6);
        Assert.Equal((105, 106, 3u, (ushort)0, false), (parsed.Strands[1].RootJoint, parsed.Strands[1].TipJoint, parsed.Strands[1].ColliderMask, parsed.Strands[1].BodyShapes, parsed.Strands[1].UsesBody));
        Assert.False(parsed.Strands[1].UsesBodyShape(0));
        Assert.Equal((BoneStrands.SupportNone, (byte)0), (parsed.Strands[1].SupportKind, parsed.Strands[1].SupportIndex));
        Assert.Equal((0f, 0f, 0f), (parsed.Strands[1].OutwardX, parsed.Strands[1].OutwardY, parsed.Strands[1].OutwardZ));
        Assert.Equal(2, parsed.Colliders.Count);
        Assert.True(parsed.Colliders[0].IsSphere);
        Assert.False(parsed.Colliders[1].IsSphere);
        Assert.Equal(2, parsed.Routes.Count);
        Assert.Contains(parsed.Routes, r => r.Source == r1Src && r.Companion == r1Comp);
        Assert.Contains(parsed.Routes, r => r.Source == r2Src && r.Companion == r2Comp);

        // Truncated KST1 refused
        Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(bytes[..^1]));

        // Swing flag + KST1 refused
        var badSwing = (byte[])bytes.Clone();
        BinaryPrimitives.WriteUInt16LittleEndian(badSwing.AsSpan(10), 1);
        Assert.Contains("swing", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badSwing)).Message);

        // Wrong tag / versions / trailing byte refused
        var badTag = (byte[])bytes.Clone();
        var kstPos = badTag.AsSpan().IndexOf("KST1"u8);
        badTag[kstPos + 3] = (byte)'2';
        Assert.Contains("KST1", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badTag)).Message);

        var badVer = (byte[])bytes.Clone();
        BinaryPrimitives.WriteUInt16LittleEndian(badVer.AsSpan(kstPos + 4), 2);
        Assert.Contains("version", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badVer)).Message);

        var badSolver = (byte[])bytes.Clone();
        BinaryPrimitives.WriteUInt16LittleEndian(badSolver.AsSpan(kstPos + 6), 2);
        Assert.Contains("solver", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badSolver)).Message);

        Assert.Contains("payload length", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet([.. bytes, 0])).Message);

        // Support kind/index, reserved, outward, hard setting bounds, collider bounds, colliderOrder, and 17-with-body refusals
        var bindBytes = 5 * 28;
        var body0HdrAt = kstPos + 12 + 12 + bindBytes;
        var st0At = body0HdrAt + 8;
        var badSupportKind = (byte[])bytes.Clone();
        badSupportKind[st0At + 12] = 3;
        Assert.Contains("support kind", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badSupportKind)).Message);

        var badNoneIdx = (byte[])bytes.Clone();
        badNoneIdx[st0At + 12] = BoneStrands.SupportNone;
        badNoneIdx[st0At + 13] = 1;
        Assert.Contains("support index", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badNoneIdx)).Message);

        var badOwnIdx = (byte[])bytes.Clone();
        badOwnIdx[st0At + 12] = BoneStrands.SupportOwnCollider;
        badOwnIdx[st0At + 13] = 2;
        Assert.Contains("support index", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badOwnIdx)).Message);

        // Partial body_shapes mask + high unknown body shape number (< 16) -> accepted and preserved
        var okHighBody = (byte[])bytes.Clone();
        BinaryPrimitives.WriteUInt16LittleEndian(okHighBody.AsSpan(st0At + 8), 0xFE1F);
        okHighBody[st0At + 12] = BoneStrands.SupportBodyShape;
        okHighBody[st0At + 13] = 12;
        var parsedHighBody = BoneCooked.ReadSet(okHighBody);
        Assert.Equal((ushort)0xFE1F, parsedHighBody.Strands[0].BodyShapes);
        Assert.True(parsedHighBody.Strands[0].UsesBody);
        Assert.False(parsedHighBody.Strands[0].UsesBodyShape(5));
        Assert.True(parsedHighBody.Strands[0].UsesBodyShape(12));
        Assert.Equal((BoneStrands.SupportBodyShape, (byte)12), (parsedHighBody.Strands[0].SupportKind, parsedHighBody.Strands[0].SupportIndex));

        Assert.Equal((ushort)0xFE1F, BoneStrands.PresetBodyShapesMask([5, 6, 7, 8]));
        Assert.Equal(BoneStrands.AllBodyShapes, BoneStrands.PresetBodyShapesMask([]));

        var badBodyIdx = (byte[])bytes.Clone();
        badBodyIdx[st0At + 12] = BoneStrands.SupportBodyShape;
        badBodyIdx[st0At + 13] = 16;
        Assert.Contains("16", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badBodyIdx)).Message);

        var st1At = st0At + 28 + 32 * 4;
        var badBodyFlag = (byte[])bytes.Clone();
        badBodyFlag[st1At + 12] = BoneStrands.SupportBodyShape;
        badBodyFlag[st1At + 13] = 0;
        Assert.Contains("body", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badBodyFlag)).Message);

        var badRsv = (byte[])bytes.Clone();
        BinaryPrimitives.WriteUInt16LittleEndian(badRsv.AsSpan(st0At + 14), 1);
        Assert.Contains("reserved", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badRsv)).Message);

        var badOut = (byte[])bytes.Clone();
        BinaryPrimitives.WriteSingleLittleEndian(badOut.AsSpan(st0At + 16), 1001f);
        Assert.Contains("outward", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badOut)).Message);

        // bendStiffness > 32 refused by managed reader
        var badStiff = (byte[])bytes.Clone();
        BinaryPrimitives.WriteSingleLittleEndian(badStiff.AsSpan(st0At + 28), 32.1f);
        Assert.Contains("bendStiffness", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badStiff)).Message);

        // body_count 0 / 3, body reserved != 0, and bad bind quaternion refused by managed reader
        var badBody0 = (byte[])bytes.Clone();
        BinaryPrimitives.WriteUInt16LittleEndian(badBody0.AsSpan(kstPos + 12), 0);
        Assert.Contains("body count", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badBody0)).Message);
        var badBody3 = (byte[])bytes.Clone();
        BinaryPrimitives.WriteUInt16LittleEndian(badBody3.AsSpan(kstPos + 12), 3);
        Assert.Contains("body count", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badBody3)).Message);
        var badBodyRsv = (byte[])bytes.Clone();
        BinaryPrimitives.WriteUInt32LittleEndian(badBodyRsv.AsSpan(body0HdrAt + 4), 1);
        Assert.Contains("reserved", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badBodyRsv)).Message);
        var badBindQuat = (byte[])bytes.Clone();
        BinaryPrimitives.WriteSingleLittleEndian(badBindQuat.AsSpan(kstPos + 24 + 12), 0f);
        Assert.Contains("direction", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badBindQuat)).Message);

        // A support is active even when its bit was omitted from collider_mask.
        var excluded = (byte[])okHighBody.Clone();
        excluded[st0At + 13] = 5;
        Assert.Equal(5, BoneCooked.ReadSet(excluded).Strands[0].SupportIndex);

        // colliderOrder & collider bounds in managed reader
        var kbnPrefix = bytes[..kstPos];
        var s32 = parsed.Strands[0].Settings;
        var bind5 = Enumerable.Repeat(((0.0, -0.05, 0.0), (0.0, 0.0, 0.0, 1.0)), 5).ToArray();
        var badColOrder = BoneStrands.EncodeKst1(
            bind5,
            [new BoneStrands.Kst1BodyInput(null, [(102, 104, 1u, 0, BoneStrands.SupportNone, 0, (0f, 0f, -1f), s32)],
                [(102, 102, (0f, 0f, 0f), (0f, 0f, 0f), 0.1f)])], []);
        Assert.Contains("same or a later strand", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet([.. kbnPrefix, .. badColOrder])).Message);
        badColOrder[st0At - kstPos + 4] = 0;
        badColOrder[st0At - kstPos + 12] = BoneStrands.SupportOwnCollider;
        Assert.Contains("same or a later strand", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet([.. kbnPrefix, .. badColOrder])).Message);

        var badColRad = BoneStrands.EncodeKst1(
            bind5,
            [new BoneStrands.Kst1BodyInput(null, [(102, 104, 1u, 0, BoneStrands.SupportNone, 0, (0f, 0f, -1f), s32)],
                [(17, 17, (0f, 0f, 0f), (0f, 0f, 0f), 0.51f)])], []);
        Assert.Contains("radius", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet([.. kbnPrefix, .. badColRad])).Message);

        // 17 own colliders when a strand uses body refused by managed reader
        var cols17 = Enumerable.Range(0, 17).Select(i => ((ushort)17, (ushort)17, (0f, i * 0.1f, 0f), (0f, i * 0.1f, 0f), 0.05f)).ToArray();
        var kst17 = BoneStrands.EncodeKst1(
            bind5,
            [new BoneStrands.Kst1BodyInput(null,
                [(102, 104, 0u, 0, BoneStrands.SupportNone, 0, (0f, 0f, -1f), s32),
                 (105, 106, 0x1ffffu, 0, BoneStrands.SupportOwnCollider, 16, (0f, 0f, 0f), s32)],
                cols17)], []);
        var ok17NoBody = BoneCooked.ReadSet([.. kbnPrefix, .. kst17]);
        Assert.Equal(17, ok17NoBody.Colliders.Count);
        var bad17Body = (byte[])[.. kbnPrefix, .. kst17];
        BinaryPrimitives.WriteUInt16LittleEndian(bad17Body.AsSpan(st0At + 8), 0x8000);
        var ex17 = Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(bad17Body));
        Assert.Contains("16", ex17.Message);
        Assert.Contains("32", ex17.Message);

        // Client load with matching cooked file succeeds; mismatched cooked file warns
        WriteStrandGltf("mane.gltf");
        Compiler.BonesDrawnHere = () => true;
        var clientBytes = BoneStrands.EncodeKbones(
            skel,
            BoneCatalog.Number($"{ModId}:mane"),
            [
                ("lock_0", 17, (0, -0.05, 0), (0, 0, 0, 1)),
                ("lock_1", 102, (0, -0.05, 0), (0, 0, 0, 1)),
                ("lock_2", 103, (0, -0.05, 0), (0, 0, 0, 1)),
            ],
            [new StrandBlock { RootJoint = "lock_0", TipJoint = "lock_2" }],
            []);
        File.WriteAllBytes(Path.Combine(_dir, "assets", "cooked", "mane.kbones"), clientBytes);
        var (_, okLow, _) = Compiler.Lower(_mod, "mane", new BoneSetBlock
        {
            Model = "mane.gltf",
            Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2" }],
        });
        okLow.RunAfterCommitForTests();
        Assert.Empty(_mod.Warnings);

        var mismatchBytes = BoneStrands.EncodeKbones(
            skel,
            BoneCatalog.Number($"{ModId}:mane_mismatch"),
            [("lock_0", 17, (0, -0.05, 0), (0, 0, 0, 1)), ("lock_1", 102, (0, -0.05, 0), (0, 0, 0, 1))],
            [new StrandBlock { RootJoint = "lock_0", TipJoint = "lock_1" }],
            []);
        File.WriteAllBytes(Path.Combine(_dir, "assets", "cooked", "mane_mismatch.kbones"), mismatchBytes);
        var (_, mismatchLow, _) = Compiler.Lower(_mod, "mane_mismatch", new BoneSetBlock
        {
            Model = "mane.gltf",
            Strands = [],
        });
        mismatchLow.RunAfterCommitForTests();
        Assert.Contains(_mod.Warnings, w => w.Contains("strands", StringComparison.Ordinal));
    }

    private byte[] CookedLock(string name, Guid? replaces = null) => BoneStrands.EncodeKbones(
        Guid.Parse("8a1f0d4e-0f7f-4c56-9a43-2f1f4b1f9a11"),
        BoneCatalog.Number(name),
        [
            ("lock_0", 17, (0, -0.05, 0), (0, 0, 0, 1)),
            ("lock_1", 102, (0, -0.05, 0), (0, 0, 0, 1)),
            ("lock_2", 103, (0, -0.05, 0), (0, 0, 0, 1)),
        ],
        [new StrandBlock { RootJoint = "lock_0", TipJoint = "lock_2" }],
        replaces is { } model ? [(model, Guid.Parse("11111111-2222-3333-4444-555555555555"))] : []);

    private void Cook(string file, byte[] bytes) => File.WriteAllBytes(Path.Combine(_dir, "assets", "cooked", file + ".kbones"), bytes);

    /// <summary>The guide's "Replace one of the game's own models": the set is only a step of assets/cook.json, and the mod has no block at all.</summary>
    [Fact]
    public void A_set_that_only_cook_json_names_is_in_the_catalogue_once_the_mod_is_loaded()
    {
        Compiler.BonesDrawnHere = () => true;
        Cook("long_beard", CookedLock($"{ModId}:long_beard", replaces: Guid.Parse("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee")));
        Cook("others", CookedLock("another-mod:others"));
        Cook("broken", "KBN1"u8.ToArray());
        Assert.False(BoneCatalog.FigureStrands);

        BlocksStartup.FollowStrandSets();

        var set = BoneCatalog.FindSet($"{ModId}:long_beard");
        Assert.NotNull(set);
        Assert.Equal(["lock_0", "lock_1", "lock_2"], set.Bones);
        Assert.Equal(104, set.Joints["lock_2"]);
        Assert.Equal(new StrandInfo("lock_0", "lock_2"), Assert.Single(set.Strands!));
        Assert.Equal(1, set.StrandModels);
        Assert.EndsWith("long_beard.kbones", set.Cooked);
        Assert.True(BoneCatalog.FigureStrands);  // the creator, the inventory and the barber hang on it
        Assert.Single(BoneCatalog.Sets);         // not the one cooked for another name, not the broken one

        var version = BoneCatalog.Version;
        BlocksStartup.FollowStrandSets();
        Assert.Equal(version, BoneCatalog.Version);  // read once per load

        BoneCatalog.Forget(ModId);               // the mod's blocks are compiled again
        BlocksStartup.FollowStrandSets();
        Assert.NotNull(BoneCatalog.FindSet($"{ModId}:long_beard"));

        StrandSetFiles.Unloaded(ModId);
        Assert.Empty(BoneCatalog.Sets);
        Assert.False(BoneCatalog.FigureStrands);
    }

    [Fact]
    public void A_mod_with_only_cook_json_loaded_again_between_ticks_gets_its_new_files()
    {
        Compiler.BonesDrawnHere = () => true;
        Cook("mane", CookedLock($"{ModId}:mane", replaces: Guid.Parse("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee")));
        Cook("old", CookedLock($"{ModId}:old"));
        BlocksStartup.BeforeReady();
        Assert.Equal(1, BoneCatalog.FindSet($"{ModId}:mane")!.StrandModels);
        File.Delete(Path.Combine(_dir, "assets", "cooked", "old.kbones"));
        Cook("mane", CookedLock($"{ModId}:mane"));
        ModsBackend.Current = new Folder(new ModEntry(ModId, ModId, "1.0", _dir, ModSide.Server, ModState.Loaded,
            null, [], 0, new ModInfo(ModId, ModId, "1.0", _dir)));
        BlocksStartup.BeforeReady();
        Assert.Null(BoneCatalog.FindSet($"{ModId}:old"));
        Assert.Equal(0, BoneCatalog.FindSet($"{ModId}:mane")!.StrandModels);
    }

    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public void A_block_of_the_same_name_stays_the_one_set(bool blockFirst)
    {
        Compiler.BonesDrawnHere = () => true;
        WriteStrandGltf("mane.gltf");
        Cook("mane", CookedLock($"{ModId}:mane"));
        if (!blockFirst) BlocksStartup.FollowStrandSets();
        var (_, low, _) = Compiler.Lower(_mod, "mane", new BoneSetBlock
        {
            Name = "The mane", Model = "mane.gltf", Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2" }],
        });
        low.RunAfterCommitForTests();
        BlocksStartup.FollowStrandSets();
        Assert.Empty(_mod.Warnings);
        Assert.Equal("The mane", Assert.Single(BoneCatalog.Sets).DisplayName);
    }

    [Fact]
    public void A_dedicated_server_reads_no_cooked_sets()
    {
        Cook("long_beard", CookedLock($"{ModId}:long_beard"));
        BlocksStartup.FollowStrandSets();
        Assert.Empty(BoneCatalog.Sets);
    }

    [Fact]
    public void Rest_and_female_block_validation_and_two_body_reader_parity()
    {
        WriteStrandGltf("hair.gltf");
        WriteStrandGltf("hair_rest.gltf");
        WriteStrandGltf("hair_f_rest.gltf");

        // Valid JSON with rest + female (both rest and strands)
        var block = BlockJson.Parse<BoneSetBlock>("""
            {
              "model": "hair.gltf",
              "rest": "hair_rest.gltf",
              "strands": [{ "rootJoint": "c0", "tipJoint": "c2", "preset": "hair" }],
              "female": {
                "rest": "hair_f_rest.gltf",
                "strands": [{ "rootJoint": "c0", "tipJoint": "c2", "preset": "frontLock" }]
              }
            }
            """);
        Add("dual_hair", block);
        Assert.Empty(_mod.Warnings);

        // Refusals: rest/female without strands, with swing, empty female.strands, unknown key in female
        Assert.Contains("only for bone sets with strands", Refused(new BoneSetBlock { Model = "hair.gltf", Rest = "hair_rest.gltf" }, "rest"));
        Assert.Contains("cannot be used with swing", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Swing = [new ModelChainBlock { RootJoint = "c0", TipJoint = "c2" }],
            Rest = "hair_rest.gltf",
        }, "rest"));
        Assert.Contains("only for bone sets with strands", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Female = new BoneSetFemaleBlock { Rest = "hair_f_rest.gltf" },
        }, "female"));
        Assert.Contains("list at least one strand", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2" }],
            Female = new BoneSetFemaleBlock { Strands = [] },
        }, "female.strands"));
        Assert.Throws<JsonException>(() => BlockJson.Parse<BoneSetBlock>(
            """{"model":"hair.gltf","strands":[{"rootJoint":"c0","tipJoint":"c2"}],"female":{"bogus":1}}"""));

        // Nearest right bone name suggested on mistyped player bone
        var typoMsg = Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", Colliders = StrandColliders.Of(new ClothSphereBlock(0, 0, 0, 0.1, "j3_Knee")) }],
        }, "strands[0].colliders[0].joint");
        Assert.Contains("j3_KneeL", typoMsg);

        // Rest glTF missing own bone or wrong parent refused
        var missNodes = new JsonArray(
            new JsonObject { ["name"] = "rig", ["children"] = new JsonArray(1) },
            new JsonObject { ["name"] = "j17_Head", ["children"] = new JsonArray(2) },
            new JsonObject { ["name"] = "c0" });
        File.WriteAllText(Path.Combine(_dir, "miss_rest.gltf"), new JsonObject { ["asset"] = new JsonObject { ["version"] = "2.0" }, ["nodes"] = missNodes }.ToJsonString());
        Assert.Contains("missing own bone", Refused(new BoneSetBlock
        {
            Model = "hair.gltf",
            Rest = "miss_rest.gltf",
            Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2" }],
        }, "rest"));

        // 2-body managed reader roundtrip + byte-for-byte parity with Python cooked_bones.py (strand_female.kbones)
        var s20 = Math.Sin(20.0 * Math.PI / 180.0 / 2.0);
        var c20 = Math.Cos(20.0 * Math.PI / 180.0 / 2.0);
        var s35 = Math.Sin(35.0 * Math.PI / 180.0 / 2.0);
        var c35 = Math.Cos(35.0 * Math.PI / 180.0 / 2.0);
        var bind5 = Enumerable.Repeat(((0.0, -0.08, 0.0), (0.0, 0.0, 0.0, 1.0)), 5).ToArray();
        var female5 = new ((double, double, double), (double, double, double, double))[]
        {
            ((0.0, -0.08, 0.0), (0.0, 0.0, s35, c35)),
            bind5[1], bind5[2], bind5[3], bind5[4],
        };
        StrandBlock[] maleStrands =
        [
            new StrandBlock { RootJoint = "lock_0", TipJoint = "lock_2", Preset = "hair", BendStiffness = new StrandCurve(25, 15, 8), Cohesion = 0.3, Colliders = StrandColliders.Body },
            new StrandBlock
            {
                RootJoint = "side_0", TipJoint = "side_1", Preset = "ribbon",
                Colliders = StrandColliders.Of(
                    new ClothSphereBlock(0, 0.1, 0, 0.08, "j17_Head"),
                    new ClothCapsuleBlock(new ClothSphereBlock(0, 0, 0, 0.11, "j15_Chest"), new ClothSphereBlock(0, 0.25, 0.02, 0.11, "j17_Head"))),
            },
        ];
        StrandBlock[] femStrands = [new StrandBlock { RootJoint = "lock_0", TipJoint = "lock_2", Preset = "frontLock" }];
        var bytes2 = BoneStrands.EncodeKbones(
            new Guid("33445566-7788-99aa-bbcc-ddeeff001122"),
            0x456789abu,
            [
                ("lock_0", 17, (0, -0.08, 0), (s20, 0, 0, c20)),
                ("lock_1", 102, (0, -0.08, 0), (0, 0, 0, 1)),
                ("lock_2", 103, (0, -0.08, 0), (0, 0, 0, 1)),
                ("side_0", 103, (0, -0.08, 0), (0, 0, 0, 1)),
                ("side_1", 105, (0, -0.08, 0), (0, 0, 0, 1)),
            ],
            maleStrands,
            [(new Guid("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee"), new Guid("11111111-2222-3333-4444-555555555555"))],
            supports: [(BoneStrands.SupportBodyShape, 9), (BoneStrands.SupportNone, 0)],
            bindPose: bind5,
            female: (female5, femStrands, [(BoneStrands.SupportNone, 0)]));

        var parsed2 = BoneCooked.ReadSet(bytes2);
        Assert.True(parsed2.HasStrands);
        Assert.Equal(5, parsed2.Bind.Count);
        Assert.Equal(2, parsed2.Bodies.Count);
        Assert.Same(parsed2.Bodies[0], parsed2.Body(false));
        Assert.Same(parsed2.Bodies[1], parsed2.Body(true));
        Assert.Equal(1f, parsed2.Bind[0].RotW, 5);
        Assert.Equal((float)s20, parsed2.Body(false).Rest[0].RotX, 5);
        Assert.Equal((float)s35, parsed2.Body(true).Rest[0].RotZ, 5);
        Assert.Equal(2, parsed2.Body(false).Strands.Count);
        Assert.Equal(1, parsed2.Body(true).Strands.Count);
        Assert.Equal((ushort)0xFE1F, parsed2.Body(true).Strands[0].BodyShapes);

        if (Environment.GetEnvironmentVariable("KILN_STRAND_PARITY_DIR") is { Length: > 0 } parityDir)
        {
            var pyFemale = File.ReadAllBytes(Path.Combine(parityDir, "strand_female.kbones"));
            Assert.Equal(pyFemale, bytes2);
        }
    }
}
