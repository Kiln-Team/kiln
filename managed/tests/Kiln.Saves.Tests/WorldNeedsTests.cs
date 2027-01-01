// SPDX-License-Identifier: MIT
// needs-kiln.json: the mark of a world that an older Kiln has no room for (WorldNeeds.cs). It is there only when the world needs it,
// belongs to one world, and goes again when a later save shows that the need is gone.
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Text.Json.Nodes;
using Xunit;
using static Kiln.InstanceHarness;

namespace Kiln;

[Collection("instance data")]
public sealed unsafe class WorldNeedsTests : IDisposable
{
    private const string World = "11111111-2222-3333-4444-555555555555", Other = "66666666-7777-8888-9999-aaaaaaaaaaaa";
    private const uint GameHas = 4335;
    private readonly InstanceHarness _h = new(World);
    private readonly FakeSavesTable _table = new(templates: true);
    private readonly Func<string, WorldNeeds.Held?> _used = WorldNeeds.Used;
    private readonly IKilnBackend _backend = Backend.Current;
    private readonly Lines _log = new();
    private readonly Dictionary<string, uint?> _counts = [];
    private ulong _seq = 100;
    private uint _revision;

    public WorldNeedsTests()
    {
        WorldNeeds.Used = name => _counts.GetValueOrDefault(name) is { } n ? new(Math.Min(n, GameHas), n - Math.Min(n, GameHas)) : null;
        WorldNeeds.WorldOpens();
        Backend.Current = _log;
        Forget();
    }

    /// <summary>The older Kiln's number is beside the worlds, so the tests share its place.</summary>
    private void Forget()
    {
        if (File.Exists(Record)) File.Delete(Record);
    }

    public void Dispose()
    {
        Backend.Current = _backend;
        WorldNeeds.Used = _used;
        WorldNeeds.WorldOpens();
        Forget();
        _table.Dispose();
        _h.Dispose();
    }

    private sealed class Lines : IKilnBackend
    {
        private readonly List<string> _all = [];
        public string Version => "test";
        public bool IsTickThread => true;
        public bool HasFeature(string name) => false;
        public nint Service(string name, uint minVersion) => 0;

        public void Log(ulong owner, LogLevel level, string text)
        {
            lock (_all) _all.Add(text);
        }

        public int Of(string part)
        {
            lock (_all) return _all.Count(l => l.Contains(part, StringComparison.Ordinal));
        }
    }

    private string Mark => MarkOf(_h.Root);
    private static string MarkOf(string root) => Path.Combine(root, WorldNeeds.FileName);

    /// <summary>A save of the open world: what the game's save held (null: kiln.saves does not say).</summary>
    private void Save(uint? placed = 0, bool works = true)
    {
        var world = Guid.Parse(Store.WorldId!).ToByteArray();
        var save = ++_seq;
        if (placed is { } n) FakeSavesTable.TemplatesNeeded[save] = n;
        void Send(uint kind, ulong seq, ulong saveSeq)
        {
            var ev = new SavesNative.Event
            {
                Kind = kind, Seq = seq, SaveSeq = saveSeq, Revision = _revision, Reason = (uint)SaveReason.Autosave, Flags = SavesNative.FlagHasGuid,
                WorldUnix = 1000 + _revision,
            };
            world.CopyTo(new Span<byte>(ev.Guid, 16));
            typeof(SavesRuntime).GetMethod("Dispatch", BindingFlags.Static | BindingFlags.NonPublic)!.Invoke(null, [ev]);
        }
        _revision++;
        Send(SavesNative.EvSaving, save, 0);
        Send(SavesNative.EvSnapshot, ++_seq, save);
        Send(works ? SavesNative.EvWritten : SavesNative.EvFailed, ++_seq, save);
        Assert.True(Store.Writer.Drain("the test"));
    }

    private static string Fixture([CallerFilePath] string source = "")
    {
        var d = Path.GetDirectoryName(source);
        while (d is not null && !File.Exists(Path.Combine(d, "VERSION"))) d = Path.GetDirectoryName(d);
        return Path.Combine(d!, "tests", "fixtures", "world-needs", "needs-kiln.json");
    }

    private static string[] Kinds(string path) =>
        JsonNode.Parse(File.ReadAllText(path))!["reasons"]!.AsArray().Select(r => $"{r!["kind"]} {r["count"]}").ToArray();

    [Fact]
    public void A_world_that_fits_gets_no_file_and_no_line()
    {
        _counts["content.items"] = WorldNeeds.ItemRoom;
        _counts["content.templates"] = WorldNeeds.ListRoom;
        Save();
        Save(placed: WorldNeeds.PlacedRoom);
        Save(placed: null);
        Assert.False(File.Exists(Mark));
        Assert.Equal(0, _log.Of("older Kiln"));
        Assert.Equal(0, _log.Of(WorldNeeds.FileName));
    }

    [Fact]
    public void Each_need_is_written_with_its_number_once_the_save_is_on_disk()
    {
        _counts["content.items"] = 9310;
        Save(works: false);
        Assert.False(File.Exists(Mark));  // that save is not in the world file
        Save();
        Assert.Equal(["items 9310"], Kinds(Mark));
        _counts["content.templates"] = 20000;
        Save(placed: 8490);
        Assert.Equal(["items 9310", "templates-placed 8490", "templates-list 20000"], Kinds(Mark));
        Assert.Equal("1.0.6", (string?)JsonNode.Parse(File.ReadAllText(Mark))!["kiln"]);
        var written = File.GetLastWriteTimeUtc(Mark);
        Save(placed: 8490);
        Assert.Equal(written, File.GetLastWriteTimeUtc(Mark));  // nothing changed
        Assert.Equal(3, _log.Of("needs Kiln 1.0.6 or newer"));
        Assert.Empty(Directory.GetFiles(_h.Root, "*.tmp-*"));
    }

    private string Record => Path.GetFullPath(Path.Combine(_h.Root, "..", "..", "content", "template-room.json"));

    [Fact]
    public void An_older_Kiln_finds_the_length_of_its_template_list()
    {
        _counts["content.templates"] = WorldNeeds.FirstListRoom;
        Save();
        Assert.False(File.Exists(Record));
        _counts["content.templates"] = WorldNeeds.FirstListRoom + 1;
        Save();
        // what kiln.content up to 1.0.5 reads: "mods" a string, "templates" the mods' own number
        var kept = JsonNode.Parse(File.ReadAllText(Record))!;
        Assert.Equal((1, "", WorldNeeds.FirstListRoom + 1 - GameHas), ((int)kept["format"]!, (string?)kept["mods"], (uint)kept["templates"]!));
        Assert.False(File.Exists(Mark));  // that Kiln has room for them now
        Assert.Equal(0, _log.Of("template-room"));
    }

    [Theory]
    [InlineData("""{"format":1,"mods":"77","templates":9000}""", false)]  // enough for the longer list, as that Kiln wrote it
    [InlineData("""{"format":1,"mods":"77","templates":12}""", true)]     // of a start with other mods
    [InlineData("""{"format":1,"templates":9000}""", true)]
    [InlineData("{", true)]
    [InlineData("[1]", true)]
    [InlineData("""{"format":1,"mods":"77","mods":"78","templates":9000}""", true)]  // a name twice: nothing can be read from it
    public void An_older_Kilns_own_number_stays_where_it_is_enough(string there, bool written)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(Record)!);
        File.WriteAllText(Record, there);
        _counts["content.templates"] = 14000;
        Save();
        if (!written) Assert.Equal(there, File.ReadAllText(Record));
        else Assert.Equal(14000 - GameHas, (uint)JsonNode.Parse(File.ReadAllText(Record))!["templates"]!);
        Assert.Equal(0, _log.Of("the writer failed"));
    }

    [Fact]
    public void A_limit_that_cannot_be_asked_leaves_the_save_as_it_is()
    {
        WorldNeeds.Used = _ => throw new InvalidOperationException("kiln.limits returned -1");
        Save(placed: 8490);
        // the rest of what follows a written save runs: the characters, whoever asked for it, the end of a session
        Assert.Equal(0, _log.Of("handling native event"));
        Assert.Equal(1, _log.Of("kiln.limits returned -1"));
        Save(placed: 8490);
        Assert.Equal(1, _log.Of("kiln.limits returned -1"));  // once a world
        Assert.Equal(["templates-placed 8490"], Kinds(Mark));
    }

    [Fact]
    public void The_launcher_reads_what_is_written_here()
    {
        WorldNeeds.Look[] now = [new("items", 8192, 9310, false), new("templates-placed", 8192, 8490, true), new("templates-list", 16384, 20000, false)];
        var mark = WorldNeeds.Merge(null, now, new DateTime(2027, 1, 1, 12, 0, 0, DateTimeKind.Utc)).Mark;
        var fixture = JsonNode.Parse(File.ReadAllText(Fixture()));
        Assert.True(JsonNode.DeepEquals(fixture, mark), mark?.ToJsonString());
    }

    [Fact]
    public void Only_what_a_save_shows_to_be_gone_is_taken_away()
    {
        _counts["content.items"] = 9310;
        Save(placed: 8490);
        _counts["content.items"] = 4335;  // the mods are off for this start, and may be back at the next
        Save(placed: null);               // not known: it stays
        Assert.Equal(["items 9310", "templates-placed 8490"], Kinds(Mark));
        Save();
        Assert.Equal(["items 9310"], Kinds(Mark));
        _counts["content.items"] = null;
        Save();
        Assert.Equal(["items 9310"], Kinds(Mark));
        _counts["content.items"] = 9400;
        Save();
        Assert.Equal(["items 9400"], Kinds(Mark));
    }

    [Fact]
    public void The_file_goes_with_its_last_reason()
    {
        Save(placed: 8193);
        Assert.True(File.Exists(Mark));
        WorldNeeds.WorldOpens();  // the next start
        Save();
        Assert.False(File.Exists(Mark));
        Assert.Equal(1, _log.Of("which an older Kiln has room for"));
    }

    [Fact]
    public void Two_worlds_have_their_own()
    {
        Save(placed: 8490);
        var root = Path.Combine(_h.Root, "other");
        Directory.CreateDirectory(Path.Combine(root, "manifests"));
        Directory.CreateDirectory(Path.Combine(root, "blobs"));
        OpenFolder(root, Other);
        WorldNeeds.WorldOpens();
        Save();
        Assert.False(File.Exists(MarkOf(root)));
        Assert.Equal(["templates-placed 8490"], Kinds(Mark));
        _counts["content.items"] = 9000;
        Save();
        Assert.Equal(["items 9000"], Kinds(MarkOf(root)));
        Assert.Equal(["templates-placed 8490"], Kinds(Mark));
    }

    [Theory]
    [InlineData("")]
    [InlineData("{\"format\": 1, \"reasons\": [")]
    [InlineData("[1, 2]")]
    [InlineData("{\"format\": \"one\", \"reasons\": []}")]
    [InlineData("{\"format\": 1, \"reasons\": 7}")]
    [InlineData("{\"format\": 1, \"format\": 1, \"reasons\": []}")]
    [InlineData("{\"format\": 1, \"reasons\": [{\"kind\": \"items\", \"kind\": \"items\", \"count\": 9000}]}")]
    public void A_damaged_mark_breaks_nothing_and_the_next_need_replaces_it(string text)
    {
        File.WriteAllText(Mark, text);
        Save();
        Assert.Equal(text, File.ReadAllText(Mark));
        Save(placed: 8490);
        Assert.Equal(["templates-placed 8490"], Kinds(Mark));
        Assert.Equal(0, _log.Of("the writer failed"));  // that line comes with "the world could not be saved" in the game
    }

    [Fact]
    public void What_a_later_Kiln_wrote_stays()
    {
        File.WriteAllText(Mark, """{"format":1,"kiln":"1.4.0","reasons":[{"kind":"bases","count":70,"room":64,"kiln":"1.4.0"},7,{"count":1}]}""");
        Save(placed: 8490);
        Assert.Equal(["templates-placed 8490", "bases 70"], Kinds(Mark));
        Assert.Equal("1.4.0", (string?)JsonNode.Parse(File.ReadAllText(Mark))!["kiln"]);
        Save();
        Assert.Equal(["bases 70"], Kinds(Mark));
        const string format2 = """{"format":2,"kiln":"2.0.0"}""";
        File.WriteAllText(Mark, format2);
        Save(placed: 8490);
        Assert.Equal(format2, File.ReadAllText(Mark));
    }

    [Fact]
    public void A_mark_that_cannot_be_written_does_not_fail_the_save()
    {
        Directory.CreateDirectory(Mark);  // a folder in its place
        Save(placed: 8490);
        Assert.True(Directory.Exists(Mark));
        Assert.Equal(0, _log.Of("the writer failed"));
        Assert.Equal(1, _log.Of("could not be written"));
        Directory.Delete(Mark);
        Save(placed: 8490);
        Assert.Equal(["templates-placed 8490"], Kinds(Mark));
    }
}
