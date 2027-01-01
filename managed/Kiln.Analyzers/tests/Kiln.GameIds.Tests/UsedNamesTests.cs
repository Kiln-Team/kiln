// SPDX-License-Identifier: MIT
using System.Reflection.Metadata;
using System.Reflection.PortableExecutable;
using System.Text.Json.Nodes;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.Emit;
using Xunit;

namespace Kiln.GameIds.Tests;

/// <summary>A build writes the names the source uses, an editor all of them; both accept and refuse the same code, and the
/// dll does not depend on which catalog of a game build the machine has.</summary>
public sealed class UsedNamesTests
{
    private const string Sections = "Items,Perks,Buffs,Skills,Workshops,Materials,Recipes,Templates,Fields";

    /// <summary>The fixture as another catalog of the same game build: a server's (no texts), made at another time, its entries in another order.</summary>
    private static readonly string Other = Reordered(TypedHarness.Fixture);

    private static string Reordered(string catalog)
    {
        var o = JsonNode.Parse(catalog)!.AsObject();
        o["generated"] = "2027-01-02T03:04:05Z";
        o["game"]!["side"] = "server";
        foreach (var part in new[] { "sections", "fields" })
            foreach (var (name, list) in o[part]!.AsObject().ToList())
            {
                var turned = new JsonArray(list!.AsArray().Reverse().Select(e => e?.DeepClone()).ToArray());
                foreach (var e in turned.OfType<JsonObject>())
                {
                    e.Remove("description");
                    if (name is not ("buffs" or "skills")) e.Remove("displayName");   // those two are named after it
                }
                o[part]![name] = turned;
            }
        return o.ToJsonString();
    }

    private sealed record Built(Compilation Output, GeneratorDriverRunResult Run, byte[] Dll, string Xml, List<Diagnostic> Warnings)
    {
        public string Source => string.Join("\n", Run.Results[0].GeneratedSources.Select(s => s.SourceText.ToString()));
        public List<string> Files => Run.Results[0].GeneratedSources.Select(s => s.HintName).ToList();

        /// <summary>The types of namespace Kiln.GameIds in the dll, nested ones with their owner, and their constants.</summary>
        public List<string> Names()
        {
            using var pe = new PEReader(new MemoryStream(Dll));
            var md = pe.GetMetadataReader();
            string Full(TypeDefinition t) => t.GetDeclaringType() is { IsNil: false } d ? Full(md.GetTypeDefinition(d)) + "." + md.GetString(t.Name) : md.GetString(t.Namespace) + "." + md.GetString(t.Name);
            var names = new List<string>();
            foreach (var t in md.TypeDefinitions.Select(md.GetTypeDefinition).Where(t => Full(t).StartsWith("Kiln.GameIds.", StringComparison.Ordinal)))
            {
                var full = Full(t)["Kiln.GameIds.".Length..];
                names.Add(full);
                names.AddRange(t.GetFields().Select(f => full + "." + md.GetString(md.GetFieldDefinition(f).Name)));
            }
            return names.Order(StringComparer.Ordinal).ToList();
        }
    }

    /// <summary>A build as the compiler makes it: documentation on, the generated source embedded in the pdb.</summary>
    private static Built Build(string source, string? catalog = null, bool withCatalog = true, bool keep = false, bool editor = false, string sections = Sections)
    {
        var parse = new CSharpParseOptions(documentationMode: DocumentationMode.Diagnose);
        var comp = CSharpCompilation.Create("TestMod",
            [CSharpSyntaxTree.ParseText("global using System; global using Kiln;", parse, "Usings.cs", System.Text.Encoding.UTF8), CSharpSyntaxTree.ParseText(source, parse, "Mod.cs", System.Text.Encoding.UTF8)],
            TypedHarness.Refs(), new CSharpCompilationOptions(OutputKind.DynamicallyLinkedLibrary, deterministic: true, nullableContextOptions: NullableContextOptions.Enable));
        var global = new Dictionary<string, string> { ["build_property.KilnGameIdsList"] = sections, ["build_property.UsingKilnSdk"] = "true" };
        if (keep) global["build_property.KilnGameIdsKeepUnused"] = "true";
        if (editor) global[GameIdsGenerator.EditorKey] = "true";
        GeneratorDriver driver = CSharpGeneratorDriver.Create([new GameIdsGenerator().AsSourceGenerator()],
            withCatalog ? [new TypedHarness.Text(TypedHarness.CatalogPath, catalog ?? TypedHarness.Fixture)] : [], parse, new TypedHarness.Provider(global));
        driver = driver.RunGeneratorsAndUpdateCompilation(comp, out var output, out _);
        using var dll = new MemoryStream();
        using var xml = new MemoryStream();
        var embedded = output.SyntaxTrees.Skip(2).Select(t => EmbeddedText.FromSource(t.FilePath, t.GetText())).ToList();
        var emit = output.Emit(dll, xmlDocumentationStream: xml, options: new EmitOptions(debugInformationFormat: DebugInformationFormat.Embedded), embeddedTexts: embedded);
        return new Built(output, driver.GetRunResult(), emit.Success ? dll.ToArray() : [], System.Text.Encoding.UTF8.GetString(xml.ToArray()),
            output.GetDiagnostics().Where(d => d.Severity >= DiagnosticSeverity.Warning).ToList());
    }

    private static void Clean(Built b) => Assert.True(b.Warnings.Count == 0 && b.Dll.Length > 0, string.Join("\n", b.Warnings.Take(15)));

    [Fact]
    public void A_build_holds_the_names_the_source_uses_and_no_others()
    {
        var b = Build("""
            class Use
            {
                public string Sword = Kiln.GameIds.GameItems.Test_Frost_Blade;
                public uint Shard = Kiln.GameIds.GameItems.Ids.Test_Ice_Shard;
            }
            """);
        Clean(b);
        Assert.Equal(["GameItems", "GameItems.Ids", "GameItems.Ids.Test_Frost_Blade", "GameItems.Ids.Test_Ice_Shard", "GameItems.Test_Frost_Blade", "GameItems.Test_Ice_Shard"], b.Names());
        Assert.DoesNotContain("always cold", b.Xml);          // the game's texts stay on the author's machine
        Assert.DoesNotContain("10000001", b.Source);          // which build the catalog is of: only GameCatalog says
        Assert.DoesNotContain("Test_", b.Xml);
    }

    [Fact]
    public void Every_way_to_write_a_name_counts()
    {
        var b = Build("""
            using static Kiln.GameIds.GameItems;
            using P = Kiln.GameIds.GamePerks;
            using ItemIds = Kiln.GameIds.GameItems.Ids;
            /// <summary>Not <see cref="Kiln.GameIds.GameRecipes.Test_Frost_Blade"/>.</summary>
            public class Use
            {
                /// <summary>By word.</summary>
                public string A = Test_Frost_Blade, B = P.Perk_Test_Frost_Damage, C = nameof(Kiln.GameIds.GameTemplates.Projectile_Test_Snowball),
                    D = $"{Kiln.GameIds.GameWorkshops.Test_Workshop_Forge}", E = Kiln.GameIds.GameMaterials.@StoneRough, F = Kiln.GameIds.GameBuffs.Chilled_0e0e000\u0031;
                /// <summary>Through an alias.</summary>
                public uint G = ItemIds.Test_Old_Lantern;
                /// <summary>The class itself.</summary>
                public Type H = typeof(Kiln.GameIds.GameSkills);
            }
            """);
        Clean(b);
        var names = b.Names();
        foreach (var n in new[] { "GameItems.Test_Frost_Blade", "GamePerks.Perk_Test_Frost_Damage", "GameTemplates.Projectile_Test_Snowball", "GameWorkshops.Test_Workshop_Forge",
                     "GameMaterials.StoneRough", "GameBuffs.Chilled_0e0e0001", "GameItems.Ids.Test_Old_Lantern", "GameRecipes.Test_Frost_Blade", "GameSkills" })
            Assert.Contains(n, names);
        Assert.DoesNotContain(names, n => n.Contains("Frostling") || n.Contains("Test_Ability_Blink") || n.Contains("Guids"));
    }

    [Fact]
    public void Keywords_as_names_count_without_their_at_sign()
    {
        const string cat = """{"kind":"kiln.catalog","sections":{"items":[{"name":"class"},{"name":"event"}]}}""";
        var b = Build("class Use { public string A = Kiln.GameIds.GameItems.@class; }", cat, sections: "Items");
        Clean(b);
        Assert.Equal(["GameItems", "GameItems.class"], b.Names());
    }

    [Fact]
    public void A_repeated_name_keeps_its_number()
    {
        // _2 counts over the whole catalog, so the build's constant is the one the editor showed
        const string cat = """{"kind":"kiln.catalog","sections":{"items":[{"name":"a b"},{"name":"a_b"},{"name":"a-b"}]}}""";
        const string use = "class Use { public string A = Kiln.GameIds.GameItems.a_b_3; }";
        Assert.Contains("a_b_3 = \"a-b\"", Build(use, cat, sections: "Items", editor: true).Source);
        var b = Build(use, cat, sections: "Items");
        Clean(b);
        Assert.Contains("a_b_3 = \"a-b\"", b.Source);
        Assert.DoesNotContain("a_b_2", b.Source);
    }

    [Theory]
    [InlineData("class Use { string A = GameItems.Test_Frost_Bladd; }")]              // a typo
    [InlineData("class Use { string A = GameItem.Test_Frost_Blade; }")]               // a typo in the class
    [InlineData("class Use { uint A = GameItems.Ids.Test_Frost_Bladd; string B = GameItems.Guids.Nope; }")]
    [InlineData("class Use { uint A = GameMaterials.Ids.StoneRough; }")]              // the game has no ids for these
    [InlineData("class Use { string A = GameSounds.Test; }")]                         // a section not asked for
    [InlineData("class Use { string A = GameCatalog.Sied; }")]
    [InlineData("class Use { object A = GameFields.Items.MaxStackSiez; }")]
    [InlineData("class Use { object A = GameFields.Itmes.MaxStackSize, B = GameFields.Items.DamageSetup.Dmg, C = GameEnums.ItemRarity.Epci, D = GameEnums.Nope.X; }")]
    [InlineData("class Use { object A = GameFields.Templates.ImpactConfiguration.ConfigValues.ManaCots; }")]
    [InlineData("class Use { void M(GameDataEntry e) { e.Set(GameFields.Items.ItemId, 5u); e.Set(GameFields.Items.Rarity, 1.5f); } }")]
    public void A_name_that_is_not_there_gives_the_error_it_always_gave(string use)
    {
        static string[] Errors(Built b) => b.Warnings.Where(d => d.Severity == DiagnosticSeverity.Error).Select(d => d.ToString()).Order(StringComparer.Ordinal).ToArray();
        var editor = Errors(Build("using Kiln.GameIds;\n" + use, editor: true));
        Assert.NotEmpty(editor);
        Assert.Equal(editor, Errors(Build("using Kiln.GameIds;\n" + use)));
    }

    [Fact]
    public void An_unused_using_compiles_and_leaves_nothing_in_the_dll()
    {
        var b = Build("using Kiln.GameIds;\nclass Use { }");
        Assert.True(b.Dll.Length > 0, string.Join("\n", b.Warnings));
        Assert.Empty(b.Names());
        Assert.DoesNotContain("GameIds", b.Xml);
    }

    [Fact]
    public void A_mod_that_uses_no_ids_builds_the_same_with_and_without_a_catalog()
    {
        const string use = "class Use { public string A = \"Test_Frost_Blade\"; }";
        var with = Build(use);
        Assert.Empty(with.Files);
        Assert.Equal(Build(use, withCatalog: false).Dll, with.Dll);
        Assert.Equal(Build(use, withCatalog: false).Xml, with.Xml);
    }

    private const string Uses = """
        using Kiln.GameIds;
        class Use
        {
            public object[] A =
            [
                GameItems.Test_Ice_Shard, GameItems.Test_Frost_Blade, GameItems.Ids.Test_Ice_Shard, GameItems.Guids.Test_Frost_Blade, GameBuffs.Chilled_0e0e0001, GameWorkshops.Test_Workshop_Forge,
                GameCatalog.SteamBuild, GameFields.Items.MaxStackSize, GameFields.Items.DamageSetup.DmgMod, GameFields.Items.Rarity, GameFields.Items.Tags[2].Weight, GameFields.Items.Tags.All.Tag,
                GameFields.Templates.ImpactConfiguration.ConfigValues.SpawnThing, GameFields.Templates.LifeTime.LifeTime,
            ];
        }
        """;

    [Fact]
    public void Another_catalog_of_the_same_game_build_gives_the_same_dll()
    {
        var one = Build(Uses);
        var other = Build(Uses, Other);
        Clean(one);
        Clean(other);
        Assert.Equal(one.Source, other.Source);
        Assert.Equal(one.Xml, other.Xml);
        Assert.Equal(one.Dll, other.Dll);
        // the test's own proof that the two catalogs differ: whole lists do not come out the same
        Assert.NotEqual(Build(Uses, keep: true).Source, Build(Uses, Other, keep: true).Source);
    }

    [Fact]
    public void Keep_unused_puts_the_whole_lists_into_the_dll()
    {
        const string use = "class Use { }";
        var kept = Build(use, keep: true);
        Clean(kept);
        Assert.Contains("GameItems.Test_Old_Lantern", kept.Names());
        Assert.Contains("GameItems.Guids.Test_Old_Lantern", kept.Names());
        Assert.Contains("GameFieldNodes.ConfigValues", kept.Names());
        Assert.Contains("always cold", kept.Xml);
        Assert.Equal(Build(use, editor: true).Source, kept.Source);   // what an editor sees
    }

    [Fact]
    public void Fields_hold_the_paths_the_source_uses()
    {
        var b = Build("""
            using Kiln.GameIds;
            class Use
            {
                public object A = GameFields.Items.DamageSetup.DmgMod, B = GameFields.Items.Rarity;
            }
            """);
        Clean(b);
        var names = b.Names();
        // an enum stays whole: Field<T> reads its values by name when the mod runs
        Assert.Contains("GameEnums.ItemRarity.Common", names);
        Assert.Contains("GameEnums.ItemRarity.Legendary", names);
        Assert.Equal(["GameEnums", "GameEnums.ItemRarity", "GameFieldNodes", "GameFieldNodes.Items_DamageSetup", "GameFields", "GameFields.Items"],
            names.Where(n => n.StartsWith("GameField", StringComparison.Ordinal) && !n.EndsWith("._p", StringComparison.Ordinal) || n is "GameEnums" or "GameEnums.ItemRarity"));
        Assert.DoesNotContain("maxStackSize", b.Source);
        Assert.DoesNotContain("Templates", b.Source);
    }

    [Fact]
    public void A_structure_or_an_enum_named_by_hand_is_there()
    {
        var b = Build("""
            using Kiln.GameIds;
            class Use
            {
                public Field<float> A(GameFieldNodes.Items_DamageSetup d) => d.DmgMod;
                public Field<int> B(GameFieldNodes.ConfigValues c) => c.ManaCost;
                public GameEnums.FactionType C = default;
            }
            """);
        Clean(b);
        Assert.DoesNotContain("class GameFields", b.Source);
        Assert.DoesNotContain("SpawnThing", b.Source);
    }

    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public void Typing_does_not_run_the_generator_again(bool editor)
    {
        const string one = "class Use { string A = Kiln.GameIds.GameItems.Test_Frost_Blade; }";
        var global = new Dictionary<string, string> { ["build_property.KilnGameIdsList"] = "Items" };
        if (editor) global[GameIdsGenerator.EditorKey] = "true";
        GeneratorDriver driver = CSharpGeneratorDriver.Create([new GameIdsGenerator().AsSourceGenerator()], [new TypedHarness.Text(TypedHarness.CatalogPath, TypedHarness.Fixture)],
            optionsProvider: new TypedHarness.Provider(global), driverOptions: new GeneratorDriverOptions(IncrementalGeneratorOutputKind.None, trackIncrementalGeneratorSteps: true));
        var comp = TypedHarness.Compilation(one);
        driver = driver.RunGenerators(comp);
        IncrementalStepRunReason[] Again(string source)
        {
            var next = comp.ReplaceSyntaxTree(comp.SyntaxTrees[1], CSharpSyntaxTree.ParseText(source, path: "Mod.cs"));
            return driver.RunGenerators(next).GetRunResult().Results[0].TrackedOutputSteps.SelectMany(s => s.Value).SelectMany(s => s.Outputs).Select(o => o.Reason).Distinct().ToArray();
        }
        if (editor) Assert.Equal([IncrementalStepRunReason.Cached], Again(one.Replace("; }", ", New = Test_Ice_Shard; }")));   // whatever is typed
        Assert.Equal([IncrementalStepRunReason.Cached], Again(one.Replace("; }", " + \"x\"; /* a comment */ }")));   // no new name: a build is as quiet
    }
}
