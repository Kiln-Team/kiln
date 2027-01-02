// SPDX-License-Identifier: MIT
// The toast for models the game has no room for (MaterialNotice): what it reads from kiln.assets, its words in every
// language, and whose names it shows.
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using Kiln.FakeUi;
using Xunit;

namespace Kiln.MaterialNoticeTests;

[Collection(UiSerial.Name)]
public sealed unsafe class MaterialNoticeTests : IDisposable
{
    private readonly IKilnBackend _before = Backend.Current;
    private readonly Native _backend = new();
    private readonly MaterialNotice.Table* _table = (MaterialNotice.Table*)NativeMemory.AllocZeroed((nuint)sizeof(MaterialNotice.Table));
    private static readonly Queue<string> Waiting = new();
    private static int _answer;

    private sealed class Native : IKilnBackend
    {
        public nint Assets;
        public string Version => "test";
        public bool IsTickThread => true;
        public bool HasFeature(string name) => false;
        public void Log(ulong owner, LogLevel level, string text) { }
        public nint Service(string name, uint minVersion) => name == "kiln.internal.assets" && minVersion == 1 ? Assets : 0;
        public ulong OwnerCreate(string id) => 99;
    }

    public MaterialNoticeTests()
    {
        KilnText.ResetForTests();
        KilnText.Directory = Path.Combine(Root(), "runtime", "locales");
        KilnText.Configure("en");
        Waiting.Clear();
        _answer = MaterialNotice.Ok;
        *_table = new MaterialNotice.Table { Header = new ServiceHeader { Size = (uint)sizeof(MaterialNotice.Table), Version = 1 }, Next = &Next };
        _backend.Assets = (nint)_table;
        Backend.Current = _backend;
    }

    public void Dispose()
    {
        Backend.Current = _before;
        NativeMemory.Free(_table);
        KilnText.ResetForTests();
    }

    private static string Root([CallerFilePath] string source = "")
    {
        var d = Path.GetDirectoryName(source);
        while (d is not null && !File.Exists(Path.Combine(d, "VERSION"))) d = Path.GetDirectoryName(d);
        return d ?? throw new InvalidOperationException("no repository above " + source);
    }

    // as kiln.assets' copy_out: the length always, the text with its end when it fits, and only then it is taken
    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Next(byte* to, nuint cap, nuint* length)
    {
        if (_answer != MaterialNotice.Ok) return _answer;
        var text = Encoding.UTF8.GetBytes(Waiting.TryPeek(out var next) ? next : "");
        *length = (nuint)text.Length;
        if (cap < *length + 1) return MaterialNotice.BufferTooSmall;
        text.CopyTo(new Span<byte>(to, text.Length));
        to[text.Length] = 0;
        Waiting.TryDequeue(out _);
        return MaterialNotice.Ok;
    }

    [Fact]
    public void A_notice_is_read_once_whatever_its_length()
    {
        Assert.Null(MaterialNotice.Read(out var off));
        Assert.False(off);
        var longOne = "models\nfirst\n\n" + string.Join('\n', Enumerable.Range(0, 200).Select(i => "a-mod-with-a-name-" + i));
        Waiting.Enqueue(longOne);
        Waiting.Enqueue("textures\nmore\nothers\nкошка");
        Assert.Equal(longOne, MaterialNotice.Read(out off));
        Assert.Equal("textures\nmore\nothers\nкошка", MaterialNotice.Read(out off));
        Assert.Null(MaterialNotice.Read(out off));
        Assert.False(off);
    }

    [Fact]
    public void Nothing_is_asked_again_where_no_notice_can_come()
    {
        _answer = 3;  // kiln.assets does not know this game build's tables
        Assert.Null(MaterialNotice.Read(out var off));
        Assert.True(off);
        _answer = MaterialNotice.Ok;
        _table->Header.Size -= 8;  // a table without the member
        Assert.Null(MaterialNotice.Read(out off));
        Assert.True(off);
        _backend.Assets = 0;
        Assert.Null(MaterialNotice.Read(out off));
        Assert.True(off);
    }

    [Fact]
    public void The_toast_says_what_is_missing_and_whose_it_is()
    {
        var name = (string id) => id.ToUpperInvariant();
        Assert.Equal("Some models can't be shown.\nThe game has no room for the materials of more models.\nAffected: A, B, C and 2 more\n" +
                     "To make room, turn off mods you can do without and restart the game.",
            MaterialNotice.Text("models\nfirst\n\na\nb\nc\nd\ne", name));
        Assert.Equal("Some textures stay blurry.\nThe game has no room for more textures in full detail.\n" +
                     "Also affected: A, and models from the game or other mods\nTo make room, turn off mods you can do without and restart the game.",
            MaterialNotice.Text("textures\nmore\nothers\na", name));
        Assert.Contains("\nAffected: models from the game or other mods\n", MaterialNotice.Text("models\nfirst\nothers", name));
        Assert.DoesNotContain("ffected", MaterialNotice.Text("models\nfirst\n", name));
        foreach (var unknown in new[] { "", "models", "sounds\nfirst\n\na", "models\nlast\n\na" }) Assert.Null(MaterialNotice.Text(unknown, name));
    }

    [Theory]
    [InlineData("en"), InlineData("de"), InlineData("es"), InlineData("fr"), InlineData("it"), InlineData("ja"), InlineData("ko")]
    [InlineData("pl"), InlineData("pt-BR"), InlineData("ru"), InlineData("zh-CN")]
    public void Every_language_has_all_of_it(string language)
    {
        KilnText.Configure(language);
        foreach (var notice in new[] { "models\nfirst\nothers\na", "textures\nmore\nothers", "models\nmore\n\na" })
        {
            var text = MaterialNotice.Text(notice, id => id)!;
            Assert.Equal(4, text.Split('\n').Length);
            Assert.DoesNotContain("modelroom", text);
            Assert.DoesNotContain("{", text);
            if (language != "en") Assert.DoesNotContain("room", text);
        }
    }

    [Fact]
    public void A_mod_is_shown_by_its_name()
    {
        var names = MaterialNotice.Names(
        [
            new CatalogMod { Engine = "kiln", Id = "castle-doors", Name = "Castle Doors " },
            new CatalogMod { Engine = "kiln", Id = "nameless", Name = " " },
        ]);
        Assert.Equal("Castle Doors", names("castle-doors"));
        Assert.Equal("Castle Doors", names("eml:castle-doors"));  // a package that wrote into the game's files
        Assert.Equal("stone-walls", names("shroudforge:stone-walls"));
        Assert.Equal("Castle Doors", names("Castle-Doors"));
        Assert.Equal("nameless", names("nameless"));
        Assert.Equal("gone", names("gone"));
    }

    [Theory]
    [InlineData("eml", "eml:castle-doors")]
    [InlineData("shroudforge", "shroudforge:castle-doors")]
    [InlineData("shroudforge", "eml:castle-doors")]  // a package of EML that the hosted ShroudForge runs is in its list
    public void A_package_and_a_mod_with_the_same_id_keep_their_own_names(string engine, string id)
    {
        CatalogMod mod = new() { Engine = "kiln", Id = "castle-doors", Name = "Castle Doors" },
            package = new() { Engine = engine, Id = "Castle-Doors", Name = "Doors for EML" };
        foreach (var parts in new[] { new[] { mod, package }, [package, mod] })
        {
            var names = MaterialNotice.Names(parts);
            Assert.Equal("Castle Doors", names("castle-doors"));
            Assert.Equal("Doors for EML", names(id));
        }
        Assert.Equal("Doors for EML", MaterialNotice.Names([package])("castle-doors"));
    }
}
