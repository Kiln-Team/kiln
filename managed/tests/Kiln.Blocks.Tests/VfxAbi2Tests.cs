// SPDX-License-Identifier: MIT
// VFX blocks, particle ABI 2: spawn shapes, velocity stretch and a mod's own particle module reach the builder in its JSON shape, and a Kiln VFX's
// per-play parameters are laid out here (a server has no VFX) for the data routes that carry a start block. The builder's side: tools/vfxcook/tests/test_vfx_abi2.py.
using System.Numerics;
using System.Text.Json.Nodes;
using Xunit;

namespace Kiln.BlockTests;

public sealed class VfxAbi2Tests
{
    private static readonly ParticleBlock Spark = new() { Burst = 8, Lifetime = 0.5f };

    private static (ModBlocks Mod, BlockHandle Vfx) WithVfx(VfxBlock v)
    {
        var mod = new ModBlocks("vfx-abi2", 1);
        var (h, _, _) = Compiler.Lower(mod, "burst", v);
        mod.Handles["burst"] = h;
        return (mod, h);
    }

    [Fact]
    public void Shapes_align_stretch_and_shader_reach_the_builder_as_its_json()
    {
        var d = Compiler.VfxDefinition(new VfxBlock
        {
            Particles =
            [
                Spark with { Shape = SpawnShape.Ring(2), Spread = Shape.Outward, Align = ParticleAlign.Velocity, Stretch = 0.1f,
                             Shader = new ParticleShader("shaders/build/swirl.spv", [6f, 0.8f]) },
                Spark with { Shape = SpawnShape.Box(1, 2, 3) },
                Spark with { Shape = SpawnShape.Sphere(2, inner: 1) },
            ],
        });
        var p = d["particles"]!.AsArray();
        Assert.Equal("""{"ring":2}""", p[0]!["shape"]!.ToJsonString());
        Assert.Equal("outward", (string?)p[0]!["spread"]);
        Assert.Equal("velocity", (string?)p[0]!["align"]);
        Assert.Equal(0.1f, (float)p[0]!["stretch"]!);
        Assert.Equal("""{"file":"shaders/build/swirl.spv","constants":[6,0.8]}""", p[0]!["shader"]!.ToJsonString());
        Assert.Equal("""{"box":[1,2,3]}""", p[1]!["shape"]!.ToJsonString());
        Assert.Equal("""{"sphere":2,"inner":1}""", p[2]!["shape"]!.ToJsonString());
    }

    [Fact]
    public void Light_fog_reaches_the_builder_and_is_checked()
    {
        // kiln#203: how much the light lights the game's volumetric fog, 0 to 1. The builder stores it in the light's flags (tools/vfxcook/tests: test_light_fog).
        var d = Compiler.VfxDefinition(new VfxBlock { Light = new LightBlock { Radius = 6f, Fog = 0.25f } });
        Assert.Equal(0.25f, (float)d["light"]!["fog"]!);
        Assert.False(Compiler.VfxDefinition(new VfxBlock { Light = new LightBlock { Radius = 6f } })["light"]!.AsObject().ContainsKey("fog"), "no Fog: the field is left out, and the builder's default of 1 stands");
        foreach (var ok in new[] { 0f, 0.5f, 1f })
            Compiler.Lower(new ModBlocks("vfx-abi2", 1), "fine", new VfxBlock { Light = new LightBlock { Fog = ok } });
        foreach (var bad in new[] { 2f, -0.5f, float.NaN, float.PositiveInfinity })
        {
            var e = Assert.Throws<BlockError>(() => Compiler.Lower(new ModBlocks("vfx-abi2", 1), "bad", new VfxBlock { Light = new LightBlock { Fog = bad } }));
            Assert.Contains("light.fog", e.Message);
        }
    }

    [Fact]
    public void The_json_shape_reads_back()
    {
        var v = System.Text.Json.JsonSerializer.Deserialize<ParticleBlock>("""{"burst":1,"shape":{"disc":1.5,"inner":0.5},"align":"velocity","stretch":0.2,"shader":"shaders/build/a.spv"}""",
            new System.Text.Json.JsonSerializerOptions { PropertyNamingPolicy = System.Text.Json.JsonNamingPolicy.CamelCase,
                Converters = { new System.Text.Json.Serialization.JsonStringEnumConverter(System.Text.Json.JsonNamingPolicy.CamelCase) } })!;
        Assert.Equal(SpawnShape.Disc(1.5f, 0.5f), v.Shape);
        Assert.Equal(ParticleAlign.Velocity, v.Align);
        Assert.Equal("shaders/build/a.spv", v.Shader!.File);
    }

    [Theory]
    [InlineData("stretch")]
    [InlineData("both")]
    [InlineData("shader")]
    [InlineData("inner")]
    public void Mistakes_are_refused_by_field(string which)
    {
        var p = which switch
        {
            "stretch" => Spark with { Stretch = 1 },
            "both" => Spark with { SpawnRadius = 1, Shape = SpawnShape.Sphere(1) },
            "shader" => Spark with { Shader = "shaders/swirl.hlsl" },
            _ => Spark with { Shape = SpawnShape.Disc(1, inner: 2) },
        };
        var e = Assert.Throws<BlockError>(() => Compiler.Lower(new ModBlocks("vfx-abi2", 1), "bad", new VfxBlock { Particles = [p] }));
        Assert.Contains("particles[0]", e.Message);
    }

    [Fact]
    public void A_status_sets_a_kiln_vfxs_parameters_in_its_buff_row()
    {
        var (mod, _) = WithVfx(new VfxBlock { Particles = [Spark] });
        var low = Compiler.Lower(mod, "chilled", new StatusBlock
        {
            Name = "Chilled", Seconds = 8,
            Vfx = new VfxRef("burst") { Parameters = new() { ["color"] = "#4080ff", ["size"] = 2f, ["count"] = 0.5f } },
        }).Low.Json.ToJsonString();
        Assert.Contains("\"parameters.data[0]\":" + (0x40u | 0x80u << 8 | 0xffu << 16 | 0xffu << 24), low);
        Assert.Contains("\"parameters.data[1]\":" + BitConverter.SingleToUInt32Bits(2f), low);
        Assert.Contains("\"parameters.data[4]\":" + BitConverter.SingleToUInt32Bits(0.5f), low);
        Assert.Contains("\"parameters.data[15]\":" + 0x4e4c494bu, low);
    }

    [Fact]
    public void Unknown_names_and_wrong_types_are_refused()
    {
        var (mod, _) = WithVfx(new VfxBlock { Particles = [Spark] });
        foreach (var (name, value) in new (string, VfxValue)[] { ("radius", 2f), ("color", 2f), ("size", "#ffffff"), ("size", 99f), ("count", VfxValue.Int(2)) })
        {
            var e = Assert.Throws<BlockError>(() => Compiler.Lower(mod, "s", new StatusBlock { Name = "S", Seconds = 1, Vfx = new VfxRef("burst") { Parameters = new() { [name] = value } } }));
            Assert.Contains($"parameters.{name}", e.Message);
        }
    }

    [Fact]
    public void The_block_layout()
    {
        var w = VfxParameterBlock.Of(new Dictionary<string, VfxValue> { ["brightness"] = 3f, ["color"] = "#10203080" }, (f, why) => new Exception(f + why));
        Assert.Equal(16, w.Length);
        Assert.Equal(0x10u | 0x20u << 8 | 0x30u << 16 | 0x80u << 24, w[0]);
        Assert.Equal(BitConverter.SingleToUInt32Bits(1f), w[1]);
        Assert.Equal(BitConverter.SingleToUInt32Bits(3f), w[3]);
        Assert.Equal(0x4e4c494bu, w[15]);
        Assert.Equal(["color", "size", "speed", "brightness", "count", "age", "number0", "number1", "number2", "number3", "number4", "number5", "number6", "number7"],
            VfxParameterBlock.Names);
        Assert.Equal(0u, w[5]);  // age: 0, the effect starts at its beginning
        // since 1.0: age is seconds into its life, not a factor, so any finite non-negative float is written (above 1,000,000 warns)
        var late = VfxParameterBlock.Of(new Dictionary<string, VfxValue> { ["age"] = 90f }, (f, why) => new Exception(f + why));
        Assert.Equal(BitConverter.SingleToUInt32Bits(90f), late[5]);
        var veryLate = VfxParameterBlock.Of(new Dictionary<string, VfxValue> { ["age"] = 2_000_000f }, (f, why) => new Exception($"{f}: {why}"));
        Assert.Equal(BitConverter.SingleToUInt32Bits(2_000_000f), veryLate[5]);
        var negAge = Assert.Throws<Exception>(() => VfxParameterBlock.Of(new Dictionary<string, VfxValue> { ["age"] = -1f }, (f, why) => new Exception($"{f}: {why}")));
        Assert.Contains("age:", negAge.Message);
    }

    [Fact]
    public void The_effects_numbers_go_after_the_factors_and_take_any_finite_number()
    {
        var w = VfxParameterBlock.Of(new Dictionary<string, VfxValue> { ["number0"] = -12.5f, ["number7"] = 4000f }, (f, why) => new Exception(f + why));
        Assert.Equal(BitConverter.SingleToUInt32Bits(-12.5f), w[6]);
        Assert.Equal(BitConverter.SingleToUInt32Bits(4000f), w[13]);
        Assert.Equal(0u, w[7]);
        Assert.Equal(0u, w[5]);    // the age's
        Assert.Equal(0u, w[14]);   // left free
        Assert.Equal(0x4e4c494bu, w[15]);
        var both = VfxParameterBlock.Of(new Dictionary<string, VfxValue> { ["age"] = 2f, ["number0"] = 3f }, (f, why) => new Exception(f + why));
        Assert.Equal((BitConverter.SingleToUInt32Bits(2f), BitConverter.SingleToUInt32Bits(3f)), (both[5], both[6]));
        foreach (var (name, value) in new (string, VfxValue)[] { ("number8", 1f), ("number1", "#ffffff"), ("number1", float.NaN), ("number1", float.PositiveInfinity) })
            Assert.Equal(name, Assert.Throws<Exception>(() => VfxParameterBlock.Of(new Dictionary<string, VfxValue> { [name] = value }, (f, why) => new Exception(f))).Message);
    }
    [Theory]
    [InlineData(float.NaN)]
    [InlineData(float.PositiveInfinity)]
    [InlineData(float.NegativeInfinity)]
    [InlineData(float.MaxValue)]
    [InlineData(-1f)]
    public void Nonfinite_and_out_of_range_play_factors_are_refused_by_name(float value)
    {
        foreach (var name in VfxParameterBlock.Names.Skip(1))
        {
            // number0 to number7 take any finite number; age takes any finite non-negative number (tested up to 1,000,000 s)
            if ((name.StartsWith("number", StringComparison.Ordinal) && float.IsFinite(value))
                || (name == "age" && float.IsFinite(value) && value >= 0f))
            {
                VfxParameterBlock.Of(new Dictionary<string, VfxValue> { [name] = value }, (field, why) => new ArgumentException(why, field));
                continue;
            }
            var error = Assert.Throws<ArgumentException>(() => VfxParameterBlock.Of(
                new Dictionary<string, VfxValue> { [name] = value }, (field, why) => new ArgumentException(why, field)));
            Assert.Equal(name, error.ParamName);
        }
    }

    [Theory]
    [InlineData("39745562-5d58-4749-bc64-582e5630324a")]
    [InlineData("00000000-0000-0000-0000-000000000001")]
    public void A_replacement_takes_the_game_materials_guid(string target)
    {
        // Which material that is, and whether this game has it, is kiln.vfx's to check when it serves the override under the mod's owner.
        var (h, low, _) = Compiler.Lower(new ModBlocks("vfx-abi2", 1), "replacement", new MaterialBlock { Replaces = target });
        Assert.Equal(Guid.Parse(target), h.Guid);
        Assert.Equal(target, low.Json["material"]!.GetValue<string>());
        Assert.Equal(target, low.Json["definition"]!["replaces"]!.GetValue<string>());
    }

    [Fact]
    public void Replacement_mistakes_name_the_field()
    {
        foreach (var m in new[] { new MaterialBlock { Replaces = "workbench" }, new MaterialBlock { Replaces = "39745562-5d58-4749-bc64-582e5630324a", Was = "old" } })
        {
            var e = Assert.Throws<BlockError>(() => Compiler.Lower(new ModBlocks("vfx-abi2", 1), "bad", m));
            Assert.Contains("replaces", e.Message);
        }
    }

    [Fact]
    public void Timing_accounts_for_the_maximum_play_count()
    {
        var (seconds, loops) = VfxTiming.Of(new VfxBlock { Particles = [Spark] });
        Assert.False(loops);
        Assert.Equal(0.001 + 2.0 / 60 + 0.5, seconds, 5);
    }

    [Fact]
    public void An_emitter_on_the_plays_clock_takes_longer_at_a_low_speed()
    {
        // PlayLength in native/services/vfx/cook/build.cpp: the delay and the duration run at the play's speed, the last particles live as long as ever.
        var stream = new ParticleBlock { Rate = 10, Duration = 2, Delay = 0.5f, Lifetime = (0.5f, 1f), Time = ParticleTime.Speed };
        var block = new VfxBlock { Particles = [stream, new ParticleBlock { Burst = 1, Lifetime = 4f }] };
        double At(float speed) => VfxTiming.Of(block, speed).Seconds;
        var other = 0.001 + 1.0 / 60 + 4;
        Assert.Equal(other, At(1), 3);
        Assert.Equal(2.5 / 0.5 + 1, At(0.5f), 3);
        Assert.Equal(other, At(2), 3);
        Assert.Equal(2.5 * 16 + 1, At(0), 3);   // the clock stands still: the length is held to that of 1/16, so an effect that nobody stops has an end
        Assert.Equal(VfxTiming.Of(block with { Particles = [stream with { Time = null }] }).Seconds, VfxTiming.Of(block with { Particles = [stream with { Time = ParticleTime.Real }] }, 0.5f).Seconds);
        Assert.True(VfxTiming.Of(new VfxBlock { Particles = [stream with { Loop = true }] }, 0.5f).Loops);
    }

    [Fact]
    public void Time_reaches_the_builder_as_its_word_and_reads_back()
    {
        JsonObject Particle(ParticleTime? time) =>
            Compiler.VfxDefinition(new VfxBlock { Particles = [Spark with { Time = time }] })["particles"]![0]!.AsObject();
        Assert.Equal("speed", (string?)Particle(ParticleTime.Speed)["time"]);
        Assert.Equal("real", (string?)Particle(ParticleTime.Real)["time"]);
        Assert.False(Particle(null).ContainsKey("time"));
    }

    [Fact]
    public void Load_is_one_word_in_both_spellings_and_changes_nothing_else()
    {
        var block = new VfxBlock { Particles = [Spark] };
        Assert.False(Compiler.VfxDefinition(block).ContainsKey("load"));
        foreach (var (load, word) in new[] { (VfxLoad.Auto, "auto"), (VfxLoad.Start, "start"), (VfxLoad.Play, "play") })
        {
            var written = Compiler.VfxDefinition(block with { Load = load });
            Assert.Equal(word, (string?)written["load"]);
            Assert.Equal(load, BlockJson.Parse<VfxBlock>(written.ToJsonString()).Load);
            Assert.Equal(WithVfx(block).Vfx.Guid, WithVfx(block with { Load = load }).Vfx.Guid);
        }
        Assert.Null(BlockJson.Parse<VfxBlock>(Compiler.VfxDefinition(block).ToJsonString()).Load);
        var e = Assert.ThrowsAny<Exception>(() => BlockJson.Parse<VfxBlock>("{\"load\":\"later\",\"particles\":[{\"burst\":1}]}"));
        Assert.Contains("load", e.ToString());
    }

    [Fact]
    public void Particle_space_round_trips_and_is_absent_by_default()
    {
        var block = new VfxBlock { Particles = [Spark, Spark with { Space = ParticleSpace.World },
            Spark with { Space = ParticleSpace.Local, Model = GameModelRef.Prop("Prop_Lantern_01"), Speed = 0 }] };
        var particles = Compiler.VfxDefinition(block)["particles"]!.AsArray();
        Assert.False(particles[0]!.AsObject().ContainsKey("space"));
        Assert.Equal("world", (string?)particles[1]!["space"]);
        Assert.Equal("local", (string?)particles[2]!["space"]);
        var parsed = BlockJson.Parse<VfxBlock>(Compiler.VfxDefinition(block).ToJsonString());
        Assert.Equal(block.Particles, parsed.Particles);
        // PlayOn relays this id. A client with the 33.x definition must still resolve it.
        var legacy = block with { Particles = block.Particles!.Select(p => p with { Space = null }).ToArray() };
        Assert.Equal(WithVfx(legacy).Vfx.Guid, WithVfx(block).Vfx.Guid);
        Assert.Equal(VfxTiming.Of(legacy), VfxTiming.Of(block));
    }

    [Fact]
    public void Invalid_space_and_world_shader_on_a_local_sprite_name_the_layer()
    {
        foreach (var p in new[] { Spark with { Space = (ParticleSpace)99 },
                                  Spark with { Space = ParticleSpace.Local, Shader = "custom.spv" } })
        {
            var e = Assert.Throws<BlockError>(() => WithVfx(new VfxBlock { Particles = [Spark, p] }));
            Assert.Contains("particles[1].space", e.Message);
        }
    }

    [Fact]
    public void Nonfinite_shape_and_shader_values_name_the_field()
    {
        foreach (var p in new[] { Spark with { Shape = SpawnShape.Shell(float.NaN) },
                                Spark with { Shape = SpawnShape.Box(1, float.PositiveInfinity, 1) },
                                Spark with { Shader = new ParticleShader("s.spv", [float.NaN]) } })
        {
            var e = Assert.Throws<BlockError>(() => Compiler.Lower(new ModBlocks("vfx-abi2", 1), "bad", new VfxBlock { Particles = [p] }));
            Assert.Contains("particles[0]", e.Message);
        }
    }

    [Theory]
    [InlineData("{\"sphere\":1,\"box\":[1,1,1]}")]
    [InlineData("{\"sphere\":1,\"typo\":2}")]
    [InlineData("{\"line\":1,\"inner\":0.5}")]
    public void Shape_json_cannot_silently_drop_fields(string shape)
    {
        Assert.Throws<System.Text.Json.JsonException>(() => System.Text.Json.JsonSerializer.Deserialize<SpawnShape>(shape));
    }

    [Fact]
    public void Boot_only_reskins_release_once_even_if_onload_never_registered_them()
    {
        var id = "failed-boot-reskin-" + Guid.NewGuid();
        var released = new List<string>();
        Reskins.Unloaded(id, released.Add);
        Reskins.Unloaded(id, released.Add);
        Assert.Equal([id], released);
        Reskins.Registered(id);
        Reskins.Unloaded(id, released.Add);
        Assert.Equal([id, id], released);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void Data_pass_compiles_once_and_forgets_the_previous_lifetime(bool modOwner)
    {
        var dir = Path.Combine(Path.GetTempPath(), "kiln-blocks-data-" + Guid.NewGuid());
        Directory.CreateDirectory(Path.Combine(dir, "blocks"));
        try
        {
            var file = Path.Combine(dir, "blocks", "data.json");
            File.WriteAllText(file, """{"format":1,"materials":{"first":{"tint":"#ff0000"}}}""");
            var mod = new ModBlocks("data-pass-test", 51) { OwnedByMod = modOwner };
            BlockJson.Read(mod, dir);
            var early = mod.Pending["first"]();
            Assert.Equal(1, BlockJson.LoadMod(mod, dir));
            Assert.Same(early, mod.Handles["first"]);
            Assert.Equal(0, BlockJson.LoadMod(mod, dir));
            Assert.Same(early, mod.Handles["first"]);
            BlockJson.Unloaded(mod);
            Assert.False(mod.DataLoaded);
            Assert.False(mod.OwnedByMod);
            Assert.Equal(modOwner ? 0UL : 51UL, mod.Owner);
            Assert.Empty(mod.Handles);
            File.WriteAllText(file, """{"format":1,"materials":{"second":{"tint":"#0000ff"}}}""");
            Assert.Equal(1, BlockJson.LoadMod(mod, dir));
            Assert.False(mod.Handles.ContainsKey("first"));
            Assert.True(mod.Handles.ContainsKey("second"));
        }
        finally { Directory.Delete(dir, true); }
    }

    [Fact]
    public void Values_above_known_ranges_warn_and_compile()
    {
        var mod = new ModBlocks("vfx-warn", 1) { ManifestClients = "mod" };
        var big = new VfxBlock
        {
            Particles =
            [
                Spark with
                {
                    Burst = 100000, MaxCount = 5000, Duration = 100000, Delay = 100000,
                    Align = ParticleAlign.Velocity, Stretch = 200,
                    Flipbook = new Flipbook { Columns = 2048, Rows = 2 },
                },
                .. Enumerable.Repeat(Spark, 27),
            ],
            Light = new LightBlock { Lifetime = 100000, FadeIn = 100000, FadeOut = 100000, Flicker = 2 },
        };
        Compiler.Define(mod, "big", big);
        var mat = new MaterialBlock
        {
            Normal = new NormalMap("tex/n.png", 24),
            Reflectance = 2f,
            Emissive = new EmissiveBlock { Color = "#ffffff", Exposure = 2f },
            Translucent = 2f,
            Dissolve = new DissolveBlock { Width = 2f, NoiseBlend = 2f },
        };
        Compiler.Define(mod, "bigmat", mat);
        var warns = string.Join("\n", mod.Warnings);
        foreach (var needle in new[] { "particles", "burst", "maxCount", "stretch", "flipbook.columns", "light.flicker",
                     "normal.strength", "reflectance", "emissive.exposure", "translucent", "dissolve.width", "dissolve.noiseBlend" })
            Assert.Contains(needle, warns);
    }

    [Fact]
    public void A_tint_mask_reaches_the_builder_as_written_and_only_when_written()
    {
        static string Lowered(MaterialBlock m) => Compiler.Lower(new ModBlocks("vfx-tint", 1), "skin", m).Item2.Json.ToJsonString();
        Assert.Contains("\"tintMask\":\"textures/skin_mask.png\"", Lowered(new MaterialBlock { Albedo = "textures/skin.png", TintMask = "textures/skin_mask.png" }));
        Assert.DoesNotContain("tintMask", Lowered(new MaterialBlock { Albedo = "textures/skin.png" }));
        foreach (var kind in Enum.GetValues<MaterialKind>().Where(k => k != MaterialKind.Transparent))
            Assert.Contains("tintMask", Lowered(new MaterialBlock { Kind = kind, TintMask = "m.png" }));
    }

    [Fact]
    public void The_fields_of_hair_reach_the_builder_as_written_and_only_when_written()
    {
        static string Lowered(MaterialBlock m) => Compiler.Lower(new ModBlocks("vfx-hair", 1), "strand", m).Item2.Json.ToJsonString();
        var all = Lowered(new MaterialBlock
        {
            Kind = MaterialKind.Dithered, Gradient = true, Anisotropy = new() { Map = "d.png", Strength = 0.25f, Rotation = 90 }, Height = "h.png", VertexAlpha = true, FlipBackNormals = false,
        });
        foreach (var part in new[] { "\"gradient\":true", "\"anisotropy\":{\"map\":\"d.png\",\"strength\":0.25,\"rotation\":90}", "\"height\":\"h.png\"", "\"vertexAlpha\":true", "\"flipBackNormals\":false" })
            Assert.Contains(part, all);
        Assert.Contains("\"anisotropy\":\"d.png\"", Lowered(new MaterialBlock { Anisotropy = "d.png" }));
        Assert.Contains("\"anisotropy\":0.5", Lowered(new MaterialBlock { Anisotropy = 0.5f }));
        var plain = Lowered(new MaterialBlock { Albedo = "a.png" });
        foreach (var name in new[] { "gradient", "anisotropy", "height", "vertexAlpha", "flipBackNormals" }) Assert.DoesNotContain(name, plain);

        // what a data file says is what code says
        foreach (var (json, want) in new (string, AnisotropyBlock)[]
                 {
                     ("0.5", 0.5f), ("\"d.png\"", "d.png"), ("{\"map\":\"d.png\",\"strength\":0.25,\"rotation\":-45,\"comment\":\"x\"}", new() { Map = "d.png", Strength = 0.25f, Rotation = -45 }),
                 })
            Assert.Equal(want, BlockJson.Parse<MaterialBlock>($"{{\"anisotropy\":{json}}}").Anisotropy);
        foreach (var json in new[] { "true", "{\"angle\":1}", "[0.5]" })
            Assert.ThrowsAny<Exception>(() => BlockJson.Parse<MaterialBlock>($"{{\"anisotropy\":{json}}}"));
    }

    [Fact]
    public void Second_layer_and_detail_reach_the_builder_read_back_and_check_inputs()
    {
        static (BlockHandle Handle, string Json) Lower(MaterialBlock m)
        {
            var (h, low, _) = Compiler.Lower(new ModBlocks("vfx-layers", 1), "rich", m);
            return (h, low.Json.ToJsonString());
        }

        // Plain values without maps on layer 2, short-form vertex channel blend, short-form detail normal
        var shortMat = new MaterialBlock
        {
            Kind = MaterialKind.Metal,
            Tint = "#c8d0d8",
            SecondLayer = new MaterialLayerBlock { Blend = VertexChannel.R, Tint = "#3d5e2a", Roughness = 0.9f, Metallic = 0f },
            Detail = "textures/pores_n.png",
        };
        var (hShort, jsonShort) = Lower(shortMat);
        Assert.Contains("\"blend\":\"r\"", jsonShort);
        Assert.Contains("\"detail\":\"textures/pores_n.png\"", jsonShort);
        // Every set field is readable back on the handle's block
        var back = Assert.IsType<MaterialBlockHandle>(hShort).Block;
        Assert.Equal(VertexChannel.R, back.SecondLayer!.Blend!.VertexChannel);
        Assert.Equal("#3d5e2a", back.SecondLayer.Tint);
        Assert.Equal("textures/pores_n.png", back.Detail!.Normal!.Map);

        // Full object forms (blend map + uvScale + heightRange, layer 2 maps, detail normal + occlusion + uvScale + vertexChannel)
        var fullMat = new MaterialBlock
        {
            Kind = MaterialKind.Cutout,
            Albedo = "textures/base.png",
            Height = "textures/h0.png",
            Replaces = "39745562-5d58-4749-bc64-582e5630324a",
            SecondLayer = new MaterialLayerBlock
            {
                Blend = new MaterialBlendBlock { Map = "textures/mask.png", UvScale = (2f, 3f), HeightRange = 0.35f },
                Albedo = "textures/moss.png",
                Normal = new NormalMap("textures/moss_n.png", 0.6f, true),
                Params = "textures/moss_p.png",
                Reflectance = MaterialReflectance.FromParams,
                Height = "textures/h1.png",
                TintMask = "textures/moss_tm.png",
                Emissive = new EmissiveBlock { Color = "#40ff80", Strength = 3f, Exposure = 0.5f },
                UvScale = 4f,
            },
            Detail = new MaterialDetailBlock
            {
                Normal = new NormalMap("textures/weave_n.png", 0.8f),
                Occlusion = "textures/weave_ao.png",
                UvScale = (8f, 12f),
                VertexChannel = VertexChannel.G,
            },
        };
        var (hFull, jsonFull) = Lower(fullMat);
        Assert.Contains("\"heightRange\":0.35", jsonFull);
        Assert.Contains("\"uvScale\":[2,3]", jsonFull);
        Assert.Contains("\"occlusion\":\"textures/weave_ao.png\"", jsonFull);
        Assert.Contains("\"vertexChannel\":\"g\"", jsonFull);
        var fullBack = Assert.IsType<MaterialBlockHandle>(hFull).Block;
        Assert.Equal(0.35f, fullBack.SecondLayer!.Blend!.HeightRange);
        Assert.Equal(VertexChannel.G, fullBack.Detail!.VertexChannel);

        // Unset on a plain material: omitted from serialized JSON
        var (_, jsonPlain) = Lower(new MaterialBlock { Albedo = "textures/base.png" });
        Assert.DoesNotContain("secondLayer", jsonPlain);
        Assert.DoesNotContain("detail", jsonPlain);

        // JSON round-trip through BlockJson.Parse
        var parsed = BlockJson.Parse<MaterialBlock>("""
            {
              "albedo": "textures/base.png",
              "secondLayer": { "blend": { "map": "textures/mask.png", "uvScale": 2, "heightRange": 0.25, "comment": "ok" }, "tint": "#224411", "comment": "l2" },
              "detail": { "normal": { "map": "textures/det_n.png", "strength": 0.5 }, "occlusion": "textures/det_ao.png", "uvScale": [6, 8], "vertexChannel": "b", "comment": "d" }
            }
            """);
        Assert.Equal("textures/mask.png", parsed.SecondLayer!.Blend!.Map);
        Assert.Equal(new MaterialUvScale(2, 2), parsed.SecondLayer.Blend.UvScale);
        Assert.Equal(0.25f, parsed.SecondLayer.Blend.HeightRange);
        Assert.Equal("textures/det_n.png", parsed.Detail!.Normal!.Map);
        Assert.Equal(0.5f, parsed.Detail.Normal.Strength);
        Assert.Equal("textures/det_ao.png", parsed.Detail.Occlusion);
        Assert.Equal(new MaterialUvScale(6, 8), parsed.Detail.UvScale);
        Assert.Equal(VertexChannel.B, parsed.Detail.VertexChannel);
        Assert.Equal(VertexChannel.A, BlockJson.Parse<MaterialBlock>("""{"secondLayer":{"blend":"a"}}""").SecondLayer!.Blend!.VertexChannel);
        Assert.Equal("textures/m.png", BlockJson.Parse<MaterialBlock>("""{"secondLayer":{"blend":"textures/m.png"}}""").SecondLayer!.Blend!.Map);
        Assert.Equal("textures/d.png", BlockJson.Parse<MaterialBlock>("""{"detail":"textures/d.png"}""").Detail!.Normal!.Map);

        // Refused mistakes
        foreach (var (field, bad) in new (string, MaterialBlock)[]
                 {
                     ("secondLayer.blend", new MaterialBlock { SecondLayer = new MaterialLayerBlock { Tint = "#ffffff" } }),
                     ("secondLayer.blend", new MaterialBlock { SecondLayer = new MaterialLayerBlock { Blend = new MaterialBlendBlock { Map = "a.png", VertexChannel = VertexChannel.R } } }),
                     ("secondLayer.blend", new MaterialBlock { SecondLayer = new MaterialLayerBlock { Blend = new MaterialBlendBlock() } }),
                     ("secondLayer.blend", new MaterialBlock { SecondLayer = new MaterialLayerBlock { Blend = "R" } }),
                     ("secondLayer.blend.uvScale", new MaterialBlock { SecondLayer = new MaterialLayerBlock { Blend = new MaterialBlendBlock { VertexChannel = VertexChannel.R, UvScale = 2 } } }),
                     ("secondLayer.blend.heightRange", new MaterialBlock { SecondLayer = new MaterialLayerBlock { Blend = new MaterialBlendBlock { VertexChannel = VertexChannel.R, HeightRange = 0f } } }),
                     ("detail", new MaterialBlock { Detail = new MaterialDetailBlock() }),
                     ("secondLayer", new MaterialBlock { Kind = MaterialKind.Transparent, Shader = "a.spv", SecondLayer = new MaterialLayerBlock { Blend = VertexChannel.R } }),
                     ("detail", new MaterialBlock { Kind = MaterialKind.Transparent, Shader = "a.spv", Detail = "a.png" }),
                     ("secondLayer", new MaterialBlock { Edits = "39745562-5d58-4749-bc64-582e5630324a", Subsurface = true, SecondLayer = new MaterialLayerBlock { Blend = VertexChannel.R } }),
                     ("detail", new MaterialBlock { Edits = "39745562-5d58-4749-bc64-582e5630324a", Subsurface = true, Detail = "a.png" }),
                 })
        {
            var err = Assert.Throws<BlockError>(() => Compiler.Lower(new ModBlocks("vfx-layers", 1), "bad", bad));
            Assert.Contains(field, err.Message);
        }
    }

    [Fact]
    public void Material_pictures_read_back_and_refuse_what_the_builder_refuses()
    {
        var made = new MaterialBlock { Shader = "fx/rust.spv", Pictures = ["textures/rust.png", new("textures/noise.png", Color: false)] };
        var (handle, low, _) = Compiler.Lower(new ModBlocks("vfx-pictures", 1), "rust", made);
        Assert.Contains("\"pictures\":[\"textures/rust.png\",{\"map\":\"textures/noise.png\",\"color\":false}]", low.Json.ToJsonString());
        Assert.Equal(made.Pictures, Assert.IsType<MaterialBlockHandle>(handle).Block.Pictures);
        Assert.DoesNotContain("pictures", Compiler.Lower(new ModBlocks("vfx-pictures", 1), "plain", new MaterialBlock { Shader = "fx/rust.spv" }).Item2.Json.ToJsonString());

        var parsed = BlockJson.Parse<MaterialBlock>("""{ "shader": "a.spv", "pictures": ["a.png", { "map": "b.png", "comment": "x" }, { "map": 3, "map": "c.png", "color": true }] }""");
        Assert.Equal([new("a.png"), new("b.png"), new("c.png", true)], parsed.Pictures!);
        foreach (var wrong in new[] { "\"a.png\"", "[3]", "[{}]", "[{\"map\":\"a.png\",\"color\":1}]", "[{\"map\":\"a.png\",\"color\":null}]", "[{\"map\":\"a.png\",\"colour\":true}]" })
            Assert.ThrowsAny<Exception>(() => BlockJson.Parse<MaterialBlock>($"{{\"shader\":\"a.spv\",\"pictures\":{wrong}}}"));

        foreach (var (field, bad) in new (string, MaterialBlock)[]
                 {
                     ("pictures", made with { Shader = null }),
                     ("pictures", made with { Shader = null, Pictures = [] }),
                     ("pictures", made with { Pictures = ["a.png", "a.png", "a.png", "a.png", "a.png"] }),
                     ("pictures", made with { SecondLayer = new MaterialLayerBlock { Blend = VertexChannel.R } }),
                     ("pictures", made with { Kind = MaterialKind.Transparent }),
                     ("pictures", new MaterialBlock { Edits = "39745562-5d58-4749-bc64-582e5630324a", Subsurface = true, Pictures = ["a.png"] }),
                     ("pictures[1]", made with { Pictures = ["a.png", "a.jpg"] }),
                     ("pictures[0]", made with { Pictures = ["../a.png"] }),
                     ("pictures[0]", made with { Pictures = [null!] }),
                 })
            Assert.Equal(field, Assert.Throws<BlockError>(() => Compiler.Lower(new ModBlocks("vfx-pictures", 1), "bad", bad)).Field);
    }

    private static string? VfxError(VfxBlock block) =>
        Record.Exception(() => Compiler.Define(new ModBlocks("vfx-limit", 1) { ManifestClients = "mod" }, "big", block))?.Message;

    [Fact]
    public void An_effect_the_game_has_no_room_for_is_refused()
    {
        List<ParticleBlock> most = [.. Enumerable.Repeat(Spark, 32)];
        Assert.Null(VfxError(new VfxBlock { Particles = most }));
        Assert.Contains("65 particle entries", VfxError(new VfxBlock { Particles = most, Light = new LightBlock() }));
        Assert.Null(VfxError(new VfxBlock { Particles = [Spark with { MaxCount = 798914 }] }));
        Assert.Contains("798915 is outside 1..798914", VfxError(new VfxBlock { Particles = [Spark with { MaxCount = 798915 }] }));
        Assert.Contains("takes 73 MiB", VfxError(new VfxBlock { Particles = [Spark with { MaxCount = 500000 }, Spark with { MaxCount = 500000 }] }));
    }

    [Fact]
    public void Decal_rotation_min_above_max_is_refused()
    {
        var err = VfxError(new VfxBlock { Decals = [new DecalBlock { Texture = "decals/mark.png", Rotation = new VfxRange(180f, 90f) }] });
        Assert.NotNull(err);
        Assert.Contains("min is above max", err);
    }
}
