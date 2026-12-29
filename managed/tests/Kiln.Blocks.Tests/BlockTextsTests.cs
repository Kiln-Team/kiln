// SPDX-License-Identifier: MIT
// Texts per language on a spell, its eternal, a status, a perk and an ability (0.2.0-dev.33.23, sailia's More Spells ask: French and German): the same
// "texts" map an item and a talent take, on the same path. Each block is written as a mod writes it (blocks/*.json), and what kiln.content is handed
// (an item's define() JSON, a clone's definition) is read per game language by kiln.content's own rule (newcontent.cpp pick_text, below): a French and a
// German text show, and English (the block's name and description) shows for a language the block does not give and for a text a language leaves out.
using System.Text;
using System.Text.Json.Nodes;
using Xunit;

namespace Kiln.BlockTests;

[Collection("volleys")]  // spells lower deliveries (Volleys' statics), as EternalOverrideTests
public sealed class BlockTextsTests
{
    // French: a name and a description; German: a name only (its description is the English one); nothing in Japanese (all English)
    private const string Texts = """
        "texts": { "fr": { "name": "Engelure", "description": "Gelé jusqu'aux os." }, "de": { "name": "Frostbiss" } }
        """;

    private const string Bolt = """ "cast": { "manaCost": 10 }, "delivery": { "type": "projectile", "onHit": [ { "damage": { "ice": 20 } } ] } """;
    private const string Heal = """ "delivery": { "type": "projectile", "onHit": [ { "heal": 1 } ] } """;

    /// <summary>What a language shows of a definition's slot ("name" or "description"), as kiln.content chooses it: newcontent.cpp keeps the definition's
    /// displayName / description as "*" and each language's text by its key ("pt_BR" -> "pt-br"), then pick_text takes that key, its primary language,
    /// "en", then "*". Null: none of the definition's (a clone shows its base's).</summary>
    private static string? Shown(JsonNode def, string slot, string language)
    {
        var set = new Dictionary<string, string>(StringComparer.Ordinal);
        if (def[slot == "name" ? "displayName" : slot] is JsonValue english && english.GetValue<string>() is { Length: > 0 } e) set["*"] = e;
        foreach (var (key, text) in def["texts"]?.AsObject() ?? new JsonObject())
            if (text?[slot] is JsonValue v && v.GetValue<string>() is { Length: > 0 } t) set[key.ToLowerInvariant().Replace('_', '-')] = t;
        if (set.TryGetValue(language, out var x)) return x;
        var dash = language.IndexOf('-');
        if (dash > 0 && set.TryGetValue(language[..dash], out x)) return x;
        return set.GetValueOrDefault("en") ?? set.GetValueOrDefault("*");
    }

    private sealed class Capture : Lowered.ILoweredSink
    {
        public readonly List<ItemDefinition> Items = [];
        public readonly List<(string Section, JsonObject Def)> Clones = [];
        public void Program(ulong owner, Guid guid, byte[] blob) { }
        public void Clone(ulong owner, string section, JsonObject def) => Clones.Add((section, def));
        public void Item(ulong owner, ItemDefinition d) => Items.Add(d);
        public void Recipe(ulong owner, RecipeDefinition d) { }
    }

    /// <summary>A block as blocks/*.json gives it, lowered, and what its commit hands to kiln.content.</summary>
    private static (Capture Sent, JsonObject Lowered) Commit<T>(string name, string json) where T : class, IBlock
    {
        var (_, sent, lowered) = CommitBlock(name, BlockJson.Parse<T>(json));
        return (sent, lowered);
    }

    private static (BlockHandle Handle, Capture Sent, JsonObject Lowered) CommitBlock<T>(string name, T block) where T : class, IBlock
    {
        var (handle, low, _) = Compiler.Lower(ItemCompileGoldenTests.NewMod(), name, block);
        var sent = new Capture();
        var (prior, boot) = (Lowered._sinkOverride, Lowered._bootLowering);
        (Lowered._sinkOverride, Lowered._bootLowering) = (sent, true);   // the registrations only: nothing waits for a running game
        try
        {
            low.CommitRegistrations();
        }
        finally
        {
            (Lowered._sinkOverride, Lowered._bootLowering) = (prior, boot);
        }
        return (handle, sent, low.Json);
    }

    /// <summary>The JSON kiln.content's define() gets for an item (NewContent.ToJson).</summary>
    private static JsonObject Defined(ItemDefinition d) => NewContent.ToJson(d);

    private static void FrenchGermanEnglish(JsonNode def, string name, string? description)
    {
        Assert.Equal("Engelure", Shown(def, "name", "fr-fr"));
        Assert.Equal("Gelé jusqu'aux os.", Shown(def, "description", "fr-fr"));
        Assert.Equal("Engelure", Shown(def, "name", "fr-ca"));          // the primary language's
        Assert.Equal("Frostbiss", Shown(def, "name", "de-de"));
        Assert.Equal(description, Shown(def, "description", "de-de"));  // German gives no description: the English one
        Assert.Equal(name, Shown(def, "name", "ja-jp"));                // a language the block does not give: English
        Assert.Equal(description, Shown(def, "description", "ja-jp"));
        Assert.Equal(name, Shown(def, "name", "en-us"));
    }

    [Fact]
    public void A_spell_shows_its_name_and_description_in_french_and_german_and_english_elsewhere()
    {
        var (sent, lowered) = Commit<SpellBlock>("chill", $$"""{ "name": "Chill", "description": "Frozen to the bone.", {{Texts}}, {{Bolt}} }""");
        var item = Defined(Assert.Single(sent.Items));
        FrenchGermanEnglish(item, "Chill", "Frozen to the bone.");
        Assert.Equal(["de", "fr"], lowered["items"]![0]!["texts"]!.AsArray().Select(x => (string)x!));   // `kiln blocks` lists them
    }

    [Fact]
    public void An_eternal_shows_its_own_texts_and_takes_the_spells_description_per_language()
    {
        // its own name in French and German; no description of its own: the spell's, per language
        var (sent, _) = Commit<SpellBlock>("chill", $$"""
            { "name": "Chill", "description": "Frozen to the bone.", {{Texts}}, {{Bolt}},
              "eternal": { "level": 45, "texts": { "fr": { "name": "Engelure éternelle" }, "de": { "name": "Ewiger Frostbiss" } } } }
            """);
        Assert.Equal(2, sent.Items.Count);
        var twin = Defined(sent.Items.Single(i => i.Name.EndsWith("-eternal", StringComparison.Ordinal)));
        Assert.Equal("Engelure éternelle", Shown(twin, "name", "fr-fr"));
        Assert.Equal("Ewiger Frostbiss", Shown(twin, "name", "de-de"));
        Assert.Equal("Eternal Chill", Shown(twin, "name", "ja-jp"));
        Assert.Equal("Gelé jusqu'aux os.", Shown(twin, "description", "fr-fr"));   // the spell's French description
        Assert.Equal("Frozen to the bone.", Shown(twin, "description", "de-de"));
        Assert.Equal("Frozen to the bone.", Shown(twin, "description", "ja-jp"));

        // a description of its own: its texts' and its English one, nothing of the spell's
        (sent, _) = Commit<SpellBlock>("chill", $$"""
            { "name": "Chill", "description": "Frozen to the bone.", {{Texts}}, {{Bolt}},
              "eternal": { "level": 45, "name": "Deep Chill", "description": "Never thaws.", {{Texts}} } }
            """);
        twin = Defined(sent.Items.Single(i => i.Name.EndsWith("-eternal", StringComparison.Ordinal)));
        FrenchGermanEnglish(twin, "Deep Chill", "Never thaws.");
    }

    [Fact]
    public void A_status_shows_its_buff_bar_texts_in_french_and_german_and_english_elsewhere()
    {
        var (sent, lowered) = Commit<StatusBlock>("frostbite", $$"""{ "name": "Frostbite", "description": "Frozen to the bone.", "seconds": 4, {{Texts}} }""");
        var (section, def) = Assert.Single(sent.Clones, c => c.Section == "buffs");
        FrenchGermanEnglish(def, "Frostbite", "Frozen to the bone.");
        Assert.Equal("Engelure", GameDataCloneNames.NameIn(def.ToJsonString(), "fr-fr"));   // the name mods read (GameDataEntry.DisplayName, DisplayNameIn) follows
        Assert.Equal("Frostbite", GameDataCloneNames.NameIn(def.ToJsonString(), "ja-jp"));
        Assert.True(JsonNode.DeepEquals(def["texts"], lowered["buffs"]![0]!["texts"]));
    }

    [Fact]
    public void A_status_without_a_description_has_none_in_any_language()
    {
        var (sent, _) = Commit<StatusBlock>("frostbite", """{ "name": "Frostbite", "seconds": 4, "texts": { "fr": { "name": "Engelure" } } }""");
        var def = sent.Clones.Single(c => c.Section == "buffs").Def;
        Assert.Equal("Engelure", Shown(def, "name", "fr-fr"));
        Assert.Null(Shown(def, "description", "fr-fr"));
        Assert.NotNull(def["fields"]!["description"]);   // the loca tag no table has: none, not the look's
    }

    [Fact]
    public void A_perk_shows_its_tooltip_texts_in_french_and_german_and_english_elsewhere()
    {
        var (sent, _) = Commit<PerkBlock>("deep-freeze", $$"""{ "name": "Frostbite", "description": "Frozen to the bone.", "modifies": { "max-health": 5 }, "value": "5", {{Texts}} }""");
        var def = sent.Clones.Single(c => c.Section == "perks").Def;
        FrenchGermanEnglish(def, "Frostbite", "Frozen to the bone.");
        Assert.Equal("Frostbiss", GameDataCloneNames.NameIn(def.ToJsonString(), "de-de"));
    }

    [Fact]
    public void An_ability_carries_its_texts_per_language()
    {
        var (_, lowered) = Commit<AbilityBlock>("frostbite", $$"""{ "name": "Frostbite", "description": "Frozen to the bone.", {{Heal}}, {{Texts}} }""");
        Assert.Equal(["de", "fr"], lowered["ability"]!["texts"]!.AsArray().Select(x => (string)x!));
    }

    [Theory]
    [InlineData("statuses", """{ "name": "S", "seconds": 4, "texts": { "fr": { "caption": "x" } } }""", "texts.fr.caption")]
    [InlineData("statuses", """{ "name": "S", "seconds": 4, "texts": { "f": { "name": "x" } } }""", "texts.f")]
    [InlineData("statuses", """{ "name": "S", "seconds": 4, "texts": { "fr fr": { "name": "x" } } }""", "texts.fr fr")]
    [InlineData("statuses", """{ "name": "S", "seconds": 4, "texts": { "fr": { "description": "x" } } }""", "texts.fr.description")]
    [InlineData("perks", """{ "name": "P", "modifies": { "max-health": 5 }, "texts": { "de": { "description": "x" } } }""", "texts.de.description")]
    [InlineData("abilities", """{ "name": "A", "delivery": { "type": "projectile", "onHit": [ { "heal": 1 } ] }, "texts": { "de": { "description": "x" } } }""", "texts.de.description")]
    public void A_text_kiln_content_would_refuse_or_show_wrong_is_refused_at_load(string section, string json, string field)
    {
        var e = Assert.Throws<BlockError>(() => section switch
        {
            "statuses" => Commit<StatusBlock>("t", json),
            "perks" => Commit<PerkBlock>("t", json),
            _ => Commit<AbilityBlock>("t", json),
        });
        Assert.Equal(field, e.Field);
    }

    [Fact]
    public void A_spell_and_its_eternal_refuse_a_description_with_no_english_one()
    {
        var spell = Assert.Throws<BlockError>(() => Commit<SpellBlock>("s", $$"""{ "name": "S", "texts": { "fr": { "description": "x" } }, {{Bolt}} }"""));
        Assert.Equal("texts.fr.description", spell.Field);
        var twin = Assert.Throws<BlockError>(() => Commit<SpellBlock>("s", $$"""{ "name": "S", {{Bolt}}, "eternal": { "texts": { "fr": { "description": "x" } } } }"""));
        Assert.Equal("eternal.texts.fr.description", twin.Field);
        // the spell's description is the twin's English one: its French one may go with it
        Commit<SpellBlock>("s", $$"""{ "name": "S", "description": "d", {{Bolt}}, "eternal": { "texts": { "fr": { "description": "x" } } } }""");
    }

    [Fact]
    public void A_perk_whose_stats_say_its_description_takes_a_description_per_language()
    {
        var (sent, _) = Commit<PerkBlock>("p", """{ "name": "P", "modifies": { "max-health": 5, "max-mana": 5 }, "texts": { "de": { "description": "Mehr Leben und Mana" } } }""");
        var def = sent.Clones.Single(c => c.Section == "perks").Def;
        Assert.Equal("Mehr Leben und Mana", Shown(def, "description", "de-de"));
        Assert.NotNull(Shown(def, "description", "fr-fr"));   // the stats' English text
    }

    private const string PropLook = "Prop_Decoration_Comfort1_T0_Table_Medium";

    private static readonly Dictionary<string, ItemTexts> SampleTexts = new()
    {
        ["fr"] = new() { Name = "Engelure", Description = "Gelé jusqu'aux os." },
        ["de"] = new() { Name = "Frostbiss" },
    };

    private static PropBlock MakePlaced(string kind, string name, string? description, IReadOnlyDictionary<string, ItemTexts>? texts) => kind switch
    {
        "prop" => new PropBlock { Name = name, Description = description, Texts = texts, Visual = new VisualBlock { Like = PropLook } },
        "station" => new StationBlock { Name = name, Description = description, Texts = texts },
        "container" => new ContainerBlock { Name = name, Description = description, Texts = texts },
        "door" => new DoorBlock { Name = name, Description = description, Texts = texts },
        "bed" => new BedBlock { Name = name, Description = description, Texts = texts },
        "seat" => new SeatBlock { Name = name, Description = description, Texts = texts },
        _ => throw new ArgumentOutOfRangeException(nameof(kind)),
    };

    private static (BlockHandle Handle, Capture Sent, JsonObject Lowered) CommitPlaced(string kind, string name, string json) => kind switch
    {
        "prop" => CommitBlock(name, BlockJson.Parse<PropBlock>(json)),
        "station" => CommitBlock(name, BlockJson.Parse<StationBlock>(json)),
        "container" => CommitBlock(name, BlockJson.Parse<ContainerBlock>(json)),
        "door" => CommitBlock(name, BlockJson.Parse<DoorBlock>(json)),
        "bed" => CommitBlock(name, BlockJson.Parse<BedBlock>(json)),
        "seat" => CommitBlock(name, BlockJson.Parse<SeatBlock>(json)),
        _ => throw new ArgumentOutOfRangeException(nameof(kind)),
    };

    private static (BlockHandle Handle, Capture Sent, JsonObject Lowered) CommitPlaced(string kind, string name, PropBlock block) => kind switch
    {
        "prop" => CommitBlock(name, block),
        "station" => CommitBlock(name, (StationBlock)block),
        "container" => CommitBlock(name, (ContainerBlock)block),
        "door" => CommitBlock(name, (DoorBlock)block),
        "bed" => CommitBlock(name, (BedBlock)block),
        "seat" => CommitBlock(name, (SeatBlock)block),
        _ => throw new ArgumentOutOfRangeException(nameof(kind)),
    };

    [Theory]
    [InlineData("prop")]
    [InlineData("station")]
    [InlineData("container")]
    [InlineData("door")]
    [InlineData("bed")]
    [InlineData("seat")]
    public void Placed_blocks_show_their_item_name_and_description_per_language_in_json_and_csharp(string kind)
    {
        var extra = kind == "prop" ? $$""", "visual": { "like": "{{PropLook}}" }""" : "";
        var (_, sentJson, lowJson) = CommitPlaced(kind, "chill-piece", $$"""{ "name": "Chill Piece", "description": "Frozen to the bone.", {{Texts}}{{extra}} }""");
        var (_, sentCs, lowCs) = CommitPlaced(kind, "chill-piece", MakePlaced(kind, "Chill Piece", "Frozen to the bone.", SampleTexts));

        var itemJson = Defined(Assert.Single(sentJson.Items));
        var itemCs = Defined(Assert.Single(sentCs.Items));
        FrenchGermanEnglish(itemJson, "Chill Piece", "Frozen to the bone.");
        Assert.Equal(itemJson.ToJsonString(), itemCs.ToJsonString());
        Assert.Equal(lowJson.ToJsonString(), lowCs.ToJsonString());
        Assert.Equal(["de", "fr"], lowJson["items"]![0]!["texts"]!.AsArray().Select(x => (string)x!));
        Assert.Equal(["de", "fr"], lowJson["itemParts"]!["texts"]!.AsArray().Select(x => (string)x!));

        // Texts go on the placing item, never on the placed template or a container's opened window title.
        var tpl = Assert.Single(sentJson.Clones, c => c.Section == "templates").Def;
        Assert.Null(tpl["texts"]);
        if (kind == "container") Assert.Null(lowJson["furniture"]!["windowTitle"]);
    }

    [Theory]
    [InlineData("prop")]
    [InlineData("station")]
    [InlineData("container")]
    [InlineData("door")]
    [InlineData("bed")]
    [InlineData("seat")]
    public void Placed_block_without_english_description_takes_names_per_language(string kind)
    {
        var (_, sent, _) = CommitPlaced(kind, "piece", MakePlaced(kind, "Oak Piece", null, new Dictionary<string, ItemTexts> { ["fr"] = new() { Name = "Pièce en chêne" } }));
        var item = Defined(Assert.Single(sent.Items));
        Assert.Equal("Pièce en chêne", Shown(item, "name", "fr-fr"));
        Assert.Equal("Oak Piece", Shown(item, "name", "ja-jp"));
        Assert.Null(Shown(item, "description", "fr-fr"));
        Assert.Equal("", (string?)item["description"]);
    }

    [Theory]
    [InlineData("prop", "a prop")]
    [InlineData("station", "a station")]
    [InlineData("container", "a container")]
    [InlineData("door", "a door")]
    [InlineData("bed", "a bed")]
    [InlineData("seat", "a seat")]
    public void Placed_blocks_refuse_other_text_keys_bad_languages_null_entries_and_orphan_descriptions(string kind, string what)
    {
        var extra = kind == "prop" ? $$""", "visual": { "like": "{{PropLook}}" }""" : "";
        foreach (var (field, value) in new (string, ItemTexts)[]
        {
            ("caption", new() { Caption = "x" }),
            ("lore", new() { Lore = "x" }),
            ("acquisitionHint", new() { AcquisitionHint = "x" }),
            ("primaryAction", new() { PrimaryAction = "x" }),
            ("secondaryAction", new() { SecondaryAction = "x" }),
            ("tertiaryAction", new() { TertiaryAction = "x" }),
        })
        {
            var e = Assert.Throws<BlockError>(() => CommitPlaced(kind, "bad", MakePlaced(kind, "X", "Desc", new Dictionary<string, ItemTexts> { ["fr"] = value })));
            Assert.Equal($"texts.fr.{field}", e.Field);
            Assert.Equal($"{what}'s texts are a name and a description", e.Problem);
        }

        foreach (var badLang in new[] { "f", "fr fr" })
        {
            var e = Assert.Throws<BlockError>(() => CommitPlaced(kind, "bad", $$"""{ "name": "X", "texts": { "{{badLang}}": { "name": "x" } }{{extra}} }"""));
            Assert.Equal($"texts.{badLang}", e.Field);
            Assert.Contains("is no language key", e.Problem, StringComparison.Ordinal);
        }

        var nullEntry = Assert.Throws<BlockError>(() => CommitPlaced(kind, "bad", MakePlaced(kind, "X", "Desc", new Dictionary<string, ItemTexts> { ["fr"] = null! })));
        Assert.Equal("texts.fr", nullEntry.Field);
        Assert.Equal("a language's texts are { \"name\", \"description\" }", nullEntry.Problem);

        foreach (var english in new string?[] { null, "   " })
        {
            var e = Assert.Throws<BlockError>(() => CommitPlaced(kind, "bad", MakePlaced(kind, "X", english, new Dictionary<string, ItemTexts> { ["fr"] = new() { Description = "x" } })));
            Assert.Equal("texts.fr.description", e.Field);
            Assert.StartsWith($"give {what} a description too:", e.Problem, StringComparison.Ordinal);
        }
    }

    [Theory]
    [InlineData("prop", "Prop_Decoration_Comfort1_T0_Table_Medium", "prop")]
    [InlineData("station", "Craftingstation_Workbench", "station")]
    [InlineData("container", "Prop_Storage_24_T1_Box", "prop")]
    [InlineData("door", "Prop_Decoration_T0_Door_Wooden", "prop")]
    [InlineData("bed", "Prop_Decoration_Comfort2_T1_Bed", "prop")]
    [InlineData("seat", "Prop_Decoration_Comfort1_T1_Chair", "prop")]
    public void Placed_blocks_without_texts_keep_the_same_ids_and_bytes(string kind, string starter, string suffix)
    {
        var extra = kind == "prop" ? $$""", "visual": { "like": "{{PropLook}}" }""" : "";
        var (hPlain, sentPlain, lowPlain) = CommitPlaced(kind, "plain", $$"""{ "name": "Plain Piece"{{extra}} }""");
        var (hNull, sentNull, lowNull) = CommitPlaced(kind, "plain", MakePlaced(kind, "Plain Piece", null, null));
        var (hEmpty, sentEmpty, lowEmpty) = CommitPlaced(kind, "plain", MakePlaced(kind, "Plain Piece", null, new Dictionary<string, ItemTexts>()));
        var (hBlank, sentBlank, lowBlank) = CommitPlaced(kind, "plain", MakePlaced(kind, "Plain Piece", null, new Dictionary<string, ItemTexts> { ["fr"] = new() { Name = "  ", Description = "" } }));

        var expectedItemGuid = BlockIds.Derive("golden-items", "item", "plain");
        var expectedTemplateGuid = BlockIds.Derive("golden-items", "template", $"plain.{suffix}");
        var plainItem = Assert.Single(sentPlain.Items);
        Assert.Null(plainItem.Texts);

        // Compare against the unchanged ItemDefinition path (no Texts property set at all).
        var unchanged = new ItemDefinition
        {
            Guid = expectedItemGuid,
            Name = "golden-items.plain",
            BaseOn = starter,
            DisplayName = "Plain Piece",
            Description = "",
            Icon = kind == "prop" ? "item:" + PropLook : null,
            Fields = new Dictionary<string, object>(),
            Refs = new Dictionary<string, string> { ["equipment.placedEntity"] = expectedTemplateGuid.ToString() },
        };
        var unchangedItemBytes = Encoding.UTF8.GetBytes(Defined(unchanged).ToJsonString());
        var plainLowBytes = Encoding.UTF8.GetBytes(lowPlain.ToJsonString());
        var plainTplBytes = Encoding.UTF8.GetBytes(Assert.Single(sentPlain.Clones, c => c.Section == "templates").Def.ToJsonString());

        if (kind == "prop") Assert.Null(lowPlain["itemParts"]!["texts"]);
        else Assert.Null(lowPlain["itemParts"]);
        Assert.Null(lowPlain["items"]![0]!["texts"]);
        Assert.Null(Defined(plainItem)["texts"]);

        foreach (var (h, sent, low) in new[] { (hPlain, sentPlain, lowPlain), (hNull, sentNull, lowNull), (hEmpty, sentEmpty, lowEmpty), (hBlank, sentBlank, lowBlank) })
        {
            Assert.Equal(expectedItemGuid, h.Guid);
            Assert.Equal(BlockIds.Fnv(expectedItemGuid), h.Id);
            var item = Assert.Single(sent.Items);
            Assert.Null(item.Texts);
            Assert.Equal(unchangedItemBytes, Encoding.UTF8.GetBytes(Defined(item).ToJsonString()));
            Assert.Equal(plainLowBytes, Encoding.UTF8.GetBytes(low.ToJsonString()));
            Assert.Equal(plainTplBytes, Encoding.UTF8.GetBytes(Assert.Single(sent.Clones, c => c.Section == "templates").Def.ToJsonString()));
        }

        // Adding texts leaves every ID and the entire placed template unchanged.
        var (hWith, sentWith, lowWith) = CommitPlaced(kind, "plain", MakePlaced(kind, "Plain Piece", null, new Dictionary<string, ItemTexts> { ["fr"] = new() { Name = "Pièce simple" } }));
        Assert.Equal(expectedItemGuid, hWith.Guid);
        Assert.Equal(BlockIds.Fnv(expectedItemGuid), hWith.Id);
        Assert.Equal(plainTplBytes, Encoding.UTF8.GetBytes(Assert.Single(sentWith.Clones, c => c.Section == "templates").Def.ToJsonString()));
        if (kind == "station") Assert.Equal(lowPlain["workshop"]!.ToJsonString(), lowWith["workshop"]!.ToJsonString());
    }
}
