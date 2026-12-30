// SPDX-License-Identifier: MIT
// Cross-mod custom animation states ("mod-id:name") in Kiln.Blocks/Npc: one helper on AnimState matching animcook's
// graphgen.resolve_state_name, deriving BlockIds.Derive("mod-id", "state", "name") across AnimationBlock, layers,
// then chains, attacks, creature lowering and NPC motion bindings.
using System.Text.Json;
using System.Text.Json.Nodes;
using Xunit;

namespace Kiln.BlockTests;

public sealed class CrossModAnimStateTests : IDisposable
{
    private readonly NpcFixtureScope _npc = new();
    private readonly string _root = Path.Combine(Path.GetTempPath(), "kiln-cross-mod-state-" + Guid.NewGuid().ToString("N"));
    private readonly IModsBackend _savedMods = ModsBackend.Current;

    public CrossModAnimStateTests()
    {
        NpcServerSide.OnTickThread = () => false;
        NpcServerSide.IsClient = () => true;
        NpcServerSide.ServerRunning = () => false;
        Directory.CreateDirectory(Path.Combine(_root, "blocks"));
        Directory.CreateDirectory(Path.Combine(_root, "models"));
        Directory.CreateDirectory(Path.Combine(_root, "assets", "cooked"));
        File.WriteAllBytes(Path.Combine(_root, "models", "pack.glb"), []);
    }

    public void Dispose()
    {
        ModsBackend.Current = _savedMods;
        _npc.Dispose();
        Directory.Delete(_root, true);
    }

    [Fact]
    public void Qualified_state_derives_the_same_guid_and_hash_as_the_owning_mod()
    {
        var baseState = new AnimState("turn_left");
        var extState = new AnimState("base-mod:turn_left");
        var selfState = new AnimState("ext-mod:own_state");
        var ownState = new AnimState("own_state");

        Assert.Equal(BlockIds.Derive("base-mod", "state", "turn_left"), extState.Guid("ext-mod"));
        Assert.Equal(baseState.Guid("base-mod"), extState.Guid("ext-mod"));
        Assert.Equal(baseState.Hash("base-mod"), extState.Hash("ext-mod"));

        Assert.Equal(ownState.Guid("ext-mod"), selfState.Guid("ext-mod"));
        Assert.Equal(ownState.Hash("ext-mod"), selfState.Hash("ext-mod"));

        // Engine and game states stay unchanged
        Assert.Equal(AnimState.Idle.Hash("ext-mod"), new AnimState("Idle").Hash("base-mod"));
        var rawGuid = Guid.Parse("11111111-2222-3333-4444-555555555555");
        Assert.Equal(rawGuid, AnimState.Game(rawGuid).Guid("ext-mod"));
        Assert.Equal(0x12345678u, new AnimState("0x12345678").Hash("ext-mod"));
        Assert.Null(new AnimState("0x12345678").Guid("ext-mod"));
    }

    [Theory]
    [InlineData("a:")]
    [InlineData(":b")]
    [InlineData(":")]
    [InlineData(" a:b")]
    [InlineData("a:b ")]
    public void Malformed_qualified_state_names_fail_like_float_inputs(string bad)
    {
        var ex = Assert.Throws<ArgumentException>(() => new AnimState(bad));
        Assert.Contains("write \"name\" or \"mod-id:name\"", ex.Message);

        var jex = Assert.Throws<JsonException>(() => BlockJson.Parse<AnimationBlock>($$"""
            { "clips": "models/pack.glb", "idle": "Idle", "states": { "{{bad}}": "Left" } }
            """));
        Assert.Contains("write \"name\" or \"mod-id:name\"", jex.Message);
    }

    [Fact]
    public void Animation_and_creature_blocks_accept_qualified_states_in_states_then_layers_gaits_feet_off_and_attacks()
    {
        const string json = """
            {
              "format": 1,
              "animations": {
                "pack-moves": {
                  "clips": "models/pack.glb",
                  "idle": "Idle",
                  "walk": "Walk",
                  "run": "Run",
                  "states": {
                    "base-mod:turn_left": "Left",
                    "base-mod:turn_right": "Right",
                    "base-mod:kick": { "clip": "Kick", "then": "base-mod:stand" },
                    "base-mod:stand": "Stand",
                    "base-mod:charge": { "clip": "Charge", "timed": true },
                    "own_state": "Own"
                  },
                  "gaits": [
                    { "state": "Walk", "enterAt": 1.0, "leaveBelow": 0.5 },
                    { "state": "base-mod:turn_left", "enterAt": 3.0, "leaveBelow": 2.5 }
                  ],
                  "layers": [
                    {
                      "name": "upper",
                      "mode": "override",
                      "bones": ["spine"],
                      "states": {
                        "base-mod:turn_left": "Left",
                        "base-mod:kick": "Kick",
                        "idle": "Idle"
                      }
                    }
                  ],
                  "feet": {
                    "mode": "planned",
                    "legs": [["hip", "knee", "foot"]],
                    "off": ["base-mod:kick", "base-mod:stand", "fall"],
                    "plans": {
                      "foot": {
                        "hinges": { "knee": { "minDegrees": -45, "maxDegrees": 45 } }
                      }
                    }
                  }
                }
              },
              "bodies": {
                "pack-body": { "model": "models/pack.glb", "size": { "radius": 0.6, "height": 2.0 } }
              },
              "creatures": {
                "pack-creature": {
                  "name": "Pack Creature",
                  "body": "pack-body",
                  "animation": "pack-moves",
                  "ai": { "like": "vukah" },
                  "behaviour": {
                    "attacks": [
                      { "name": "kick", "plays": "base-mod:kick", "range": 2.5, "hitAt": 0.3, "length": 1.0, "onHit": [{ "damage": { "blunt": 5 } }] }
                    ]
                  }
                }
              }
            }
            """;

        var skeleton = BlockIds.Derive("ext-mod", "skeleton", "pack");
        var kickGuid = BlockIds.Derive("base-mod", "state", "kick");
        var kickHash = BlockIds.Fnv(kickGuid);
        var turnLeftGuid = BlockIds.Derive("base-mod", "state", "turn_left");
        var turnRightGuid = BlockIds.Derive("base-mod", "state", "turn_right");
        var standGuid = BlockIds.Derive("base-mod", "state", "stand");
        var standHash = BlockIds.Fnv(standGuid);
        var chargeGuid = BlockIds.Derive("base-mod", "state", "charge");
        var ownGuid = BlockIds.Derive("ext-mod", "state", "own_state");

        File.WriteAllText(Path.Combine(_root, "assets", "cooked", "pack-moves.graph.json"), JsonSerializer.Serialize(new
        {
            format = 1,
            guid = BlockIds.Derive("ext-mod", "graph", "pack-moves").ToString(),
            skeleton = skeleton.ToString(),
            states = new Dictionary<string, object?>
            {
                ["Idle"] = new { id = $"0x{AnimState.Idle.Hash("ext-mod"):x8}", guid = AnimState.Idle.Guid("ext-mod")!.Value.ToString(), engine = "Idle" },
                ["Walk"] = new { id = $"0x{AnimState.Walk.Hash("ext-mod"):x8}", guid = AnimState.Walk.Guid("ext-mod")!.Value.ToString(), engine = "Walk" },
                ["Run"] = new { id = $"0x{AnimState.Run.Hash("ext-mod"):x8}", guid = (string?)null, engine = "Run" },
                ["IdleCombat"] = new { id = $"0x{AnimState.IdleCombat.Hash("ext-mod"):x8}", guid = AnimState.IdleCombat.Guid("ext-mod")!.Value.ToString(), engine = "IdleCombat" },
                ["Fall"] = new { id = $"0x{AnimState.Fall.Hash("ext-mod"):x8}", guid = AnimState.Fall.Guid("ext-mod")!.Value.ToString(), engine = "Fall" },
                ["Stagger"] = new { id = $"0x{BlockIds.Fnv(BlockIds.Derive("ext-mod", "state", "Stagger")):x8}", guid = BlockIds.Derive("ext-mod", "state", "Stagger").ToString(), engine = (string?)null },
                ["Stun"] = new { id = $"0x{AnimState.Stun.Hash("ext-mod"):x8}", guid = AnimState.Stun.Guid("ext-mod")!.Value.ToString(), engine = "Stun" },
                ["Dead"] = new { id = $"0x{AnimState.Dead.Hash("ext-mod"):x8}", guid = AnimState.Dead.Guid("ext-mod")!.Value.ToString(), engine = "Dead" },
                ["base-mod:turn_left"] = new { id = $"0x{BlockIds.Fnv(turnLeftGuid):x8}", guid = turnLeftGuid.ToString(), engine = (string?)null },
                ["base-mod:turn_right"] = new { id = $"0x{BlockIds.Fnv(turnRightGuid):x8}", guid = turnRightGuid.ToString(), engine = (string?)null },
                ["base-mod:kick"] = new { id = $"0x{kickHash:x8}", guid = kickGuid.ToString(), engine = (string?)null },
                ["base-mod:stand"] = new { id = $"0x{standHash:x8}", guid = standGuid.ToString(), engine = (string?)null },
                ["base-mod:charge"] = new { id = $"0x{BlockIds.Fnv(chargeGuid):x8}", guid = chargeGuid.ToString(), engine = (string?)null },
                ["own_state"] = new { id = $"0x{BlockIds.Fnv(ownGuid):x8}", guid = ownGuid.ToString(), engine = (string?)null },
            },
            slots = new Dictionary<string, int>(),
            feet = new { solver = "0x12345678", count = 1 },
            jointCount = 4,
            joints = new[] { "root", "hip", "knee", "foot" },
            jointRest = new[]
            {
                new[] { new[] { 0.0, 0.0, 0.0 }, new[] { 0.0, 0.0, 0.0, 1.0 } },
                new[] { new[] { 0.0, 1.0, 0.0 }, new[] { 0.0, 0.0, 0.0, 1.0 } },
                new[] { new[] { 0.0, 0.5, 0.1 }, new[] { 0.0, 0.0, 0.0, 1.0 } },
                new[] { new[] { 0.0, 0.0, 0.0 }, new[] { 0.0, 0.0, 0.0, 1.0 } },
            },
        }));
        File.WriteAllText(Path.Combine(_root, "assets", "cooked", "models_pack.model.json"), JsonSerializer.Serialize(new
        {
            format = 1,
            guid = BlockIds.Derive("ext-mod", "model", "models/pack").ToString(),
            skeleton = skeleton.ToString(),
        }));

        var doc = JsonNode.Parse(json)!;
        var mod = new ModBlocks("ext-mod", 7) { ManifestClients = "mod", BootDirectory = _root };
        var animBlock = BlockJson.Parse<AnimationBlock>(doc["animations"]!["pack-moves"]!.ToJsonString());
        mod.Handles["pack-moves"] = Compiler.Lower(mod, "pack-moves", animBlock).Handle;
        mod.Handles["pack-body"] = Compiler.Lower(mod, "pack-body", BlockJson.Parse<BodyBlock>(doc["bodies"]!["pack-body"]!.ToJsonString())).Handle;
        var (handle, low, _) = Compiler.Lower(mod, "pack-creature", BlockJson.Parse<CreatureBlock>(doc["creatures"]!["pack-creature"]!.ToJsonString()));

        var creature = Assert.IsType<CreatureHandle>(handle);
        Assert.Contains(kickGuid.ToString(), low.Json.ToJsonString());
        // CreatureHandle.States lists every state of base-mod under its written name with base-mod's hash
        Assert.Equal(kickHash, creature.States["base-mod:kick"]);
        Assert.Equal(standHash, creature.States["base-mod:stand"]);
        Assert.Equal(BlockIds.Fnv(turnLeftGuid), creature.States["base-mod:turn_left"]);
        Assert.Equal(BlockIds.Fnv(turnRightGuid), creature.States["base-mod:turn_right"]);
        Assert.Equal(BlockIds.Fnv(chargeGuid), creature.States["base-mod:charge"]);
        Assert.Equal(BlockIds.Fnv(ownGuid), creature.States["own_state"]);

        // Both planned feet (LegPlans.Prepare) and game feet with foot lead (FootLeadRuntime.Prepare) resolve qualified feet.off
        var graph = new NpcCompiler.Graph("pack-moves", BlockIds.Derive("ext-mod", "graph", "pack-moves"), skeleton,
            new()
            {
                ["Idle"] = (AnimState.Idle.Hash("ext-mod"), AnimState.Idle.Guid("ext-mod"), "Idle"),
                ["Fall"] = (AnimState.Fall.Hash("ext-mod"), AnimState.Fall.Guid("ext-mod"), "Fall"),
                ["base-mod:kick"] = (kickHash, kickGuid, null),
                ["base-mod:stand"] = (standHash, standGuid, null),
            },
            new(), false, JointCount: 4, Feet: (0x12345678u, 1),
            Joints: ["root", "hip", "knee", "foot"],
            JointRest:
            [
                (new(0, 0, 0), System.Numerics.Quaternion.Identity),
                (new(0, 1, 0), System.Numerics.Quaternion.Identity),
                (new(0, 0.5f, 0.1f), System.Numerics.Quaternion.Identity),
                (new(0, 0, 0), System.Numerics.Quaternion.Identity),
            ]);
        var ctx = new BlockContext(mod, "creature pack-creature");
        var planned = LegPlans.Prepare(ctx, animBlock.Feet!, graph, "ext-mod");
        Assert.Equal([kickHash, standHash, AnimState.Fall.Hash("ext-mod")], planned.Off);

        var leadFeet = new FeetBlock { Legs = [["hip", "knee", "foot"]], Off = ["base-mod:kick", "base-mod:stand", "fall"], LeadSeconds = 0.1 };
        var lead = FootLeadRuntime.Prepare(ctx, leadFeet, graph);
        Assert.NotNull(lead);
        Assert.Equal([kickHash, standHash, AnimState.Fall.Hash("ext-mod")], lead!.Off);
        Assert.Empty(ctx.Warnings);

        // FlightRoles with qualified states also resolves to base-mod's state ids under the written names
        var flightSeq = (string role) => BlockIds.Derive("ext-mod", "flight-sequence", $"pack-moves.{role}").ToString();
        var flightGraph = graph with
        {
            FlightRoles = new JsonObject
            {
                ["grounded"] = new JsonObject { ["state"] = "Idle", ["id"] = $"0x{AnimState.Idle.Hash("ext-mod"):x8}", ["guid"] = AnimState.Idle.Guid("ext-mod")!.Value.ToString() },
                ["takeoff"] = new JsonObject { ["state"] = "base-mod:kick", ["id"] = $"0x{kickHash:x8}", ["guid"] = kickGuid.ToString(), ["sequence"] = flightSeq("takeoff") },
                ["hover"] = new JsonObject { ["state"] = "base-mod:stand", ["id"] = $"0x{standHash:x8}", ["guid"] = standGuid.ToString(), ["sequence"] = flightSeq("hover") },
                ["forward"] = new JsonObject { ["state"] = "base-mod:turn_left", ["id"] = $"0x{BlockIds.Fnv(turnLeftGuid):x8}", ["guid"] = turnLeftGuid.ToString(), ["sequence"] = flightSeq("forward") },
                ["touchdown"] = new JsonObject { ["state"] = "base-mod:turn_right", ["id"] = $"0x{BlockIds.Fnv(turnRightGuid):x8}", ["guid"] = turnRightGuid.ToString(), ["sequence"] = flightSeq("touchdown") },
            },
            States = new(graph.States, StringComparer.Ordinal)
            {
                ["base-mod:turn_left"] = (BlockIds.Fnv(turnLeftGuid), turnLeftGuid, null),
                ["base-mod:turn_right"] = (BlockIds.Fnv(turnRightGuid), turnRightGuid, null),
            },
        };
        var flight = NpcFlightRoles.Read(ctx, new FlightRolesBlock
        {
            Grounded = "Idle", Takeoff = "base-mod:kick", Hover = "base-mod:stand",
            Forward = "base-mod:turn_left", Touchdown = "base-mod:turn_right",
        }, flightGraph, "ext-mod");
        Assert.NotNull(flight);
        Assert.Equal(kickHash, flight!.States.Takeoff);
        Assert.Equal(standHash, flight.States.Hover);
        Assert.Equal(BlockIds.Fnv(turnLeftGuid), flight.States.Forward);
        Assert.Equal(BlockIds.Fnv(turnRightGuid), flight.States.Touchdown);
    }

    [Fact]
    public void Qualified_state_in_motion_bindings_resolves_to_owning_mod_guid()
    {
        var skeleton = BlockIds.Derive("ext-mod", "skeleton", "pack");
        var bindings = Enum.GetValues<NpcMotionRole>().SelectMany(role => Enumerable.Range(0, NpcBodyRig.Variants(role)).Select(v =>
            new NpcMotionBinding(role, v, new AnimState($"base-mod:{role}-{v}"), role == NpcMotionRole.Interaction ? NpcBodyRig.FisherInteraction : null))).ToArray();
        var motions = new NpcMotionsBlock { Bindings = bindings };
        var animation = new AnimationBlock
        {
            Clips = "models/pack.glb",
            Idle = "Idle",
            States = bindings.ToDictionary(b => b.State, b => new Clip("Pose") { Loop = b.Role is NpcMotionRole.Sit or NpcMotionRole.Sleep && b.Variant == 1 }),
        };
        var graph = new NpcCompiler.Graph("moves.body", Guid.NewGuid(), skeleton,
            bindings.Select(b => b.State).Append(AnimState.Idle).Append(AnimState.Run).ToDictionary(s => s.Name,
                s => (s.Hash("ext-mod"), s.Guid("ext-mod"), s.EngineName)),
            new() { ["Root"] = 0, ["Head"] = 1 }, false);

        var rows = NpcBodyRig.Bindings(new BlockContext(new ModBlocks("ext-mod", 1), "npc pack"), motions, "ext-mod", animation, graph, (_, _) => 1.0);
        var sit0 = rows.Single(r => (string?)r!["role"] == "sit" && (int)r!["variant"]! == 0)!;
        Assert.Equal(BlockIds.Derive("base-mod", "state", "Sit-0").ToString(), (string?)sit0["state"]);
    }

    [Theory]
    [InlineData(false, false, false)]  // absent dependency -> refused
    [InlineData(true, true, false)]    // optional dependency -> refused
    [InlineData(true, false, true)]    // required dependency -> allowed
    public void Qualified_state_enforces_required_manifest_dependency_when_mods_backend_is_active(bool declared, bool optional, bool allowed)
    {
        var deps = declared ? new[] { new ModDependency("base-mod", ">=1.0.0", optional) } : Array.Empty<ModDependency>();
        ModsBackend.Current = new StubModsBackend([new ModEntry("ext-mod", "Ext Mod", "1.0.0", _root, ModSide.Both, ModState.Loaded, null, deps, 0, null)]);

        var anim = new AnimationBlock
        {
            Clips = "models/pack.glb",
            Idle = "Idle",
            States = new Dictionary<AnimState, Clip> { ["base-mod:turn_left"] = "Left", ["ext-mod:own"] = "Own" },
            Feet = new FeetBlock { Legs = [["hip", "knee", "foot"]], Off = ["base-mod:turn_left"] },
        };
        var mod = new ModBlocks("ext-mod", 7) { ManifestClients = "mod", BootDirectory = _root };
        if (allowed)
        {
            var (handle, _, _) = Compiler.Lower(mod, "pack-moves", anim);
            Assert.NotNull(handle);
        }
        else
        {
            var ex = Assert.Throws<BlockError>(() => Compiler.Lower(mod, "pack-moves", anim));
            Assert.Contains("base-mod", ex.Problem);
            Assert.Contains("required dependency", ex.Problem);

            var feetOnly = new AnimationBlock
            {
                Clips = "models/pack.glb",
                Idle = "Idle",
                Feet = new FeetBlock { Legs = [["hip", "knee", "foot"]], Off = ["base-mod:turn_left"] },
            };
            var fex = Assert.Throws<BlockError>(() => Compiler.Lower(mod, "pack-feet", feetOnly));
            Assert.Contains("base-mod", fex.Problem);
            Assert.Contains("required dependency", fex.Problem);
        }

        // Bad spelling in feet.off fails cleanly with BlockError
        var badFeet = new AnimationBlock
        {
            Clips = "models/pack.glb",
            Idle = "Idle",
            Feet = new FeetBlock { Legs = [["hip", "knee", "foot"]], Off = ["base-mod:"] },
        };
        var badEx = Assert.Throws<BlockError>(() => Compiler.Lower(mod, "bad-feet", badFeet));
        Assert.Contains("write \"name\" or \"mod-id:name\"", badEx.Problem);
    }

    [Fact]
    public void Duplicate_self_qualified_state_id_is_refused_and_speed_gaits_find_qualified_turns()
    {
        var anim = new AnimationBlock
        {
            Clips = "models/pack.glb",
            Idle = "Idle",
            States = new Dictionary<AnimState, Clip> { ["kick"] = "Kick", ["ext-mod:kick"] = "Kick2" },
        };
        var mod = new ModBlocks("ext-mod", 8) { ManifestClients = "mod", BootDirectory = _root };
        var ex = Assert.Throws<BlockError>(() => Compiler.Lower(mod, "dup-moves", anim));
        Assert.Contains("same state id", ex.Problem);

        var states = new Dictionary<string, uint>
        {
            ["Idle"] = 1,
            ["Walk"] = 2,
            ["base-mod:turn_left"] = 21,
            ["base-mod:turn_right"] = 22,
        };
        var profile = SpeedGaits.Resolve(new BlockContext(mod, "creature pack"),
            [new AnimationGaitBlock("Walk", 1.0, 0.75)], states);
        Assert.NotNull(profile);
        Assert.Equal(21U, profile!.TurnLeft);
        Assert.Equal(22U, profile.TurnRight);
    }

    private sealed class StubModsBackend(IReadOnlyList<ModEntry> all) : IModsBackend
    {
        public IReadOnlyList<ModEntry> All => all;
        public ModSide Side => ModSide.Server;
        public ModEntry? Get(string id) => all.FirstOrDefault(m => m.Id == id);
        public ModStats Stats(string id) => default;
        public bool Send(ModContext? sender, string targetId, string method, object? payload) => false;
        public Task<ModOperationResult> Request(ModOperation op, string arg) => throw new NotSupportedException();
        public void Request(ModOperation op, string arg, Action<ModOperationResult> done, ModContext? caller) => throw new NotSupportedException();
    }
}
