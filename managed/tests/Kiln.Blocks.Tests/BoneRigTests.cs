// SPDX-License-Identifier: MIT
// Bones of a set that follow the body, can be adjusted or swing on a spring: the fields of BoneSetBlock, BoneSetInfo, the KRG1 reader and
// writer against the cook's own files (tools/modelcook/tests/fixtures/bone-rig), and refusals.
using System.Buffers.Binary;
using System.Numerics;
using System.Text.Json;
using System.Text.Json.Nodes;
using Xunit;

namespace Kiln.BlockTests;


[Collection("VisualsRuntime")]
public sealed class BoneRigTests : IDisposable
{
    private const string ModId = "rigmod";  // the mod the fixtures were cooked for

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

    private readonly string _dir = Path.Combine(Path.GetTempPath(), "kiln-bone-rig-" + Guid.NewGuid().ToString("N"));
    private readonly IModsBackend _previous = ModsBackend.Current;
    private readonly ModBlocks _mod = new(ModId, 7) { ManifestClients = "mod" };

    public BoneRigTests()
    {
        Directory.CreateDirectory(Path.Combine(_dir, "assets", "cooked"));
        ModsBackend.Current = new Folder(new ModEntry(ModId, ModId, "1.0", _dir, ModSide.Server, ModState.Loaded, null, [], 0, new ModInfo(ModId, ModId, "1.0", _dir)));
        BoneCatalog.Reset();
        Compiler.BonesDrawnHere = () => false;
        Gltf("ears.gltf", ("ear_L", "j17_Head"), ("tip_L", "ear_L"), ("ear_R", "j17_Head"), ("tip_R", "ear_R"), ("horn", "j17_Head"));
        Gltf("tail.gltf", ("tail_0", "j1_Pelvis"), ("tail_1", "tail_0"), ("tail_2", "tail_1"), ("pouch", "j1_Pelvis"));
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

    private void Gltf(string file, params (string Name, string Parent)[] own)
    {
        (string Name, string? Parent)[] bones = [("j0_Root", null), ("j1_Pelvis", "j0_Root"), ("j15_Chest", "j1_Pelvis"), ("j17_Head", "j15_Chest"), .. own];
        var nodes = new JsonArray([.. bones.Select(b => (JsonNode)new JsonObject
        {
            ["name"] = b.Name, ["children"] = new JsonArray([.. bones.Index().Where(c => c.Item.Parent == b.Name).Select(c => (JsonNode)c.Index)]),
        })]);
        File.WriteAllText(Path.Combine(_dir, file), new JsonObject { ["asset"] = new JsonObject { ["version"] = "2.0" }, ["nodes"] = nodes }.ToJsonString());
    }

    private static byte[] Fixture(string name) => File.ReadAllBytes(Path.Combine(BlockRangeTests.Repo(), "tools/modelcook/tests/fixtures/bone-rig", name + ".kbones"));
    private void Cook(string file, byte[] bytes) => File.WriteAllBytes(Path.Combine(_dir, "assets", "cooked", file + ".kbones"), bytes);

    private Lowered Add(string name, BoneSetBlock block)
    {
        var (handle, low, _) = Compiler.Lower(_mod, name, block);
        _mod.Handles[name] = handle;
        low.RunAfterCommitForTests();
        return low;
    }

    private string Refused(BoneSetBlock block, string field)
    {
        var e = Assert.Throws<BlockError>(() => Compiler.Lower(_mod, "bad", block));
        Assert.Equal(field, e.Field);
        return e.Problem;
    }

    private static int Tag(byte[] file, string tag) => file.AsSpan().IndexOf(System.Text.Encoding.ASCII.GetBytes(tag));

    // ---- the sets of make_bone_rig.py, as blocks ----

    private static readonly SpringBlock Ear = new()
    {
        Bone = "ear_L", Stiffness = 18, Damping = 0.75, Inertia = new SpringInertia(1, 0.5, 0.25), GravityScale = -0.5, Wind = 0.125, Drag = 1.5, Tilt = 2, MaxTilt = 12,
        Squash = 0.25, MaxSquash = 0.125, MinOffset = new(-0.0625f, -0.03125f, 0), MaxOffset = new(0.015625f, 0.0078125f, 0.25f), ScaleWithBoneSize = true,
    };

    private static BoneSetBlock Block(string name) => name switch
    {
        "shapes" => new()
        {
            Model = "ears.gltf", FollowProportions = true, Adjustable = true, Female = new() { Rest = "ears.gltf" },
            Bones = new Dictionary<string, BoneRules> { ["horn"] = new() { FollowProportions = false }, ["tip_R"] = new() { Adjustable = false } },
        },
        "ears" => new()
        {
            Model = "ears.gltf", FollowProportions = true, Springs = [new() { Bone = "tip_L" }, Ear, Ear with { Bone = "ear_R" }],
            Female = new() { Springs = [new() { Bone = "horn", Inertia = 0.5 }] },
        },
        "addon" => new() { Model = "ears.gltf", Springs = [new() { Bone = "ear_L" }, new() { Bone = "ear_R" }], FollowSprings = "refined-bodies:body-bones" },
        _ => new()
        {
            Model = "tail.gltf", Strands = [new() { RootJoint = "tail_0", TipJoint = "tail_2", Preset = "tail" }], Springs = [new() { Bone = "pouch", Stiffness = 12, GravityScale = 1 }],
            Bones = new Dictionary<string, BoneRules> { ["tail_0"] = new() { FollowProportions = true } },
        },
    };

    [Fact]
    public void The_cooks_files_say_what_the_sets_are()
    {
        var shapes = BoneCooked.ReadSet(Fixture("shapes"));
        Assert.True(shapes is { HasRig: true, HasStrands: false });
        Assert.Equal(["ear_L", "tip_L", "ear_R", "tip_R", "horn"], shapes.Bones);
        Assert.Equal(new byte[] { 3, 3, 3, 1, 2 }, shapes.BoneFlags);
        Assert.Equal(2, shapes.Bodies.Count);
        Assert.Equal(6, shapes.Routes.Count);
        Assert.All(shapes.Bodies, b => Assert.Empty(b.Springs));
        Assert.Equal(-0.03125f, shapes.Body(true).Rest[0].PosY - shapes.Body(false).Rest[0].PosY);
        Assert.Equal(shapes.Bind, shapes.Body(false).Rest);

        var ears = BoneCooked.ReadSet(Fixture("ears"));
        Assert.Equal(new ushort[] { 102, 103, 104 }, ears.Body(false).Springs.Select(s => s.Joint));
        Assert.Equal((ushort)106, Assert.Single(ears.Body(true).Springs).Joint);
        Assert.Equal([true, false, true], ears.Body(false).Springs.Select(s => s.ScaleWithBoneSize));
        var ear = ears.Body(false).Springs[0].Settings;
        // x is the game's: the way to the character's left, 0.015625 m, is the one below 0
        Assert.Equal([18, 0.75f, 1, 0.5f, 0.25f, -0.5f, 0.125f, 1.5f, 2, 12, 0.25f, 0.125f, -0.015625f, -0.03125f, 0, 0.0625f, 0.0078125f, 0.25f], ear[..18]);
        Assert.Single(ears.Routes);

        var addon = BoneCooked.ReadSet(Fixture("addon"));
        Assert.Equal(("refined-bodies:body-bones", null, null), (addon.FollowSprings, ears.FollowSprings, shapes.FollowSprings));
        Assert.Equal(new ushort[] { 102, 104 }, addon.Body(false).Springs.Select(s => s.Joint));

        var tail = BoneCooked.ReadSet(Fixture("tail"));
        Assert.True(tail is { HasRig: true, HasStrands: true });
        Assert.Equal(new byte[] { 1, 0, 0, 0 }, tail.BoneFlags);
        Assert.Equal((ushort)105, Assert.Single(Assert.Single(tail.Bodies).Springs).Joint);
        Assert.Equal((102, 104), (Assert.Single(tail.Strands).RootJoint, tail.Strands[0].TipJoint));
        Assert.Equal(2, tail.Routes.Count);
        Assert.Equal((tail.Bones, tail.Number), (tail.Bones, BoneCatalog.Number($"{ModId}:tail")));
    }

    [Theory]
    [InlineData("shapes")]
    [InlineData("ears")]
    [InlineData("addon")]
    [InlineData("tail")]
    public void The_same_set_written_here_is_the_cooks_file(string name)
    {
        var file = Fixture(name);
        var set = BoneCooked.ReadSet(file);
        var block = Block(name);
        var at = Tag(file, "KRG1");
        var own = set.Bones.Count;

        float F(int pos) => BinaryPrimitives.ReadSingleLittleEndian(file.AsSpan(pos));
        ((double, double, double) Pos, (double, double, double, double) Rot) Joint(int pos) => ((F(pos + 16), F(pos + 20), F(pos + 24)), (F(pos), F(pos + 4), F(pos + 8), F(pos + 12)));
        ((double, double, double) Pos, (double, double, double, double) Rot)[] Pose(int pos) => [.. Enumerable.Range(0, own).Select(i => Joint(pos + i * 28))];

        // the frames are the cook's: a block has none
        IReadOnlyList<(ushort, SpringBlock, (double, double, double, double))> Springs(IReadOnlyList<SpringBlock> of, bool female) =>
            [.. of.Select(s =>
            {
                var joint = (ushort)(102 + set.Bones.ToList().IndexOf(s.Bone));
                var f = set.Body(female).Springs.Single(x => x.Joint == joint).Settings;
                return (joint, s, ((double)f[18], (double)f[19], (double)f[20], (double)f[21]));
            })];
        var flags = set.Bones.Select(b => BoneRig.Flags(block, b)).ToArray();
        var poses = at + 12 + 16 + (own + 3) / 4 * 4;
        var springs = block.Female is { } f ? new[] { Springs(block.Springs, false), Springs(f.Springs ?? block.Springs, true) } : [Springs(block.Springs, false)];
        var routes = set.Routes.Reverse().Select(r => (r.Source, r.Companion)).ToList();
        if (set.HasStrands)
        {
            Assert.Equal(file[at..], BoneRig.EncodeKrg1(new(flags, springs), bindPose: null, routes: []));
            return;
        }
        var rows = Enumerable.Range(0, own).Select(i =>
        {
            var (pos, rot) = Joint(48 + i * 48 + 4);
            return (set.Bones[i], BinaryPrimitives.ReadUInt16LittleEndian(file.AsSpan(48 + i * 48)), pos, rot);
        }).ToList();
        var written = BoneStrands.EncodeKbones(new Guid(file.AsSpan(12, 16)), BoneCatalog.Number($"{ModId}:{name}"), rows, [], routes,
            bindPose: Pose(poses), rig: new(flags, springs, block.Female is null ? null : Pose(poses + own * 28), block.FollowSprings));
        file.AsSpan(28, 16).CopyTo(written.AsSpan(28));  // the hash of what was cooked: the cook's alone
        Assert.Equal(file, written);
    }

    [Fact]
    public void A_damaged_rig_block_is_refused_with_its_reason()
    {
        var ears = Fixture("ears");
        var tail = Fixture("tail");
        var at = Tag(ears, "KRG1");
        const int own = 5;
        int head = at + 12, flags = head + 16, bind = flags + 8, female = bind + own * 28, body = female + own * 28, spring = body + 4, settings = spring + 8;
        var second = spring + 8 + BoneRig.SettingsFloats * 4;
        var routes = ears.Length - 32;

        void Bad(string reason, byte[] file, Action<byte[]> change)
        {
            var b = file.ToArray();
            change(b);
            var e = Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(b));
            Assert.Contains(reason, e.Message);
        }
        void U16(string reason, int pos, ushort v) => Bad(reason, ears, b => BinaryPrimitives.WriteUInt16LittleEndian(b.AsSpan(pos), v));
        void U32(string reason, int pos, uint v) => Bad(reason, ears, b => BinaryPrimitives.WriteUInt32LittleEndian(b.AsSpan(pos), v));
        void F32(string reason, int pos, float v) => Bad(reason, ears, b => BinaryPrimitives.WriteSingleLittleEndian(b.AsSpan(pos), v));

        Bad("unknown trailing data", ears, b => b[at] = (byte)'X');
        U16("version is not 1", at + 4, 2);
        U16("spring motion version is not 1", at + 6, 2);
        U32("payload length", at + 8, 1);
        U16("body count must be 1 or 2", head, 3);
        U16("reserved field must be 0", head + 2, 1);
        U32("must have the bind pose and the rests", head + 4, 0);
        U32("unknown flags", head + 4, 5);
        U32("name of the set it follows is truncated", head + 4, 3);
        U32("route count exceeds 16384", head + 8, 16385);
        U32("reserved field must be 0", head + 12, 1);
        Bad("bone has unknown flags", ears, b => b[flags] = 4);
        Bad("padding after the bone flags", ears, b => b[flags + own] = 1);
        F32("pose joint value is not a usable number", bind, float.NaN);
        F32("exceeds 100 m", female + 16, 101);
        U16("body reserved field must be 0", body + 2, 1);
        U16("more springs than the set has bones", body, 6);
        U16("spring joint is not an own bone of this set", spring, 17);
        U16("two springs move the same bone", second, 102);
        U16("not in the order of their joints", spring, 104);
        U16("settings count is out of range", spring + 2, (ushort)(BoneRig.SettingsFloats - 1));
        U16("settings count is out of range", spring + 2, (ushort)(BoneRig.MaxSettingsFloats + 1));
        U32("spring has unknown flags", spring + 4, 2);
        var n = 0;
        foreach (var spec in BoneRig.Settings)
            for (var k = 0; k < spec.FloatCount; k++, n++)
            {
                F32($"spring setting {spec.Name} is out of range", settings + n * 4, (float)spec.Max + 0.01f);
                F32($"spring setting {spec.Name} is out of range", settings + n * 4, (float)spec.Min - 0.01f);
                F32($"spring setting {spec.Name} is out of range", settings + n * 4, float.NaN);
            }
        Assert.Equal(BoneRig.SettingsFloats - 4, n);
        F32("frame is not a turn of length 1", settings + (n + 3) * 4, 3);
        Bad("source GUID is zero", ears, b => b.AsSpan(routes, 16).Clear());
        Bad("GUIDs are equal", ears, b => b.AsSpan(routes, 16).CopyTo(b.AsSpan(routes + 16)));

        var addon = Fixture("addon");
        var name = addon.Length - 28;
        Bad("name of the set it follows is empty", addon, b => b[name] = 0);
        Bad("name of the set it follows is truncated", addon, b => b[name] = 27);
        Bad("padding after the name of the set it follows", addon, b => b[^1] = 1);
        Bad("padding after the name of the set it follows", addon, b => b[name] = 24);
        Bad("unread trailing bytes", addon, b => b[name] = 22);
        Bad("unread trailing bytes", addon, b => b[Tag(b, "KRG1") + 12 + 4] = 1);

        var shapes = Fixture("shapes");
        Bad("source GUID is duplicated", shapes, b => b.AsSpan(b.Length - 64, 16).CopyTo(b.AsSpan(b.Length - 32)));
        Bad("not in the order of their source GUIDs", shapes, b => { var last = b[^64..^32]; b.AsSpan(b.Length - 32, 32).CopyTo(b.AsSpan(b.Length - 64)); last.CopyTo(b, b.Length - 32); });

        var rig = Tag(tail, "KRG1");
        Bad("rests of its own beside KST1's", tail, b => b[rig + 12 + 4] = 1);
        Bad("routes of its own beside KST1's", tail, b => b[rig + 12 + 8] = 1);
        Bad("different body counts", tail, b => b[rig + 12] = 2);
        Bad("spring moves a strand's bone", tail, b => b[rig + 12 + 16 + 4 + 4] = 104);
        Bad("cannot use swing with", ears, b => b[10] = 1);

        // a file cut off anywhere is refused, but for the ends of its blocks: what is left there is a whole set of the older kind
        foreach (var (file, ends) in new[] { (ears, new[] { at }), (addon, [Tag(addon, "KRG1")]), (tail, [Tag(tail, "KST1"), rig]) })
            for (var length = 0; length < file.Length; length++)
            {
                var cut = file[..length];
                if (ends.Contains(length)) Assert.False(BoneCooked.ReadSet(cut).HasRig);
                else Assert.Throws<InvalidDataException>(() => BoneCooked.ReadSet(cut));
            }

        // a later Kiln may give a spring more numbers: they are left alone
        var more = (byte[])[.. ears[..(settings + BoneRig.SettingsFloats * 4)], .. new byte[8], .. ears[second..]];
        BinaryPrimitives.WriteUInt16LittleEndian(more.AsSpan(spring + 2), (ushort)(BoneRig.SettingsFloats + 2));
        BinaryPrimitives.WriteUInt32LittleEndian(more.AsSpan(at + 8), (uint)(more.Length - head));
        var read = BoneCooked.ReadSet(more);
        Assert.Equal(BoneCooked.ReadSet(ears).Body(false).Springs[0].Settings, read.Body(false).Springs[0].Settings);
        Assert.Equal((ushort)103, read.Body(false).Springs[1].Joint);
    }

    [Fact]
    public void Json_gives_every_field_and_BoneSetInfo_gives_it_back()
    {
        var block = BlockJson.Parse<BoneSetBlock>("""
            {
              "name": "Long Ears",
              "model": "ears.gltf",
              "followProportions": true,
              "adjustable": true,
              "bones": { "horn": { "followProportions": false }, "tip_R": { "adjustable": false } },
              "rest": "ears.gltf",
              "springs": [
                { "bone": "ear_L", "stiffness": 18, "damping": 0.75, "inertia": { "vertical": 0.5, "angular": 0.25 }, "gravityScale": -0.5, "wind": 0.125, "drag": 1.5, "tilt": 2, "maxTilt": 12,
                  "squash": 0.25, "maxSquash": 0.125, "minOffset": [-0.0625, -0.03125, 0], "maxOffset": [0.015625, 0.0078125, 0.25], "scaleWithBoneSize": true },
                { "bone": "tip_L" },
                { "bone": "horn", "inertia": 0.5 }
              ],
              "female": { "rest": "ears.gltf", "springs": [] }
            }
            """);
        Assert.Equal(Ear, block.Springs[0]);
        Assert.Equal(new SpringBlock { Bone = "tip_L" }, block.Springs[1]);
        Assert.Equal(new SpringInertia(0.5, 0.5, 0.5), block.Springs[2].Inertia);

        var low = Add("ears", block);
        var info = Assert.Single(CharacterBones.Sets);
        Assert.Equal("Long Ears", info.DisplayName);
        Assert.Equal(["ear_L", "tip_L", "ear_R", "tip_R"], info.FollowingBones);
        Assert.Equal(["ear_L", "tip_L", "ear_R", "horn"], info.AdjustableBones);
        Assert.Equal(["ear_L", "tip_L", "horn"], info.Springs.Select(s => s.Bone));
        Assert.Empty(info.FemaleSprings);
        Assert.Empty(info.Strands);
        Assert.Equal((4, 4, 3), ((int)low.Json["boneSet"]!["following"]!, (int)low.Json["boneSet"]!["adjustable"]!, (int)low.Json["boneSet"]!["springs"]!));

        Assert.Null(info.FollowSprings);

        // left out numbers have their defaults
        var plain = info.Springs[1];
        Assert.Equal((16, 0.85, new SpringInertia(1), 0, 0, 0), (plain.Stiffness, plain.Damping, plain.Inertia, plain.GravityScale, plain.Wind, plain.Drag));
        Assert.Equal((0, 10, 0, 0.05, false), (plain.Tilt, plain.MaxTilt, plain.Squash, plain.MaxSquash, plain.ScaleWithBoneSize));
        Assert.Equal((new Vector3(-0.02f), new Vector3(0.02f)), (plain.MinOffset, plain.MaxOffset));

        // and written again it is the same block
        var again = BlockJson.Parse<BoneSetBlock>(JsonSerializer.Serialize(block, BlockJson.SharedOptions));
        Assert.Equal(block.Springs, again.Springs);
        Assert.Equal(block.Bones, again.Bones);
    }

    [Theory]
    [InlineData("""{"bone":"ear_L","followSprings":"a:b"}""")]
    [InlineData("""{"bone":"ear_L","inertia":[1,1,1]}""")]
    [InlineData("""{"bone":"ear_L","inertia":{"x":1}}""")]
    [InlineData("""{"bone":"ear_L","inertia":{"linear":"1"}}""")]
    [InlineData("""{"bone":"ear_L","minOffset":[0,0]}""")]
    [InlineData("""{"bone":"ear_L","minOffset":-0.1}""")]
    [InlineData("""{"bone":"ear_L","omega":4}""")]
    [InlineData("""{"bone":"ear_L","gravity":1}""")]
    [InlineData("""{"bone":"ear_L","frame":[0,0,0,1]}""")]
    public void Json_a_spring_does_not_take_is_refused(string spring) =>
        Assert.Throws<JsonException>(() => BlockJson.Parse<BoneSetBlock>($$"""{"model":"ears.gltf","springs":[{{spring}}]}"""));

    /// <summary>The table has twins in the schema, the cook and the native reader: this holds it to the schema, the launcher's tests hold the schema to the cook.</summary>
    [Fact]
    public void The_table_of_a_springs_numbers_is_the_schemas()
    {
        var properties = JsonNode.Parse(File.ReadAllText(Path.Combine(BlockRangeTests.Repo(), "schema/kiln-blocks.schema.json")))!["$defs"]!["spring"]!["properties"]!.AsObject();
        Assert.Equal(["bone", .. BoneRig.Settings.Select(s => s.Name), "scaleWithBoneSize"], properties.Select(p => p.Key));
        var values = BoneRig.Values(new SpringBlock { Bone = "a" });
        var n = 0;
        foreach (var spec in BoneRig.Settings)
        {
            var p = properties[spec.Name]!;
            var range = spec.Name == "inertia" ? p["anyOf"]![0]! : spec.FloatCount == 3 ? p["items"]! : p;
            Assert.Equal((spec.Min, spec.Max), ((double)range["minimum"]!, (double)range["maximum"]!));
            var fallback = p["default"] is JsonArray list ? list[0]! : p["default"]!;
            Assert.Equal(spec.Default, (double)fallback);
            for (var k = 0; k < spec.FloatCount; k++) Assert.Equal((float)spec.Default, (float)values[n++]);
        }
        Assert.Equal(22, BoneRig.SettingsFloats);
        Assert.Equal(BoneRig.SettingsFloats, n + 4);
    }

    [Fact]
    public void Each_number_is_held_to_its_range_and_the_message_names_it()
    {
        foreach (var spec in BoneRig.Settings)
            for (var k = 0; k < spec.FloatCount; k++)
            {
                var part = spec.Name == "inertia" ? new[] { "linear", "vertical", "angular" }[k] : null;
                BoneSetBlock With(double v)
                {
                    JsonNode value = spec.FloatCount == 1 ? v
                        : part != null ? new JsonObject { [part] = v }
                        : new JsonArray([.. Enumerable.Range(0, 3).Select(i => (JsonNode)(i == k ? v : 0.0))]);
                    var spring = new JsonObject { ["bone"] = "ear_L", [spec.Name] = value };
                    if (spec.Name == "wind") spring["drag"] = 1;  // it needs one
                    return BlockJson.Parse<BoneSetBlock>(new JsonObject { ["model"] = "ears.gltf", ["springs"] = new JsonArray(new JsonObject { ["bone"] = "horn" }, spring) }.ToJsonString());
                }
                var field = $"springs[1].{spec.Name}{(part != null ? "." + part : spec.FloatCount == 3 ? $"[{k}]" : "")}";
                Compiler.Lower(_mod, "good", With(spec.Min));
                Compiler.Lower(_mod, "good", With(spec.Max));
                Assert.Contains("is outside [", Refused(With(spec.Min - 0.01), field));
                Assert.Contains("is outside [", Refused(With(spec.Max + 0.01), field));
            }
        Assert.Contains("0.3 is outside [-1, 0]", Refused(new BoneSetBlock { Model = "ears.gltf", Springs = [new() { Bone = "ear_L", MinOffset = new(0, 0.3f, 0) }] }, "springs[0].minOffset[1]"));
        Refused(new BoneSetBlock { Model = "ears.gltf", Springs = [new() { Bone = "ear_L", Stiffness = double.NaN }] }, "springs[0].stiffness");
        Refused(new BoneSetBlock { Model = "ears.gltf", Female = new() { Springs = [new() { Bone = "ear_L", Drag = -1 }] } }, "female.springs[0].drag");
    }

    [Fact]
    public void Wind_without_drag_would_do_nothing_and_is_refused()
    {
        BoneSetBlock With(double wind, double drag) => new() { Model = "ears.gltf", Springs = [new() { Bone = "ear_L", Wind = wind, Drag = drag }] };
        Assert.Equal("wind takes hold through drag: give drag a number above 0", Refused(With(0.5, 0), "springs[0].wind"));
        Assert.Contains("give drag a number", Refused(new BoneSetBlock { Model = "ears.gltf", Female = new() { Springs = With(1, 0).Springs } }, "female.springs[0].wind"));
        Compiler.Lower(_mod, "good", With(0.5, 0.1));
        Compiler.Lower(_mod, "good", With(0, 0));
    }

    /// <summary>In C# as in JSON: a movement nobody names is taken up as it is.</summary>
    [Fact]
    public void What_an_inertia_leaves_out_is_1()
    {
        var sideways = new SpringInertia(1, 1, 0.6);
        Assert.Equal(sideways, new SpringInertia { Angular = 0.6 });
        Assert.Equal(sideways, new SpringInertia(Angular: 0.6));
        Assert.Equal(sideways, BlockJson.Parse<BoneSetBlock>("""{"model":"ears.gltf","springs":[{"bone":"ear_L","inertia":{"angular":0.6}}]}""").Springs[0].Inertia);
        Assert.Equal(new SpringInertia(1, 1, 1), new SpringInertia());
        Assert.Equal(new SpringInertia(1, 1, 1), new SpringBlock().Inertia);
        Assert.Equal(new SpringInertia(0.5, 0.5, 0.5), new SpringInertia(0.5));
        Assert.Equal(new SpringInertia(0, 0, 0), default(SpringInertia));  // no constructor runs: the one way to all 0 without writing it
    }

    [Fact]
    public void What_does_not_go_together_is_refused_at_its_field()
    {
        BoneSetBlock ears = new() { Model = "ears.gltf" }, tail = new() { Model = "tail.gltf" };
        StrandBlock line = new() { RootJoint = "tail_0", TipJoint = "tail_2" };
        SpringBlock On(string bone) => new() { Bone = bone };
        Dictionary<string, BoneRules> Rule(string bone, bool? follow = null, bool? adjust = null) => new() { [bone] = new() { FollowProportions = follow, Adjustable = adjust } };

        // names
        Assert.Contains("missing", Refused(ears with { Springs = [new()] }, "springs[0].bone"));
        Assert.Contains("nearest: \"ear_L\"", Refused(ears with { Springs = [On("ear_l")] }, "springs[0].bone"));
        Assert.Contains("a bone of the player's", Refused(ears with { Springs = [On("j17_Head")] }, "springs[0].bone"));
        Assert.Contains("has a spring already (springs[0])", Refused(ears with { Springs = [On("horn"), On("horn")] }, "springs[1].bone"));
        Assert.Contains("no bone of the set's own", Refused(ears with { Female = new() { Springs = [On("wing")] } }, "female.springs[0].bone"));
        Assert.Contains("no bone of the set's own", Refused(ears with { Bones = Rule("wing", follow: true) }, "bones.wing"));
        Assert.Contains("a bone of the player's", Refused(ears with { Bones = Rule("j1_Pelvis", adjust: true) }, "bones.j1_Pelvis"));

        // a spring on a strand's bone, also on one between its ends, for each body
        Assert.Contains("is a bone of the strand \"tail_0\" to \"tail_2\" (strands[0])", Refused(tail with { Strands = [line], Springs = [On("tail_1")] }, "springs[0].bone"));
        Assert.Contains("(female.strands[0])", Refused(tail with { Strands = [line with { TipJoint = "tail_1" }], Springs = [On("tail_2")], Female = new() { Strands = [line] } }, "springs[0].bone"));
        Assert.Contains("(strands[0])", Refused(tail with { Strands = [line], Springs = [On("pouch")], Female = new() { Springs = [On("tail_2")] } }, "female.springs[0].bone"));

        // the game moves swinging bones itself
        var swing = new[] { new ModelChainBlock { RootJoint = "tail_0", TipJoint = "tail_2" } };
        Assert.Contains("cannot be used with swing", Refused(tail with { Swing = swing, Springs = [On("pouch")] }, "springs"));
        Assert.Contains("cannot be used with swing", Refused(tail with { Swing = swing, FollowProportions = true }, "followProportions"));
        Assert.Contains("cannot be used with swing", Refused(tail with { Swing = swing, Adjustable = true }, "adjustable"));
        Assert.Contains("cannot be used with swing", Refused(tail with { Swing = swing, Bones = Rule("pouch", follow: true) }, "bones"));

        // rest and female need something Kiln moves
        Assert.Contains("only for bone sets with strands, followProportions, adjustable or springs", Refused(ears with { Rest = "ears.gltf" }, "rest"));
        Assert.Contains("only for bone sets with", Refused(ears with { Rest = "ears.gltf", Bones = Rule("horn", follow: false) }, "rest"));
        Assert.Contains("only for bone sets with", Refused(ears with { Female = new() { Rest = "ears.gltf" } }, "female"));
        Assert.Contains("no strands of its own", Refused(tail with { Adjustable = true, Female = new() { Strands = [line] } }, "female.strands"));
        Compiler.Lower(_mod, "good", ears with { Rest = "ears.gltf", Bones = Rule("horn", adjust: true) });
        Compiler.Lower(_mod, "good", ears with { Female = new() { Springs = [On("horn")] } });

        // a rest has the same bones here too
        Assert.Contains("ear_L", Refused(ears with { Adjustable = true, Rest = "tail.gltf" }, "rest"));
    }

    [Fact]
    public void A_set_says_whose_springs_it_follows()
    {
        var block = BlockJson.Parse<BoneSetBlock>("""{ "model": "ears.gltf", "springs": [{ "bone": "ear_L" }], "followSprings": "refined-bodies:body-bones" }""");
        Assert.Equal("refined-bodies:body-bones", block.FollowSprings);
        var low = Add("addon", block);  // the other mod isn't there, and nothing is wrong
        Assert.Empty(_mod.Warnings);
        Assert.Equal("refined-bodies:body-bones", Assert.Single(CharacterBones.Sets).FollowSprings);
        Assert.Equal("refined-bodies:body-bones", (string)low.Json["boneSet"]!["followSprings"]!);
        Compiler.Lower(_mod, "hers", new BoneSetBlock { Model = "ears.gltf", Female = new() { Springs = [new() { Bone = "horn" }] }, FollowSprings = $"{ModId}:addon" });

        foreach (var name in new[] { "", "body-bones", ":b", "a:", "a:b:c", "A:b", "a:b c", "-a:b", "a:b/c" })
            Assert.Contains("write \"<mod id>:<set>\"", Refused(block with { FollowSprings = name }, "followSprings"));
        Assert.Contains("is this set itself", Refused(block with { FollowSprings = $"{ModId}:bad" }, "followSprings"));
        Assert.Contains("only for bone sets with springs", Refused(block with { Springs = [], Adjustable = true }, "followSprings"));
        Assert.Contains("only for bone sets with springs", Refused(block with { Springs = [], Female = new() { Springs = [] }, Adjustable = true }, "followSprings"));
    }

    [Fact]
    public void A_set_without_the_fields_is_as_it_was()
    {
        string[] keys = ["number", "bones", "swinging", "strands", "cooked", "windy"];
        foreach (var (name, block) in new (string, BoneSetBlock)[]
        {
            ("plain", new() { Model = "ears.gltf" }),
            ("swings", new() { Model = "tail.gltf", Swing = [new() { RootJoint = "tail_0", TipJoint = "tail_2" }] }),
            ("strands", new() { Model = "tail.gltf", Strands = [new() { RootJoint = "tail_0", TipJoint = "tail_2" }] }),
            ("says-no", new() { Model = "ears.gltf", Bones = new Dictionary<string, BoneRules> { ["horn"] = new() { Adjustable = false } } }),
        })
        {
            var low = Add(name, block);
            Assert.Equal(keys, low.Json["boneSet"]!.AsObject().Select(p => p.Key));
            Assert.Null(BoneCatalog.FindSet($"{ModId}:{name}")!.Rig);
        }
        Assert.All(CharacterBones.Sets, s =>
        {
            Assert.Empty(s.FollowingBones);
            Assert.Empty(s.AdjustableBones);
            Assert.Empty(s.Springs);
            Assert.Empty(s.FemaleSprings);
        });

        // the file without a KRG1 reads as before, and its bytes are those the writer gives without a rig
        var tail = Fixture("tail");
        var older = BoneCooked.ReadSet(tail[..Tag(tail, "KRG1")]);
        Assert.True(older is { HasStrands: true, HasRig: false });
        Assert.Empty(older.BoneFlags);
        Assert.Empty(older.Body(false).Springs);
    }

    [Theory]
    [InlineData("shapes")]
    [InlineData("ears")]
    [InlineData("addon")]
    [InlineData("tail")]
    public void A_cooked_set_says_the_same_from_its_block_and_from_its_file(string name)
    {
        Compiler.BonesDrawnHere = () => true;
        Cook(name, Fixture(name));
        BlocksStartup.FollowStrandSets();  // as if only assets/cook.json named it
        var file = BoneCatalog.FindSet($"{ModId}:{name}")!;
        Assert.EndsWith(name + ".kbones", file.Cooked);
        Assert.True(file.StrandModels > 0);

        Add(name, Block(name));
        Assert.Empty(_mod.Warnings);
        var block = Assert.Single(BoneCatalog.Sets);
        Assert.Equal((file.Cooked, file.StrandModels, file.FollowSprings), (block.Cooked, block.StrandModels, block.FollowSprings));
        Assert.Equal(block.Bones, file.Bones);
        Assert.Equal(block.Rig!.Following, file.Rig!.Following);
        Assert.Equal(block.Rig.Adjustable, file.Rig.Adjustable);
        Assert.Equal(block.Rig.Springs.OrderBy(s => file.Joints[s.Bone]), file.Rig.Springs);
        Assert.Equal(block.Rig.FemaleSprings, file.Rig.FemaleSprings.OrderBy(s => block.Rig.FemaleSprings.ToList().FindIndex(x => x.Bone == s.Bone)));
    }

    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public void A_set_cooked_before_or_after_the_fields_were_given_asks_for_a_cook(bool cookedWith)
    {
        Compiler.BonesDrawnHere = () => true;
        var ears = Fixture("ears");
        Cook("ears", cookedWith ? ears : ears[..Tag(ears, "KRG1")]);
        Add("ears", cookedWith ? new BoneSetBlock { Model = "ears.gltf" } : Block("ears"));
        var warning = Assert.Single(_mod.Warnings);
        Assert.Contains($"was cooked {(cookedWith ? "with" : "without")} followProportions, adjustable or springs", warning);
        Assert.Contains("kiln cook", warning);
        Assert.Equal("", BoneCatalog.FindSet($"{ModId}:ears")!.Cooked);
    }
}
