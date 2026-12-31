// SPDX-License-Identifier: MIT
// The bones of mods' sets that a character's look adjusts (KILNX037, 0.2.0-dev.33.46): BoneAdjustment and BodyShape.OwnBones (checks,
// copies, equality by value), the saved look (a shape without them byte for byte as before, names of a missing mod kept), names to
// rows through the catalogue or a mod's cooked file, server profiles, kiln:own-bone-shapes frames, and OwnBoneShapeSync on a server, a
// host and a joined client (fake network and native sink).
using System.Buffers.Binary;
using System.Numerics;
using System.Text;
using System.Text.Json;
using Kiln;
using Xunit;

namespace VisualsTests;

[Collection("VisualsRuntime")]
public sealed class OwnBoneShapeTests : IDisposable
{
    private sealed class FakeSink : IOwnShapeSink
    {
        public readonly List<(uint Entity, OwnBoneRow[] Rows)> Calls = [];
        public readonly Dictionary<uint, OwnBoneRow[]> Drawn = [];

        public void Shapes(uint entity, IReadOnlyList<OwnBoneRow> rows)
        {
            Calls.Add((entity, [.. rows]));
            if (rows.Count == 0) Drawn.Remove(entity);
            else Drawn[entity] = [.. rows];
        }
    }

    private sealed class FakeHost : IOwnBoneHost
    {
        public bool IsServer { get; set; } = true;
        public bool IsClient { get; set; }
        public uint ClientWorldSession { get; set; }
        public int MaxMessageBytes { get; set; } = OwnBoneWire.MaxMessageBytes;
        public long TickMs { get; set; } = 1000;
        public IOwnShapeSink? Sink { get; set; }
        public readonly List<(ushort Message, byte[] Body)> Broadcasts = [];
        public readonly List<(object Peer, ushort Message, byte[] Body)> Sent = [];
        public readonly List<string> Logs = [];

        public void Broadcast(ushort message, byte[] body) => Broadcasts.Add((message, body));
        public void Send(object peer, ushort message, byte[] body) => Sent.Add((peer, message, body));
        public void Log(LogLevel level, string text) => Logs.Add($"{level}: {text}");
    }

    private readonly FakeHost _host = new();
    private readonly FakeSink _sink = new();
    private readonly string _folder = Directory.CreateTempSubdirectory("kiln-own-bone-shapes").FullName;
    private static readonly EntityId P = new(10), Q = new(11);

    public OwnBoneShapeTests()
    {
        BoneCatalog.Reset();
        OwnBoneFiles.ResetForTests();
        OwnBoneFiles.DirectoryOf = static _ => null;
        OwnBoneShapeSync.Reset(_host);
    }

    public void Dispose()
    {
        OwnBoneShapeSync.Reset();
        OwnBoneFiles.ResetForTests();
        BoneCatalog.Reset();
        Directory.Delete(_folder, recursive: true);
    }

    private static BoneSetEntry Elf(bool cooked = true) => BoneEntries.Set("elf", "head", ["ear_L", "ear_R", "horn"], cooked: cooked);

    private static BodyShape Shape(params (string Name, BoneAdjustment Bone)[] bones) => new() { OwnBones = bones.ToDictionary(b => b.Name, b => b.Bone) };

    private static BoneAdjustment Long(float y) => new() { Scale = new(1, y, 1) };

    private static BodyShape Ears(float y) => Shape(("elf:head/ear_L", Long(y)), ("elf:head/ear_R", Long(y)));

    // ---- the types ----

    [Theory]
    [InlineData(0f)]
    [InlineData(-1f)]
    [InlineData(1000.1f)]
    [InlineData(float.NaN)]
    [InlineData(float.PositiveInfinity)]
    public void A_scale_is_above_zero_and_at_most_1000_on_every_axis(float bad)
    {
        foreach (var scale in new Vector3[] { new(bad, 1, 1), new(1, bad, 1), new(1, 1, bad) })
            Assert.Throws<ArgumentOutOfRangeException>(() => new BoneAdjustment { Scale = scale });
        Assert.Equal(new Vector3(1000), new BoneAdjustment { Scale = new(1000) }.Scale);
    }

    [Fact]
    public void An_offset_stays_within_100_metres_and_a_turn_is_a_turn()
    {
        foreach (var offset in new Vector3[] { new(100.1f, 0, 0), new(0, -80, 80), new(float.NaN, 0, 0), new(0, float.NegativeInfinity, 0) })
            Assert.Throws<ArgumentOutOfRangeException>(() => new BoneAdjustment { Offset = offset });
        Assert.Equal(new Vector3(0, 100, 0), new BoneAdjustment { Offset = new(0, 100, 0) }.Offset);
        foreach (var turn in new Quaternion[] { default, new(float.NaN, 0, 0, 1), new(0, float.PositiveInfinity, 0, 1) })
            Assert.Throws<ArgumentException>(() => new BoneAdjustment { Rotation = turn });
        Assert.Throws<ArgumentException>(() => BoneAdjustment.Euler(float.NaN, 0, 0));
        Assert.Equal(1f, new BoneAdjustment { Rotation = new(0, 3, 0, 4) }.Rotation.Length(), 6);
        Assert.Equal(Quaternion.Identity, new BoneAdjustment { Rotation = new(0, 0, 0, -1) }.Rotation);   // the same turn
        var once = BoneAdjustment.Euler(12.5f, -33, 71).Rotation;
        Assert.Equal(once, new BoneAdjustment { Rotation = once }.Rotation);                              // to the bit: a saved look doesn't creep
        Assert.Equal(BoneTurn.Euler(10, 20, 30).Rotation, BoneAdjustment.Euler(10, 20, 30).Rotation);
    }

    [Fact]
    public void An_adjustment_left_alone_changes_nothing_and_says_so()
    {
        var none = new BoneAdjustment();
        Assert.Equal((Vector3.Zero, Quaternion.Identity, Vector3.One), (none.Offset, none.Rotation, none.Scale));
        Assert.True(none.IsNormal);
        Assert.Equal("Unchanged", none.DisplayName);
        Assert.Equal("size 1.5", new BoneAdjustment { Scale = new(1.5f) }.DisplayName);
        Assert.Equal("moved 0 0.02 0 m, turned 15°, size 1 1.3 1",
            (BoneAdjustment.Euler(15, 0, 0) with { Offset = new(0, 0.02f, 0), Scale = new(1, 1.3f, 1) }).ToString());
        Assert.False(BoneAdjustment.Euler(1, 0, 0).IsNormal);
        Assert.Equal(Long(2), Long(2));
        Assert.NotEqual(Long(2), Long(3));
    }

    [Fact]
    public void The_own_bones_are_copied_checked_and_never_null()
    {
        Assert.Empty(BodyShape.Normal.OwnBones);
        Assert.Empty(new BodyShape { OwnBones = null! }.OwnBones);
        var source = new Dictionary<string, BoneAdjustment> { ["elf:head/ear_L"] = Long(1.3f), ["elf:head/horn"] = new() };
        var shape = new BodyShape { OwnBones = source };
        source["elf:head/ear_L"] = Long(9);
        source["elf:head/ear_R"] = Long(9);
        var one = Assert.Single(shape.OwnBones);   // the horn changed nothing: dropped
        Assert.Equal(("elf:head/ear_L", 1.3f), (one.Key, one.Value.Scale.Y));
        Assert.False(shape.OwnBones is Dictionary<string, BoneAdjustment>);

        foreach (var name in new[] { "", "ear_L", "head/ear_L", "elf:head", "elf:head/", ":head/ear", "elf:/ear", "elf:head/ear.L", "elf:head/a/b", "elf:x:y/ear", "e lf:head/ear",
                     "elf:head/" + new string('a', 300) })
            Assert.Throws<ArgumentException>(() => Shape((name, Long(2))));
        Assert.Throws<ArgumentException>(() => Shape(("elf:head/ear_L", null!)));

        static BodyShape Many(int n) => Shape([.. Enumerable.Range(0, n).Select(i => ($"elf:head/b{i}", Long(2)))]);
        Assert.Equal(256, Many(256).OwnBones.Count);
        Assert.Contains("256", Assert.Throws<ArgumentException>(() => Many(257)).Message);
    }

    [Fact]
    public void Own_bones_are_part_of_the_shape_its_equality_and_its_name()
    {
        var a = Shape(("elf:head/ear_L", Long(1.3f)), ("elf:head/horn", BoneAdjustment.Euler(0, 0, 15)));
        var b = Shape(("elf:head/horn", BoneAdjustment.Euler(0, 0, 15)), ("elf:head/ear_L", Long(1.3f)));
        Assert.True(a == b);
        Assert.Equal(a.GetHashCode(), b.GetHashCode());
        Assert.NotEqual(a, Shape(("elf:head/ear_L", Long(1.3f))));
        Assert.NotEqual(a, Shape(("elf:head/ear_L", Long(1.4f)), ("elf:head/horn", BoneAdjustment.Euler(0, 0, 15))));
        Assert.NotEqual(a, Shape(("elf:head/ear_R", Long(1.3f)), ("elf:head/horn", BoneAdjustment.Euler(0, 0, 15))));
        Assert.NotEqual(a, a with { Height = 1.1f });
        Assert.True(Shape(("elf:head/horn", new())) == BodyShape.Normal);
        Assert.False(a.IsNormal);
        Assert.True((a with { OwnBones = null! }).IsNormal);
        var look = new CharacterLook { NewProportions = true, Shape = a };
        Assert.Equal(look, look with { Shape = b });
        Assert.NotEqual(look, look with { Shape = BodyShape.Normal });

        Assert.Equal("Height 1, elf:head/ear_L (size 1 1.3 1), elf:head/horn (turned 15°)", a.DisplayName);
        Assert.EndsWith("b2 (size 1 2 1), 2 more own bones", Shape([.. Enumerable.Range(0, 5).Select(i => ($"elf:head/b{i}", Long(2)))]).DisplayName);
    }

    // ---- the saved look ----

    private static readonly JsonSerializerOptions Saved = new() { IncludeFields = true, WriteIndented = false };   // Kiln.Saves'

    private const string Before =
        "{\"Body\":null,\"Preset\":0,\"Voice\":0,\"Hair\":0,\"Beard\":0,\"HairColor\":0,\"BeardColor\":0,\"Skin\":0,\"EyeBrows\":0," +
        "\"Eyes\":0,\"Shape\":{\"Height\":1.2,\"Width\":1.1,\"Labels\":null,\"Colliders\":null,\"Step\":null,\"Camera\":null," +
        "\"Proportions\":{\"Legs\":{\"Length\":0.75,\"Thickness\":1.3}}}}";

    [Fact]
    public void A_shape_without_own_bones_saves_byte_for_byte_as_before_and_an_old_save_reads()
    {
        var shape = new BodyShape { Height = 1.2f, Width = 1.1f, Proportions = new() { Legs = new(0.75f, 1.3f) } };
        var overlay = new LookOverlayValue { Shape = LookShapeValue.From(shape) };
        Assert.Equal(Before, JsonSerializer.Serialize(overlay, Saved));
        Assert.Equal(Before, JsonSerializer.Serialize(overlay.Copy(), Saved));
        var read = JsonSerializer.Deserialize<LookOverlayValue>(Before, Saved)!;
        Assert.Equal(shape, read.ShapeOf());
        Assert.Empty(read.ShapeOf().OwnBones);
        Assert.Equal(Before, JsonSerializer.Serialize(read, Saved));
    }

    [Fact]
    public void Own_bones_save_by_name_with_only_what_isnt_the_default_and_read_back()
    {
        var shape = Shape(("elf:head/horn", new() { Offset = new(0, 0.5f, 0), Rotation = new(0, 0.6f, 0, 0.8f) }), ("elf:head/ear_L", Long(1.5f)));
        var json = JsonSerializer.Serialize(LookShapeValue.From(shape), Saved);
        Assert.EndsWith("\"OwnBones\":{\"elf:head/ear_L\":{\"s\":[1,1.5,1]},\"elf:head/horn\":{\"o\":[0,0.5,0],\"r\":[0,0.6,0,0.8]}}}", json);
        var read = new LookOverlayValue { Shape = JsonSerializer.Deserialize<LookShapeValue>(json, Saved)! };
        Assert.Equal(shape, read.ShapeOf());
        Assert.Equal(shape, read.Copy().ShapeOf());
        Assert.False(read.IsEmpty);
        Assert.True(read.SameAs(read.Copy()));
        var other = read.Copy();
        other.Shape!.OwnBones!.Remove("elf:head/horn");
        Assert.False(read.SameAs(other));
        Assert.Equal(shape, read.ShapeOf());   // the copy's change is its own
        // saved, read and saved again: the same bytes, however often
        Assert.Equal(json, JsonSerializer.Serialize(LookShapeValue.From(read.ShapeOf()), Saved));
        var turned = Shape(("elf:head/horn", BoneAdjustment.Euler(12.5f, -33, 71)));
        var once = JsonSerializer.Serialize(LookShapeValue.From(turned), Saved);
        Assert.Equal(once, JsonSerializer.Serialize(LookShapeValue.From(JsonSerializer.Deserialize<LookShapeValue>(once, Saved)!.ToShape()), Saved));
    }

    [Fact]
    public void A_missing_mods_names_stay_in_the_look_and_the_save()
    {
        Assert.Null(BoneCatalog.FindSet("gone:set"));
        var shape = Shape(("gone:set/tail", Long(2)), ("elf:head/ear_L", Long(1.5f)));
        var json = JsonSerializer.Serialize(LookShapeValue.From(shape), Saved);
        var read = JsonSerializer.Deserialize<LookShapeValue>(json, Saved)!;
        Assert.Equal(shape, read.ToShape());
        // another part of the size changed, as a barber or a mod does it
        var taller = read.ToShape() with { Height = 1.1f };
        Assert.Contains("gone:set/tail", JsonSerializer.Serialize(LookShapeValue.From(taller), Saved));
    }

    [Fact]
    public void An_edited_save_keeps_what_it_can()
    {
        const string json = "{\"Height\":1,\"OwnBones\":{\"elf:head/ear_L\":{\"s\":[1,-2,1],\"o\":[0,0.1,0]},\"elf:head/ear_R\":{\"r\":[0,0,0]},\"ear\":{\"s\":[2,2,2]}," +
                            "\"elf:head/horn\":null,\"elf:head/tip\":{\"o\":[0,0.2,0],\"new\":1}}}";
        var read = JsonSerializer.Deserialize<LookShapeValue>(json, Saved)!;
        var bones = read.ToShape().OwnBones;
        Assert.Equal(["elf:head/ear_L", "elf:head/tip"], bones.Keys.Order(StringComparer.Ordinal));
        Assert.Equal(new BoneAdjustment { Offset = new(0, 0.1f, 0) }, bones["elf:head/ear_L"]);
    }

    // ---- names and numbers ----

    [Fact]
    public void Names_become_rows_by_set_and_joint_and_rows_names_again()
    {
        var elf = Elf();
        var ram = BoneEntries.Set("ram", "horns", ["left"]);
        var idle = new List<(string Name, string Why)>();
        var shape = Shape(("ram:horns/left", Long(3)), ("elf:head/horn", Long(2)), ("elf:head/ear_L", Long(1.5f)), ("elf:head/nose", Long(2)), ("gone:set/tail", Long(2)));
        var rows = OwnBoneNames.Rows(shape.OwnBones, idle);
        Assert.Equal(new (uint, ushort, float)[] { (elf.Number, 102, 1.5f), (elf.Number, 104, 2), (ram.Number, 102, 3) }.OrderBy(r => r.Item1).ThenBy(r => r.Item2),
            rows.Select(r => (r.Set, r.Joint, r.Scale.Y)));
        Assert.Equal(("elf:head/nose", "the set has no such bone"), Assert.Single(idle));   // "gone" isn't loaded: nobody's mistake
        var named = OwnBoneNames.Named(rows);
        Assert.Equal(["elf:head/ear_L", "elf:head/horn", "ram:horns/left"], named.Keys.Order(StringComparer.Ordinal));
        Assert.Equal(shape.OwnBones["elf:head/horn"], named["elf:head/horn"]);
        BoneCatalog.Forget("ram");
        Assert.DoesNotContain("ram:horns/left", OwnBoneNames.Named(rows).Keys);
    }

    [Fact]
    public void A_renamed_set_takes_both_names_and_the_one_it_has_now_wins()
    {
        var renamed = Elf() with { Name = "crown", Number = BoneCatalog.Number("elf:crown"), Was = "head" };
        BoneCatalog.Reset();
        BoneCatalog.Register(renamed);
        Assert.Equal("elf:crown", BoneCatalog.FindSet("elf:head")?.Full);   // the block's "was"
        var old = Assert.Single(OwnBoneNames.Rows(Shape(("elf:head/horn", Long(2))).OwnBones));
        Assert.Equal((BoneCatalog.Number("elf:crown"), 2f), (old.Set, old.Scale.Y));
        var both = Assert.Single(OwnBoneNames.Rows(Shape(("elf:head/horn", Long(2)), ("elf:crown/horn", Long(3))).OwnBones));
        Assert.Equal(3f, both.Scale.Y);
    }

    /// <summary>A cooked set as far as Kiln.Visuals reads one: KBN1, its bones, their names, and blocks with these tags.</summary>
    internal static byte[] Cooked(string full, string[] bones, params string[] blocks)
    {
        using var s = new MemoryStream();
        using var w = new BinaryWriter(s);
        w.Write("KBN1"u8);
        w.Write((ushort)1);
        w.Write((ushort)102);
        w.Write((ushort)bones.Length);
        w.Write((ushort)0);
        w.Write(new byte[32]);
        w.Write(BoneCatalog.Number(full));
        w.Write(new byte[48 * bones.Length]);
        foreach (var b in bones) { w.Write(Encoding.UTF8.GetBytes(b)); w.Write((byte)0); }
        foreach (var block in blocks)                                              // "KRG1:horn": the bones a look adjusts
        {
            var (tag, adjustable) = (block[..4], block.Length > 4 ? block[5..].Split(',') : []);
            var body = tag == "KRG1" ? new byte[16 + bones.Length + 3 & ~3] : new byte[8];
            foreach (var b in adjustable) body[16 + Array.IndexOf(bones, b)] = 3;
            w.Write(Encoding.ASCII.GetBytes(tag));
            w.Write((ushort)1);
            w.Write((ushort)1);
            w.Write((uint)body.Length);
            w.Write(body);
        }
        w.Flush();
        return s.ToArray();
    }

    private string Mod(string id, string set, byte[] file)
    {
        var dir = Path.Combine(_folder, id);
        var cooked = Directory.CreateDirectory(Path.Combine(dir, "assets", "cooked")).FullName;
        File.WriteAllBytes(Path.Combine(cooked, set + ".kbones"), file);
        return dir;
    }

    [Fact]
    public void A_cooked_file_says_its_bones_and_whether_it_has_the_rig_block()
    {
        var file = OwnBoneFiles.Parse(new MemoryStream(Cooked("elf:head", ["ear_L", "horn"], "KST1", "KRG1")))!;
        Assert.Equal((BoneCatalog.Number("elf:head"), 102, 103, true), (file.Number, file.Joints["ear_L"], file.Joints["horn"], file.Rig));
        Assert.Empty(file.Adjustable!);
        var some = Cooked("elf:head", ["ear_L", "horn", "tip"], "KST1", "KRG1:ear_L,tip");
        Assert.Equal(["ear_L", "tip"], OwnBoneFiles.Parse(new MemoryStream(some))!.Adjustable!.Order(StringComparer.Ordinal));
        var cut = OwnBoneFiles.Parse(new MemoryStream(some[..^2]))!;                                          // the block is cut off: not known
        Assert.Equal((true, true), (cut.Rig, cut.Adjustable is null));
        Assert.False(OwnBoneFiles.Parse(new MemoryStream(Cooked("elf:head", ["ear_L"], "KST1")))!.Rig);
        Assert.False(OwnBoneFiles.Parse(new MemoryStream(Cooked("elf:head", ["ear_L"])))!.Rig);
        var good = Cooked("elf:head", ["ear_L", "horn"], "KRG1");
        for (var n = 0; n < 48 + 96 + 11; n++) Assert.Null(OwnBoneFiles.Parse(new MemoryStream(good[..n])));   // cut off anywhere in bones and names
        Assert.Null(OwnBoneFiles.Parse(new MemoryStream(Cooked("elf:head", ["ear_L", "ear_L"]))));
        good[4] = 2;                                                                                          // another version
        Assert.Null(OwnBoneFiles.Parse(new MemoryStream(good)));
    }

    [Fact]
    public void A_server_reads_the_joints_from_the_mods_cooked_file()
    {
        OwnBoneFiles.DirectoryOf = id => id == "elf" ? Path.Combine(_folder, "elf") : null;
        var shape = Ears(1.5f);
        OwnBoneShapeSync.Set(P, shape);                                           // neither the set nor a file: nothing to send
        Assert.Empty(_host.Broadcasts);
        Assert.Contains(_host.Logs, l => l.StartsWith("Warn") && l.Contains("elf:head/ear_L") && l.Contains("no such bone set"));
        Assert.Contains("elf:head/ear_R", Assert.Single(_host.Logs));             // two ears, one line

        OwnBoneShapeSync.ServerTick();
        Mod("elf", "head", Cooked("elf:head", ["ear_L", "ear_R"], "KRG1:ear_L,ear_R"));   // cooked while the server runs
        OwnBoneShapeSync.ServerTick();
        Assert.Empty(_host.Broadcasts);                                           // looked up a moment ago
        _host.TickMs += 1000;
        OwnBoneShapeSync.ServerTick();
        var rows = Assert.Single(Decode(Assert.Single(_host.Broadcasts).Body)).Rows;
        Assert.Equal(new ushort[] { 102, 103 }, rows.Select(r => r.Joint));

        Elf(cooked: false);                                                       // the catalogue of a dedicated server: names, no joints
        OwnBoneShapeSync.ServerTick();
        Assert.Single(_host.Broadcasts);                                          // the same rows

        Mod("elf", "head", Cooked("elf:head", ["horn", "ear_L", "ear_R"], "KRG1:ear_L,ear_R"));   // a new version of the mod: other joints
        _host.TickMs += 1000;
        OwnBoneShapeSync.ServerTick();
        Assert.Equal(new ushort[] { 103, 104 }, Assert.Single(Decode(_host.Broadcasts[^1].Body)).Rows.Select(r => r.Joint));

        Mod("elf", "head", Cooked("elf:other", ["ear_L"]));                       // cooked for another name: not this set
        _host.TickMs += 1000;
        OwnBoneShapeSync.ServerTick();
        Assert.Equal(OwnBoneWire.MsgClear, _host.Broadcasts[^1].Message);
        Assert.Equal(2, _host.Logs.Count);                                        // now the set is known, and isn't cooked
        Assert.Contains(_host.Logs, l => l.Contains("elf:head/ear_R") && l.Contains("the set isn't cooked here"));
        _host.TickMs += 1000;
        OwnBoneShapeSync.ServerTick();
        Assert.Equal(2, _host.Logs.Count);                                        // each once
    }

    [Fact]
    public void A_mod_that_is_not_cooked_takes_one_line_for_all_its_bones_and_leaves_room_for_others()
    {
        OwnBoneFiles.DirectoryOf = id => id is "elf" or "ram" ? Path.Combine(_folder, id) : null;
        Elf(cooked: false);
        for (var visit = 0; visit < 2; visit++)
        {
            OwnBoneShapeSync.Set(P, Shape([.. Enumerable.Range(0, 256).Select(i => ($"elf:head/b{i:000}", Long(2)))]));
            OwnBoneShapeSync.Set(P, null);
        }
        var line = Assert.Single(_host.Logs);
        Assert.Contains("elf:head/b000, elf:head/b001, elf:head/b002, elf:head/b003 and 252 more, and nothing of them is drawn: the set isn't cooked here", line);
        OwnBoneShapeSync.Set(P, Shape(("ram:horns/left", Long(2)), ("elf:head/b000", Long(2)), ("elf:head/new", Long(2))));   // what wasn't said yet
        Assert.Equal(3, _host.Logs.Count);
        Assert.Contains(_host.Logs, l => l.Contains("adjusts ram:horns/left, and nothing of it is drawn"));
        Assert.Contains(_host.Logs, l => l.Contains("adjusts elf:head/new, and nothing of it is drawn"));
        for (var i = 0; i < 300; i++) OwnBoneShapeSync.Set(P, Shape(($"elf:head/typo{i}", Long(2))));                         // a client can name anything
        Assert.Equal(256, _host.Logs.Count);
    }

    [Fact]
    public void The_log_says_once_which_bones_a_look_cannot_adjust()
    {
        OwnBoneFiles.DirectoryOf = id => id == "elf" ? Path.Combine(_folder, "elf") : null;
        Mod("elf", "head", Cooked("elf:head", ["ear_L", "ear_R", "horn"], "KRG1:ear_L"));
        var shape = Shape(("elf:head/ear_L", Long(2)), ("elf:head/horn", Long(2)), ("elf:head/nose", Long(2)), ("gone:set/tail", Long(2)));
        for (var turn = 0; turn < 3; turn++)
        {
            OwnBoneShapeSync.Set(P, shape);
            Assert.Equal(2, DrawnShape.Of(shape).Own.Length);                     // the preview says nothing again
            OwnBoneShapeSync.Set(P, null);
        }
        Assert.Equal(2, _host.Logs.Count);
        Assert.Contains(_host.Logs, l => l.StartsWith("Warn") && l.Contains("elf:head/horn,") && l.Contains("adjustable"));
        Assert.Contains(_host.Logs, l => l.StartsWith("Warn") && l.Contains("elf:head/nose,") && l.Contains("no such bone"));
        Assert.Equal(4, shape.OwnBones.Count);                                    // the look keeps them all

        // a game that draws: the joints come from the list of sets, what may be adjusted from the same file
        _host.Logs.Clear();
        OwnBoneShapeSync.Reset(_host);
        var elf = Elf();
        BoneCatalog.Reset();
        BoneCatalog.Register(elf with { Cooked = Path.Combine(_folder, "elf", "assets", "cooked", "head.kbones") });
        Assert.Equal(2, DrawnShape.Of(shape).Own.Length);
        Assert.Equal(2, _host.Logs.Count);
    }

    [Theory]
    [InlineData("..")]
    [InlineData("a..b")]
    [InlineData("..\\x")]
    [InlineData("a b")]
    public void A_name_from_a_save_opens_no_other_file(string set)
    {
        OwnBoneFiles.DirectoryOf = _ => throw new InvalidOperationException("asked for a folder");
        Assert.Null(OwnBoneFiles.Of("elf", set));
    }

    // ---- server character profiles ----

    [Fact]
    public void A_profiles_own_bones_are_checked_and_captured()
    {
        var factors = new ShapeFactors(OwnBones: new() { ["elf:head/ear_L"] = new(Offset: [0, 0.02f, 0], Scale: [1, 1.3f, 1]), ["gone:set/tail"] = new(Rotation: [0, 0.6f, 0, 0.8f]) });
        new ProfileLooks().ValidateShape(factors);
        Assert.False(factors.IsNormal);
        Assert.True(new ShapeFactors(OwnBones: []).IsNormal);
        var shape = ProfileLooks.ShapeOf(factors);
        Assert.Equal(new BoneAdjustment { Offset = new(0, 0.02f, 0), Scale = new(1, 1.3f, 1) }, shape.OwnBones["elf:head/ear_L"]);
        foreach (var (name, bad) in new (string, BoneFactors)[]
                 {
                     ("ear_L", new(Scale: [2, 2, 2])), ("elf:head/ear_L", null!), ("elf:head/ear_L", new(Scale: [2, 2])), ("elf:head/ear_L", new(Scale: [2, 0, 2])),
                     ("elf:head/ear_L", new(Offset: [0, 101, 0])), ("elf:head/ear_L", new(Rotation: [0, 0, 0, 0])), ("elf:head/ear_L", new(Rotation: [0, 0, 1])),
                 })
            Assert.Throws<InvalidDataException>(() => new ProfileLooks().ValidateShape(new ShapeFactors(OwnBones: new() { [name] = bad })));

        AppearanceRuntime.Reset(new OverlayOnlyHost(new LookOverlayValue { Shape = LookShapeValue.From(shape) }));
        try
        {
            var captured = new ProfileLooks().CaptureShape(new CharacterKey(7, Guid.Parse("11111111-2222-3333-4444-555555555555")))!;
            Assert.Equal(shape, ProfileLooks.ShapeOf(captured));
            Assert.Null(captured.OwnBones!["elf:head/ear_L"].Rotation);           // only what isn't the default
            // without own bones a captured profile is what it was
            Assert.DoesNotContain("ownBones", JsonSerializer.Serialize(captured with { OwnBones = null }, ServerCharacterCodec.Json));
        }
        finally
        {
            AppearanceRuntime.Reset();
        }
    }

    private sealed class OverlayOnlyHost(LookOverlayValue overlay) : IAppearanceHost
    {
        public IReadOnlyList<EntityId> Players => [];
        public bool Exists(EntityId entity) => false;
        public byte[]? ReadSetup(EntityId entity) => null;
        public Task<bool>? WriteSetup(EntityId entity, byte[] setup) => null;
        public CharacterKey KeyOf(EntityId entity) => default;
        public (CharacterKey Key, ulong Visit) IdentityOf(EntityId entity) => default;
        public LookOverlayValue? LoadOverlay(CharacterKey character) => overlay.Copy();
        public void SaveOverlay(CharacterKey character, LookOverlayValue? value) { }
        public void Draw(EntityId entity, VisualSlot slot, VisualOverride? entry) { }
        public void DrawShape(EntityId entity, BodyShape? shape) { }
        public void ClearShapes() { }
        public void ApplyPhysics(EntityId entity, BodyShape? shape) { }
        public void ClearPhysics() { }
        public void Log(LogLevel level, string text) { }
    }

    // ---- kiln:own-bone-shapes frames ----

    private static OwnBoneRow Row(uint set, ushort joint, float y = 2) => new(set, joint, (ushort)(joint * 7), new(0, 0.6f, 0, 0.8f), new(0.1f, -0.2f, 0.3f), new(1, y, 1));

    private static readonly OwnBoneEntry[] Entries = [new(10, [Row(5, 102), Row(5, 104), Row(9, 102, 3)]), new(2000, [Row(9, 103)])];

    private static OwnBoneEntry[] Decode(byte[] body, bool snapshot = false)
    {
        Assert.True(OwnBoneWire.TryDecode(body, snapshot, out _, out var entries));
        return entries;
    }

    private static void Same(IReadOnlyList<OwnBoneEntry> expected, IReadOnlyList<OwnBoneEntry> actual)
    {
        Assert.Equal(expected.Select(e => e.Entity), actual.Select(e => e.Entity));
        for (var i = 0; i < expected.Count; i++) Assert.Equal(expected[i].Rows, actual[i].Rows);
    }

    [Fact]
    public void Snapshot_and_set_round_trip_and_a_row_is_48_bytes_as_the_design_has_it()
    {
        var snap = Assert.Single(OwnBoneWire.EncodeSnapshot(Entries, OwnBoneWire.MaxMessageBytes));
        Assert.Equal(4 + 8 + 3 * 48 + 8 + 48, snap.Length);
        Assert.True(OwnBoneWire.TryDecode(snap, snapshot: true, out var reset, out var entries));
        Assert.True(reset);
        Same(Entries, entries);
        var set = Assert.Single(OwnBoneWire.EncodeSet(Entries, OwnBoneWire.MaxMessageBytes));
        Assert.True(OwnBoneWire.TryDecode(set, snapshot: false, out reset, out entries));
        Assert.False(reset);
        Same(Entries, entries);
        var row = set.AsSpan(12, 48);
        Assert.Equal((5u, (ushort)102, (ushort)(102 * 7)), (BinaryPrimitives.ReadUInt32LittleEndian(row), BinaryPrimitives.ReadUInt16LittleEndian(row[4..]), BinaryPrimitives.ReadUInt16LittleEndian(row[6..])));
        var f = new float[10];
        for (var i = 0; i < f.Length; i++) f[i] = BinaryPrimitives.ReadSingleLittleEndian(row[(8 + 4 * i)..]);
        Assert.Equal([0, 0.6f, 0, 0.8f, 0.1f, -0.2f, 0.3f, 1, 2, 1], f);
        var empty = Assert.Single(OwnBoneWire.EncodeSnapshot([], OwnBoneWire.MaxMessageBytes));
        Assert.True(OwnBoneWire.TryDecode(empty, snapshot: true, out reset, out entries));
        Assert.True(reset);
        Assert.Empty(entries);
    }

    [Fact]
    public void A_small_limit_splits_between_characters_and_only_the_first_frame_resets()
    {
        var rows = Enumerable.Range(0, 256).Select(i => Row(5, (ushort)(102 + i))).ToArray();   // the most one character has fits in a frame
        var many = Enumerable.Range(1, 5).Select(i => new OwnBoneEntry((uint)i, rows)).ToArray();
        Assert.Equal(4 + 8 + 256 * 48, Assert.Single(OwnBoneWire.EncodeSet([many[0]], OwnBoneWire.MaxMessageBytes)).Length);
        var limit = 4 + 2 * (8 + 256 * 48);
        var frames = OwnBoneWire.EncodeSnapshot(many, limit);
        Assert.Equal(3, frames.Count);
        Assert.All(frames, f => Assert.True(f.Length <= limit));
        var all = new List<OwnBoneEntry>();
        for (var i = 0; i < frames.Count; i++)
        {
            Assert.True(OwnBoneWire.TryDecode(frames[i], snapshot: true, out var reset, out var entries));
            Assert.Equal(i == 0, reset);
            all.AddRange(entries);
        }
        Same(many, all);
        Assert.Equal(2, OwnBoneWire.EncodeSet(Entries, 16).Count);   // a frame always holds one whole character
    }

    public static TheoryData<string, byte[]> BadFrames()
    {
        var good = OwnBoneWire.EncodeSet(Entries, OwnBoneWire.MaxMessageBytes)[0];
        byte[] With(Action<byte[]> edit)
        {
            var b = (byte[])good.Clone();
            edit(b);
            return b;
        }
        void F(byte[] b, int at, float v) => BinaryPrimitives.WriteSingleLittleEndian(b.AsSpan(at), v);
        void U(byte[] b, int at, ushort v) => BinaryPrimitives.WriteUInt16LittleEndian(b.AsSpan(at), v);
        void W(byte[] b, int at, uint v) => BinaryPrimitives.WriteUInt32LittleEndian(b.AsSpan(at), v);
        return new()
        {
            { "format", With(b => b[0] = 2) },
            { "reset on a set", With(b => b[1] = OwnBoneWire.FlagReset) },
            { "count 0", With(b => U(b, 2, 0)) },
            { "count past the end", With(b => U(b, 2, 3)) },
            { "count far past the end", With(b => U(b, 2, ushort.MaxValue)) },
            { "truncated", good[..^1] },
            { "trailing bytes", [.. good, 1, 0, 0, 0] },
            { "entity 0", With(b => W(b, 4, 0)) },
            { "no rows", With(b => U(b, 8, 0)) },
            { "rows past the end", With(b => U(b, 8, 100)) },
            { "more rows than a character has", With(b => U(b, 8, 257)) },
            { "entry's spare", With(b => U(b, 10, 1)) },
            { "set 0", With(b => W(b, 12, 0)) },
            { "a bone of the player's", With(b => U(b, 16, 101)) },
            { "joints not ascending", With(b => U(b, 16, 104)) },
            { "sets not ascending", With(b => W(b, 12, 10)) },
            { "turn NaN", With(b => F(b, 20, float.NaN)) },
            { "turn of another length", With(b => F(b, 20, 0.5f)) },
            { "offset past 100 m", With(b => F(b, 36, 101f)) },
            { "scale 0", With(b => F(b, 48, 0f)) },
            { "scale past 1000", With(b => F(b, 48, 1001f)) },
            { "scale of the last row", With(b => F(b, b.Length - 4, -1f)) },
            { "short", [1, 0] },
        };
    }

    [Theory]
    [MemberData(nameof(BadFrames))]
    public void Bad_frames_are_refused_whole(string what, byte[] body)
    {
        Assert.False(OwnBoneWire.TryDecode(body, snapshot: false, out _, out var entries), what);
        Assert.Empty(entries);
    }

    // ---- OwnBoneShapeSync ----

    [Fact]
    public void A_server_sends_changes_and_a_snapshot_to_a_new_client()
    {
        Elf();
        OwnBoneShapeSync.Set(P, BodyShape.Uniform(1.2f));                          // no own bone: nothing
        Assert.Empty(_host.Broadcasts);
        OwnBoneShapeSync.Set(P, Ears(1.5f));
        var (msg, body) = Assert.Single(_host.Broadcasts);
        Assert.Equal(OwnBoneWire.MsgSet, msg);
        var entry = Assert.Single(Decode(body));
        Assert.Equal(P.Value, entry.Entity);
        Assert.Equal(OwnBoneNames.Rows(Ears(1.5f).OwnBones), entry.Rows);
        OwnBoneShapeSync.Set(P, Ears(1.5f));                                       // the same again, and a change that is no own bone's
        OwnBoneShapeSync.Set(P, Ears(1.5f) with { Height = 1.4f });
        Assert.Single(_host.Broadcasts);

        OwnBoneShapeSync.Set(Q, Shape(("elf:head/horn", Long(2))));
        var peer = new object();
        OwnBoneShapeSync.SendSnapshot(peer);
        var (to, smsg, sbody) = Assert.Single(_host.Sent);
        Assert.Same(peer, to);
        Assert.Equal(OwnBoneWire.MsgSnapshot, smsg);
        Assert.Equal(new[] { P.Value, Q.Value }, Decode(sbody, snapshot: true).Select(e => e.Entity));

        OwnBoneShapeSync.Set(P, BodyShape.Uniform(0.8f));                          // as the mod made them again: a clear
        Assert.Equal(OwnBoneWire.MsgClear, _host.Broadcasts[^1].Message);
        Assert.True(BodyShapeWire.TryDecodeClear(_host.Broadcasts[^1].Body, out var gone));
        Assert.Equal(new[] { P.Value }, gone);
        OwnBoneShapeSync.Set(P, null);
        Assert.Equal(3, _host.Broadcasts.Count);

        OwnBoneShapeSync.ClearAll();                                              // a new server world
        Assert.Empty(OwnBoneShapeSync.Held);
        Assert.True(BodyShapeWire.TryDecodeClear(_host.Broadcasts[^1].Body, out gone));
        Assert.Equal(new[] { Q.Value }, gone);
        OwnBoneShapeSync.SendSnapshot(peer);                                      // nobody adjusted: a new client is sent nothing
        Assert.Single(_host.Sent);
    }

    [Fact]
    public void A_set_that_comes_goes_or_is_cooked_again_is_picked_up_without_a_new_join()
    {
        _host.IsClient = true;
        _host.Sink = _sink;
        OwnBoneShapeSync.Set(P, Ears(1.5f));
        Assert.Empty(_host.Broadcasts);
        Assert.Empty(_sink.Calls);

        var elf = Elf();                                                          // its mod loads later
        OwnBoneShapeSync.ServerTick();
        Assert.Equal(new ushort[] { 102, 103 }, Assert.Single(Decode(Assert.Single(_host.Broadcasts).Body)).Rows.Select(r => r.Joint));
        Assert.Equal(2, _sink.Drawn[P.Value].Length);
        OwnBoneShapeSync.ServerTick();
        Assert.Single(_host.Broadcasts);                                          // nothing changed: nothing said

        BoneCatalog.Register(elf with { Joints = new Dictionary<string, int> { ["horn"] = 102, ["ear_L"] = 103, ["ear_R"] = 104 } });   // reloaded
        OwnBoneShapeSync.ServerTick();
        Assert.Equal(new ushort[] { 103, 104 }, Assert.Single(Decode(_host.Broadcasts[^1].Body)).Rows.Select(r => r.Joint));

        var sent = _host.Broadcasts.Count;                                        // two that are as long change places: clients hear the names
        BoneCatalog.Register(elf with { Joints = new Dictionary<string, int> { ["horn"] = 102, ["ear_R"] = 103, ["ear_L"] = 104 } });
        OwnBoneShapeSync.ServerTick();
        Assert.Equal(sent + 1, _host.Broadcasts.Count);
        Assert.Equal(OwnBoneNames.Check("ear_R"), Assert.Single(Decode(_host.Broadcasts[^1].Body)).Rows[0].Name);

        BoneCatalog.Forget("elf");                                                // unloaded: nothing drawn, and nothing forgotten
        OwnBoneShapeSync.ServerTick();
        Assert.Equal(OwnBoneWire.MsgClear, _host.Broadcasts[^1].Message);
        Assert.Empty(_sink.Drawn);
        Elf();
        OwnBoneShapeSync.ServerTick();
        Assert.Equal(OwnBoneWire.MsgSet, _host.Broadcasts[^1].Message);
        Assert.Equal(2, _sink.Drawn[P.Value].Length);
    }

    [Fact]
    public void A_host_hands_its_own_rows_to_native_also_when_native_comes_late_or_asks_again()
    {
        Elf();
        _host.IsClient = true;                                                    // a host: server and client world
        OwnBoneShapeSync.Set(P, Ears(1.5f));                                      // no sink yet
        _host.Sink = _sink;
        OwnBoneShapeSync.ClientTick();
        Assert.Equal(P.Value, Assert.Single(_sink.Calls).Entity);
        OwnBoneShapeSync.ClientTick();
        Assert.Single(_sink.Calls);                                               // once
        OwnBoneShapeSync.GiveAgain();                                             // native's table came only now
        OwnBoneShapeSync.ClientTick();
        Assert.Equal(2, _sink.Calls.Count);
        BoneEntries.Set("ram", "horns", ["left"]);                                // the catalogue changed: native may take a set it had not
        OwnBoneShapeSync.ClientTick();
        Assert.Equal(3, _sink.Calls.Count);
        OwnBoneShapeSync.Set(P, null);
        Assert.Empty(_sink.Calls[^1].Rows);
        Assert.Empty(_sink.Drawn);
        Assert.False(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgSet, OwnBoneWire.EncodeSet(Entries, 4096)[0]));
    }

    [Fact]
    public void A_dedicated_server_draws_nothing()
    {
        Elf();
        _host.Sink = _sink;
        OwnBoneShapeSync.Set(P, Ears(1.5f));
        OwnBoneShapeSync.ClientTick();
        OwnBoneShapeSync.ClearAll();
        Assert.Empty(_sink.Calls);
    }

    private void Join()
    {
        _host.IsServer = false;
        _host.IsClient = true;
        _host.ClientWorldSession = 5;
        _host.Sink = _sink;
    }

    [Fact]
    public void A_joined_client_applies_frames_and_drops_them_with_its_world()
    {
        Join();
        var snapshot = OwnBoneWire.EncodeSnapshot(Entries, 4096)[0];
        Assert.False(OwnBoneShapeSync.OnFrame(false, OwnBoneWire.MsgSnapshot, snapshot));   // strictly from the server
        Assert.True(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgSnapshot, snapshot));
        Assert.Equal(new uint[] { 10, 2000 }, _sink.Drawn.Keys.Order());
        Assert.Equal(Entries[0].Rows, _sink.Drawn[10]);
        Assert.Equal(Entries[0].Rows, OwnBoneShapeSync.ClientRowsOf(P));

        var clear = BodyShapeWire.EncodeClear([10u], 64)[0];
        Assert.True(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgClear, clear));
        Assert.False(_sink.Drawn.ContainsKey(10));
        Assert.Empty(OwnBoneShapeSync.ClientRowsOf(P));
        var set = OwnBoneWire.EncodeSet([new(12, [Row(5, 102, 7)])], 4096)[0];
        Assert.True(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgSet, set));
        Assert.Equal(7f, _sink.Drawn[12][0].Scale.Y);

        var calls = _sink.Calls.Count;                                            // bad frames change nothing
        Assert.False(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgSet, set[..^4]));
        Assert.False(OwnBoneShapeSync.OnFrame(true, 99, set));
        Assert.False(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgClear, clear[..^1]));
        Assert.Equal(calls, _sink.Calls.Count);
        Assert.Equal(2, OwnBoneShapeSync.ClientRows.Count);

        Assert.True(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgSnapshot, OwnBoneWire.EncodeSnapshot([Entries[1]], 4096)[0]));
        Assert.Equal(new uint[] { 2000 }, _sink.Drawn.Keys);                      // exactly the snapshot's characters

        OwnBoneShapeSync.ClientTick();                                            // the same world: kept
        Assert.Single(_sink.Drawn);
        _host.ClientWorldSession = 6;                                             // another world: dropped
        OwnBoneShapeSync.ClientTick();
        Assert.Empty(_sink.Drawn);
        Assert.Empty(OwnBoneShapeSync.ClientRows);

        Assert.True(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgSet, set));
        OwnBoneShapeSync.Disconnected();
        Assert.Empty(_sink.Drawn);
        Assert.Empty(OwnBoneShapeSync.ClientRows);
    }

    [Fact]
    public void A_snapshot_before_the_client_world_belongs_to_the_world_it_enters()
    {
        Join();
        _host.ClientWorldSession = 0;
        _host.Sink = null;
        Assert.True(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgSnapshot, OwnBoneWire.EncodeSnapshot(Entries, 4096)[0]));
        OwnBoneShapeSync.ClientTick();
        _host.ClientWorldSession = 7;
        OwnBoneShapeSync.ClientTick();
        _host.Sink = _sink;                                                       // native came after the frames
        OwnBoneShapeSync.ClientTick();
        Assert.Equal(new uint[] { 10, 2000 }, _sink.Drawn.Keys.Order());
        _host.ClientWorldSession = 8;                                             // another world without a disconnect
        OwnBoneShapeSync.ClientTick();
        Assert.Empty(_sink.Drawn);
    }

    [Fact]
    public void Ending_a_hosted_world_keeps_what_a_new_server_already_sent()
    {
        Elf();
        _host.IsClient = true;
        _host.Sink = _sink;
        OwnBoneShapeSync.Set(P, Ears(1.5f));
        _host.IsServer = false;
        _host.ClientWorldSession = 2;
        Assert.True(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgSnapshot, OwnBoneWire.EncodeSnapshot(Entries, 4096)[0]));
        OwnBoneShapeSync.ClearAll();
        Assert.Empty(OwnBoneShapeSync.Held);
        Assert.Equal(new uint[] { 10, 2000 }, _sink.Drawn.Keys.Order());
        Assert.Equal(Entries[0].Rows, _sink.Drawn[10]);
        Assert.Single(_host.Broadcasts);
    }

    // ---- another version of the mod on the client ----

    private static readonly string[] Theirs = ["ear_L", "ear_R", "horn"];

    // elf:head with these bones in this order, and a mod that is the same everywhere.
    private static void Version(params string[] bones)
    {
        BoneEntries.Set("elf", "head", bones);
        BoneEntries.Set("ram", "horns", ["left"]);
    }

    // What a server whose elf:head has these bones sends of a character. Then this game has no mod yet.
    private static byte[] SentBy(string[] bones, BodyShape shape, uint entity = 10)
    {
        Version(bones);
        var frame = OwnBoneWire.EncodeSet([new(entity, OwnBoneNames.Rows(shape.OwnBones))], 4096)[0];
        BoneCatalog.Reset();
        return frame;
    }

    private string[] Drawn(EntityId of) => _sink.Drawn.TryGetValue(of.Value, out var rows)
        ? [.. rows.Select(r => BoneCatalog.FindSet(r.Set)!).Zip(rows, (s, r) => $"{s.Full}/{s.Joints.Single(j => j.Value == r.Joint).Key} {r.Scale.Y}").Order()] : [];

    [Fact]
    public void The_same_version_draws_every_bone()
    {
        var frame = SentBy(Theirs, Ears(1.5f));
        Version(Theirs);
        Join();
        Assert.True(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgSet, frame));
        Assert.Equal(["elf:head/ear_L 1.5", "elf:head/ear_R 1.5"], Drawn(P));
        Assert.Empty(_host.Logs);
    }

    [Fact]
    public void A_version_with_its_bones_in_another_order_moves_no_wrong_bone_and_says_so_once()
    {
        var look = Shape(("elf:head/ear_L", Long(1.5f)), ("elf:head/ear_R", Long(2)), ("ram:horns/left", Long(3)));
        var (p, q) = (SentBy(Theirs, look), SentBy(Theirs, Ears(4), Q.Value));
        Version("horn", "ear_R", "ear_L");                                        // the left ear's place is the horn's; the right ear stayed
        Join();
        Assert.True(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgSet, p));
        Assert.True(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgSet, q));
        Assert.Equal(["elf:head/ear_R 2", "ram:horns/left 3"], Drawn(P));
        Assert.Equal(["elf:head/ear_R 4"], Drawn(Q));
        Assert.Equal(_sink.Drawn[P.Value], OwnBoneShapeSync.ClientRowsOf(P));     // the own figure in the previews too
        OwnBoneShapeSync.GiveAgain();
        OwnBoneShapeSync.ClientTick();
        Assert.Contains("the mod elf is another version here than on the server: elf:head has other bones", Assert.Single(_host.Logs));
    }

    [Fact]
    public void A_bone_this_version_doesnt_have_is_left_out()
    {
        var frame = SentBy(Theirs, Ears(1.5f));
        Version("ear_L");
        Join();
        Assert.True(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgSet, frame));
        Assert.Equal(["elf:head/ear_L 1.5"], Drawn(P));
        Assert.Equal(["elf:head/ear_L"], OwnBoneNames.Named(OwnBoneShapeSync.ClientRowsOf(P)).Keys);
        Assert.Single(_host.Logs);
    }

    [Fact]
    public void A_set_that_isnt_here_yet_is_no_other_version_and_the_right_one_is_drawn_without_a_new_join()
    {
        var frame = SentBy(Theirs, Ears(1.5f));
        Join();
        Assert.True(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgSet, frame));
        Elf(cooked: false);
        OwnBoneShapeSync.ClientTick();
        Assert.Empty(_host.Logs);
        Version("horn");                                                          // an old version comes
        OwnBoneShapeSync.ClientTick();
        Assert.Empty(Drawn(P));
        Assert.Single(_host.Logs);
        Version(Theirs);                                                          // and is updated
        OwnBoneShapeSync.ClientTick();
        Assert.Equal(["elf:head/ear_L 1.5", "elf:head/ear_R 1.5"], Drawn(P));
        Assert.Single(_host.Logs);

        Version("horn");
        OwnBoneShapeSync.Disconnected();                                          // the next server is told of again
        Assert.True(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgSet, frame));
        Assert.Equal(2, _host.Logs.Count);
    }

    [Fact]
    public void A_name_whose_check_is_0_is_compared_like_any_other()
    {
        var zero = Enumerable.Range(0, int.MaxValue).Select(i => $"b{i}").First(n => OwnBoneNames.Check(n) == 0);
        var frame = SentBy([zero, "horn"], Shape(($"elf:head/{zero}", Long(2))));
        Version(zero, "horn");
        Join();
        Assert.True(OwnBoneShapeSync.OnFrame(true, OwnBoneWire.MsgSet, frame));
        Assert.Equal([$"elf:head/{zero} 2"], Drawn(P));
        Version("horn", zero);                                                    // 0 doesn't stand for any bone
        OwnBoneShapeSync.ClientTick();
        Assert.Empty(Drawn(P));
    }

    // ---- with the channels an older Kiln knows ----

    [Fact]
    public void The_older_channels_stay_as_they_were()
    {
        Assert.Empty(BodyProportions.Rows(Ears(1.5f)));                           // kiln:body-proportions: nothing of it
        Assert.Same(BodyShape.Normal.OwnBones, Ears(1.5f).FactorsOnly.OwnBones);  // kiln:bodies and the server's physics
        Assert.True(Ears(1.5f).FactorsOnly.IsNormal);
        Assert.Equal(BodyShape.Uniform(1.2f), (Ears(1.5f) with { Height = 1.2f }).FactorsOnly);
        Assert.NotEqual(BodyShapeWire.Channel, OwnBoneWire.Channel);
        Assert.NotEqual(ProportionWire.Channel, OwnBoneWire.Channel);
    }

    [Fact]
    public void A_drawn_shape_with_own_bones_only_is_not_the_games()
    {
        Elf();
        var drawn = DrawnShape.Of(Ears(1.5f));
        Assert.False(drawn.IsGame);
        Assert.Equal((1f, 0, 2), (drawn.Height, drawn.Bones.Length, drawn.Own.Length));
        Assert.True(drawn.Equals(DrawnShape.Of(Ears(1.5f))));
        Assert.False(drawn.Equals(DrawnShape.Of(Ears(1.6f))));
        Assert.True(DrawnShape.Of(Shape(("gone:set/tail", Long(2)))).IsGame);     // nothing of it is here
        Assert.True(new DrawnShape(1f, []).Equals(DrawnShape.Game));
    }
}
