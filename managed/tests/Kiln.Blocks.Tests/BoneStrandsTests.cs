// SPDX-License-Identifier: MIT
// Strand blocks on BoneSetBlock, BoneSetInfo.Strands, KST1 reader/writer, canonical SpecBytes, and refusals.
using System.Buffers.Binary;
using System.Security.Cryptography;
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
    public void Json_deserializes_curves_presets_and_colliders_and_populates_BoneSetInfo_Strands()
    {
        WriteStrandGltf("hair.gltf");
        var block = BlockJson.Parse<BoneSetBlock>("""
            {
              "name": "Wizard Beard",
              "model": "hair.gltf",
              "strands": [
                { "rootJoint": "c0", "tipJoint": "c2", "preset": "beard", "bendStiffness": [22, 14, 7], "wind": 0.4, "cohesion": 0.25, "colliders": "body" },
                { "rootJoint": "d0", "tipJoint": "d1", "preset": "ribbon", "colliders": "none" },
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
        var info = Assert.Single(CharacterBones.Sets);
        Assert.Equal("strand-tests:wizard_beard", info.Name);
        Assert.Equal(3, info.Strands.Count);
        Assert.Equal(new StrandInfo("c0", "c2", "beard"), info.Strands[0]);
        Assert.Equal(new StrandInfo("d0", "d1", "ribbon"), info.Strands[1]);
        Assert.Equal(new StrandInfo("s0", "s1", "hair"), info.Strands[2]);
    }

    [Fact]
    public void Json_refuses_internal_preset_only_fields()
    {
        foreach (var field in new[] { "delay", "drag", "angular", "maxSlope", "lift" })
        {
            Assert.Throws<JsonException>(() => BlockJson.Parse<BoneSetBlock>(
                $$"""{"model":"hair.gltf","strands":[{"rootJoint":"c0","tipJoint":"c2","{{field}}":0.5}]}"""));
        }
        Assert.Throws<JsonException>(() => BlockJson.Parse<BoneSetBlock>(
            """{"model":"hair.gltf","strands":[{"rootJoint":"c0","tipJoint":"c2","axisResponse":[1,1,1]}]}"""));
    }

    [Fact]
    public void SpecBytes_normalizes_presets_scalars_negative_zero_and_colliders()
    {
        var a = new StrandBlock { RootJoint = "c0", TipJoint = "c2", BendStiffness = 14, Cohesion = -0.0, Colliders = StrandColliders.Body };
        var b = new StrandBlock { RootJoint = "c0", TipJoint = "c2", Preset = "hair", BendStiffness = new StrandCurve(14, 14, 14), Cohesion = 0.0 };
        Assert.Equal(BoneStrands.SpecBytes([a]), BoneStrands.SpecBytes([b]));
        Assert.Equal(BoneStrands.SpecHash([a]), BoneStrands.SpecHash([b]));

        var c = new StrandBlock { RootJoint = "c0", TipJoint = "c2", Colliders = StrandColliders.None };
        var d = new StrandBlock { RootJoint = "c0", TipJoint = "c2", Colliders = StrandColliders.Of([]) };
        Assert.Equal(BoneStrands.SpecBytes([c]), BoneStrands.SpecBytes([d]));
        Assert.NotEqual(BoneStrands.SpecBytes([a]), BoneStrands.SpecBytes([c]));
    }

    [Fact]
    public void Preliminary_working_ranges_warn_without_refusing()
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
                    BendStiffness = new StrandCurve(250, 10, 5),
                    Radius = 0.5,
                    Colliders = StrandColliders.Of(new ClothSphereBlock(0, 1, 0, 9.5, "j17_Head")),
                },
            ],
        };
        var (_, low, _) = Compiler.Lower(_mod, "warned", block);
        low.RunAfterCommitForTests();
        Assert.Contains(_mod.Warnings, w => w.Contains("strands[0].bendStiffness", StringComparison.Ordinal) && w.Contains("200", StringComparison.Ordinal));
        Assert.Contains(_mod.Warnings, w => w.Contains("strands[0].radius", StringComparison.Ordinal) && w.Contains("0.25", StringComparison.Ordinal));
        Assert.Contains(_mod.Warnings, w => w.Contains("strands[0].colliders[0].radius", StringComparison.Ordinal) && w.Contains("8", StringComparison.Ordinal));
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

        // out-of-range settings
        Assert.Contains("outside", Refused(new BoneSetBlock { Model = "hair.gltf", Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", BendStiffness = -1 }] }, "strands[0].bendStiffness[0]"));
        Assert.Contains("outside", Refused(new BoneSetBlock { Model = "hair.gltf", Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", BendStiffness = 1001 }] }, "strands[0].bendStiffness[0]"));
        Assert.Contains("outside", Refused(new BoneSetBlock { Model = "hair.gltf", Strands = [new StrandBlock { RootJoint = "c0", TipJoint = "c2", Cohesion = 1.5 }] }, "strands[0].cohesion"));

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

        // support, outward and bodyShapesLeftOut are not public JSON options
        Assert.ThrowsAny<JsonException>(() => BlockJson.Parse<BoneSetBlock>("""{"model":"hair.gltf","strands":[{"rootJoint":"c0","tipJoint":"c2","support":0}]}"""));
        Assert.ThrowsAny<JsonException>(() => BlockJson.Parse<BoneSetBlock>("""{"model":"hair.gltf","strands":[{"rootJoint":"c0","tipJoint":"c2","outward":[0,0,-1]}]}"""));
        Assert.ThrowsAny<JsonException>(() => BlockJson.Parse<BoneSetBlock>("""{"model":"hair.gltf","strands":[{"rootJoint":"c0","tipJoint":"c2","bodyShapesLeftOut":[0]}]}"""));
    }

    [Fact]
    public void Managed_reader_roundtrips_KST1_and_refuses_corrupt_files()
    {
        var skel = new Guid("11223344-5566-7788-99aa-bbccddeeff00");
        var r1Src = new Guid("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee");
        var r1Comp = new Guid("11111111-2222-3333-4444-555555555555");
        var r2Src = new Guid("bbbbbbbb-cccc-dddd-eeee-ffffffffffff");
        var r2Comp = new Guid("22222222-3333-4444-5555-666666666666");

        var bytes = BoneStrands.EncodeKbones(
            skel,
            BoneCatalog.Number($"{ModId}:mane"),
            [
                ("lock_0", 17, (0, -0.05f, 0), (0, 0, 0, 1)),
                ("lock_1", 102, (0, -0.05f, 0), (0, 0, 0, 1)),
                ("lock_2", 103, (0, -0.05f, 0), (0, 0, 0, 1)),
                ("side_0", 103, (0, -0.05f, 0), (0, 0, 0, 1)),
                ("side_1", 105, (0, -0.05f, 0), (0, 0, 0, 1)),
            ],
            [
                new StrandBlock { RootJoint = "lock_0", TipJoint = "lock_2", Preset = "hair", BendStiffness = new StrandCurve(25, 15, 8), Cohesion = 0.3, Colliders = StrandColliders.Body },
                new StrandBlock
                {
                    RootJoint = "side_0", TipJoint = "side_1", Preset = "ribbon",
                    Colliders = StrandColliders.Of(
                        new ClothSphereBlock(0, 0.1, 0, 0.08, "j17_Head"),
                        new ClothCapsuleBlock(new ClothSphereBlock(0, 0, 0, 0.11, "j15_Chest"), new ClothSphereBlock(0, 0.25, 0.02, 0.11, "j17_Head"))),
                },
            ],
            [(r1Src, r1Comp), (r2Src, r2Comp)]);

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
        Assert.Equal((0f, 0f, -1f), (parsed.Strands[0].OutwardX, parsed.Strands[0].OutwardY, parsed.Strands[0].OutwardZ)); // hair preset outward
        Assert.Equal(25f, parsed.Strands[0].Settings[0], 5);
        Assert.Equal(0.3f, parsed.Strands[0].Settings[21], 5);
        Assert.Equal((105, 106, 3u, (ushort)0, false), (parsed.Strands[1].RootJoint, parsed.Strands[1].TipJoint, parsed.Strands[1].ColliderMask, parsed.Strands[1].BodyShapes, parsed.Strands[1].UsesBody));
        Assert.False(parsed.Strands[1].UsesBodyShape(0));
        Assert.Equal((BoneStrands.SupportNone, (byte)0), (parsed.Strands[1].SupportKind, parsed.Strands[1].SupportIndex));
        Assert.Equal((0f, 0f, 0f), (parsed.Strands[1].OutwardX, parsed.Strands[1].OutwardY, parsed.Strands[1].OutwardZ)); // ribbon preset: no outward override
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

        // Wrong tag refused
        var badTag = (byte[])bytes.Clone();
        var kstPos = badTag.AsSpan().IndexOf("KST1"u8);
        badTag[kstPos + 3] = (byte)'2';
        Assert.Contains("KST1", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badTag)).Message);

        // Wrong ext version refused
        var badVer = (byte[])bytes.Clone();
        BinaryPrimitives.WriteUInt16LittleEndian(badVer.AsSpan(kstPos + 4), 2);
        Assert.Contains("version", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badVer)).Message);

        // Wrong solver version refused
        var badSolver = (byte[])bytes.Clone();
        BinaryPrimitives.WriteUInt16LittleEndian(badSolver.AsSpan(kstPos + 6), 2);
        Assert.Contains("solver", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badSolver)).Message);

        // Trailing garbage byte refused
        Assert.Contains("payload length", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet([.. bytes, 0])).Message);

        // Support kind/index, reserved, outward, and 17-with-body refusals in managed reader
        var st0At = kstPos + 12 + 12; // start of strand 0 record
        var badSupportKind = (byte[])bytes.Clone();
        badSupportKind[st0At + 12] = 3;
        Assert.Contains("support kind", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badSupportKind)).Message);

        var badNoneIdx = (byte[])bytes.Clone();
        badNoneIdx[st0At + 12] = BoneStrands.SupportNone;
        badNoneIdx[st0At + 13] = 1;
        Assert.Contains("support index", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badNoneIdx)).Message);

        var badOwnIdx = (byte[])bytes.Clone();
        badOwnIdx[st0At + 12] = BoneStrands.SupportOwnCollider;
        badOwnIdx[st0At + 13] = 2; // collider_count == 2
        Assert.Contains("support index", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badOwnIdx)).Message);

        // Partial body_shapes mask + high unknown body shape number (< 16) whose own bit is OFF in body_shapes -> accepted and preserved
        var okHighBody = (byte[])bytes.Clone();
        BinaryPrimitives.WriteUInt16LittleEndian(okHighBody.AsSpan(st0At + 8), 0x0002);
        okHighBody[st0At + 12] = BoneStrands.SupportBodyShape;
        okHighBody[st0At + 13] = 15;
        var parsedHighBody = BoneCooked.ReadSet(okHighBody);
        Assert.Equal((ushort)0x0002, parsedHighBody.Strands[0].BodyShapes);
        Assert.True(parsedHighBody.Strands[0].UsesBody);
        Assert.True(parsedHighBody.Strands[0].UsesBodyShape(1));
        Assert.False(parsedHighBody.Strands[0].UsesBodyShape(15));
        Assert.Equal((BoneStrands.SupportBodyShape, (byte)15), (parsedHighBody.Strands[0].SupportKind, parsedHighBody.Strands[0].SupportIndex));

        // PresetBodyShapesMask helper clears listed shape numbers
        Assert.Equal((ushort)0x7F7B, BoneStrands.PresetBodyShapesMask(new Dictionary<string, double[]> { ["bodyShapesLeftOut"] = [2, 7, 15] }));
        Assert.Equal(BoneStrands.AllBodyShapes, BoneStrands.PresetBodyShapesMask(new Dictionary<string, double[]>()));

        // Body support index 16 refused
        var badBodyIdx = (byte[])bytes.Clone();
        badBodyIdx[st0At + 12] = BoneStrands.SupportBodyShape;
        badBodyIdx[st0At + 13] = 16;
        Assert.Contains("16", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badBodyIdx)).Message);

        // Body support on strand without body flag refused (strand 1 is at st0At + 28 + 32*4)
        var st1At = st0At + 28 + 32 * 4;
        var badBodyFlag = (byte[])bytes.Clone();
        badBodyFlag[st1At + 12] = BoneStrands.SupportBodyShape;
        badBodyFlag[st1At + 13] = 0;
        Assert.Contains("body", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badBodyFlag)).Message);

        // Strand reserved != 0 refused
        var badRsv = (byte[])bytes.Clone();
        BinaryPrimitives.WriteUInt16LittleEndian(badRsv.AsSpan(st0At + 14), 1);
        Assert.Contains("reserved", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badRsv)).Message);

        // Outward out of range / NaN refused
        var badOut = (byte[])bytes.Clone();
        BinaryPrimitives.WriteSingleLittleEndian(badOut.AsSpan(st0At + 16), 1001f);
        Assert.Contains("outward", Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(badOut)).Message);

        // 17 own colliders when a strand uses body refused by managed reader
        var kbnPrefix = bytes[..kstPos];
        var cols17 = Enumerable.Range(0, 17).Select(i => ((ushort)17, (ushort)17, (0f, i * 0.1f, 0f), (0f, i * 0.1f, 0f), 0.05f)).ToArray();
        var s32 = parsed.Strands[0].Settings;
        var kst17 = BoneStrands.EncodeKst1(
            [(102, 104, 0u, 0, BoneStrands.SupportNone, 0, (0f, 0f, -1f), s32),
             (105, 106, 0x1ffffu, 0, BoneStrands.SupportOwnCollider, 16, (0f, 0f, 0f), s32)],
            cols17, []);
        // Valid without body flag
        var ok17NoBody = BoneCooked.ReadSet([.. kbnPrefix, .. kst17]);
        Assert.Equal(17, ok17NoBody.Colliders.Count);
        // Patch strand 0 to set a single body_shapes bit (0x8000) -> refused (16 and 32)
        var bad17Body = (byte[])[.. kbnPrefix, .. kst17];
        BinaryPrimitives.WriteUInt16LittleEndian(bad17Body.AsSpan(st0At + 8), 0x8000);
        var ex17 = Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(bad17Body));
        Assert.Contains("16", ex17.Message);
        Assert.Contains("32", ex17.Message);

        // Client load with matching cooked file succeeds; mismatched cooked file (no strands) warns
        WriteStrandGltf("mane.gltf");
        Compiler.BonesDrawnHere = () => true;
        File.WriteAllBytes(Path.Combine(_dir, "assets", "cooked", "mane.kbones"), bytes);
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
            [("lock_0", 17, (0, -0.05f, 0), (0, 0, 0, 1)), ("lock_1", 102, (0, -0.05f, 0), (0, 0, 0, 1))],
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

    [Fact]
    public void Cross_language_parity_with_python_cook_and_cpp_reader()
    {
        // Exact same 5-bone, 2-strand, 2-collider, 2-route fixture as native/services/visuals/tests/cooked_bones.py
        // (parsed by native strand_file_test.cpp under ASan+UBSan) and tools/modelcook/tests/test_strands.py.
        var skel = new Guid("11223344-5566-7788-99aa-bbccddeeff00");
        var r1Src = new Guid("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee");
        var r1Comp = new Guid("11111111-2222-3333-4444-555555555555");
        var r2Src = new Guid("bbbbbbbb-cccc-dddd-eeee-ffffffffffff");
        var r2Comp = new Guid("22222222-3333-4444-5555-666666666666");
        StrandBlock[] strands =
        [
            new StrandBlock
            {
                RootJoint = "lock_0", TipJoint = "lock_2", Preset = "hair",
                BendStiffness = new StrandCurve(25, 15, 8), Cohesion = 0.3, Colliders = StrandColliders.Body,
            },
            new StrandBlock
            {
                RootJoint = "side_0", TipJoint = "side_1", Preset = "ribbon",
                Colliders = StrandColliders.Of(
                    new ClothSphereBlock(0, 0.1, 0, 0.08, "j17_Head"),
                    new ClothCapsuleBlock(
                        new ClothSphereBlock(0, 0, 0, 0.11, "j15_Chest"),
                        new ClothSphereBlock(0, 0.25, 0.02, 0.11, "j17_Head"))),
            },
        ];

        var bytes = BoneStrands.EncodeKbones(
            skel,
            0x23456789u,
            [
                ("lock_0", 17, (0, -0.05f, 0), (0, 0, 0, 1)),
                ("lock_1", 102, (0, -0.05f, 0), (0, 0, 0, 1)),
                ("lock_2", 103, (0, -0.05f, 0), (0, 0, 0, 1)),
                ("side_0", 103, (0, -0.05f, 0), (0, 0, 0, 1)),
                ("side_1", 105, (0, -0.05f, 0), (0, 0, 0, 1)),
            ],
            strands,
            [(r1Src, r1Comp), (r2Src, r2Comp)]);

        Assert.Equal(787, bytes.Length);
        Assert.Equal("759625fde52ab0958adadfa2004bd896aff246c96314e5d1a2af8d1d4a3e9c53", Convert.ToHexStringLower(SHA256.HashData(bytes)));

        var spec = BoneStrands.SpecBytes(strands);
        Assert.Equal(1661, spec.Length);
        Assert.Equal("baae42cfe45d823cd2efee6d4228b5c43f7dfb346fab0f2f3c92133c5d69e94d", BoneStrands.SpecHash(strands));

        var parsed = BoneCooked.ReadSet(bytes);
        Assert.True(parsed.HasStrands);
        Assert.Equal(0x23456789u, parsed.Number);
        Assert.Equal(2, parsed.Strands.Count);
        Assert.Equal(2, parsed.Colliders.Count);
        Assert.Equal(2, parsed.Routes.Count);
    }
}
