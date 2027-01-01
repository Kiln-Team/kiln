// SPDX-License-Identifier: MIT
// The blocks boneSets and boneClips (0.2.0-dev.33.34): bones of a mod's own on the player's skeleton,
// and clips for them and for the player's. They go into the catalogue CharacterBones reads (Kiln.Visuals/Bones); the models
// and the clips themselves are cooked, and every player's game draws them. docs/kiln/modding/character-bones.md.
using System.Runtime.CompilerServices;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.Json.Serialization;

namespace Kiln;

/// <summary>Bones of a mod's own on the player's skeleton, read from one glTF file made from <c>kiln skeleton player</c>: all
/// 102 of the player's bones, and the mod's own hanging below any of them. A worn model names the set it is weighted to with
/// <see cref="WornLook.Bones"/>; a <see cref="BoneClipBlock"/> moves its bones, and <see cref="CharacterBones"/> turns them by
/// code. Its full name is <c>mod:block</c>, its bones are <c>mod:block/bone</c>. Needs <c>clients: mod</c>.
/// Since 0.2.0-dev.33.34, not yet seen in a real game.</summary>
[BlockClients(ClientsLevel.Mod)]
public sealed record BoneSetBlock : IBlock
{
    /// <summary>The set's name as players read it. Null: the block's name.</summary>
    public string? Name { get; init; }

    /// <summary>The glTF or GLB file in the mod's folder whose armature has the player's bones and the mod's. Required.</summary>
    public required string Model { get; init; }

    /// <summary>Lines of own bones the game swings by itself (tail, cloth tassel, braid). A swinging bone plays no clip and
    /// takes no turn.</summary>
    public IReadOnlyList<ModelChainBlock> Swing { get; init; } = [];

    /// <summary>Strands of own bones driven by Kiln's own hair and strand solver (2 to 153 bones per strand, no limit of 8).
    /// Cannot be set together with <see cref="Swing"/>. Not yet seen in a real game.</summary>
    public IReadOnlyList<StrandBlock> Strands { get; init; } = [];

    /// <summary>Whether its bones follow the body's proportions: a longer or thicker bone of the player's moves and thickens the own bones on
    /// it, so that no seam opens. <see cref="Bones"/> can say otherwise for single ones. Cannot be used with <see cref="Swing"/>. Since
    /// 0.2.0-dev.33.46 (mod API 0.2.86). Not yet seen in a real game.</summary>
    public bool FollowProportions { get; init; }

    /// <summary>Whether a character's look may move, turn and size its bones, each character's by itself: what a slider needs.
    /// <see cref="Bones"/> can say otherwise for single ones. Cannot be used with <see cref="Swing"/>. Since 0.2.0-dev.33.46 (mod API 0.2.86).
    /// Not yet seen in a real game.</summary>
    public bool Adjustable { get; init; }

    /// <summary>What single bones do differently from <see cref="FollowProportions"/> and <see cref="Adjustable"/>, by the bone's name. Since
    /// 0.2.0-dev.33.46 (mod API 0.2.86). Not yet seen in a real game.</summary>
    public IReadOnlyDictionary<string, BoneRules> Bones { get; init; } = new Dictionary<string, BoneRules>();

    /// <summary>Springs on its bones, one a bone. Cannot be used with <see cref="Swing"/>, and not on a bone of <see cref="Strands"/>. Since
    /// 0.2.0-dev.33.46 (mod API 0.2.86). Not yet seen in a real game.</summary>
    public IReadOnlyList<SpringBlock> Springs { get; init; } = [];

    /// <summary>For bones that belong to another mod's, as an add-on's do: the full name of a bone set, <c>"&lt;mod id&gt;:&lt;set&gt;"</c>. What its mod
    /// says with <see cref="CharacterBones.SetSpringTuning"/> and <see cref="CharacterBones.SetSpringStrength"/> then counts for this set's
    /// <see cref="Springs"/> too, for the whole set and for each bone of the same name, as soon as it is said. While that set isn't there these
    /// springs are as they were made, and nothing is wrong. Both keep their own bones and springs. A set can only follow one that follows none. Null:
    /// it follows none. Since 1.0.5, not yet seen in a real game.</summary>
    public string? FollowSprings { get; init; }

    /// <summary>Optional glTF or GLB file in the mod's folder holding the resting pose of the set's own bones (no mesh needed; only for
    /// sets with <see cref="Strands"/>, <see cref="FollowProportions"/>, <see cref="Adjustable"/> or <see cref="Springs"/>). Null: use the
    /// bind pose from <see cref="Model"/>. Not yet seen in a real game.</summary>
    public string? Rest { get; init; }

    /// <summary>Optional overrides for the female body, on the sets <see cref="Rest"/> is for: a resting pose file, springs or strands of its
    /// own (what is left out stays as the set's). Not yet seen in a real game.</summary>
    public BoneSetFemaleBlock? Female { get; init; }

    /// <inheritdoc cref="WeaponBlock.Was"/>
    public string? Was { get; init; }
}

/// <summary>What the female body has of its own on a <see cref="BoneSetBlock"/> with strands, springs, or bones that follow the body or can
/// be adjusted. What is left null stays as the set's. Not yet seen in a real game.</summary>
public sealed record BoneSetFemaleBlock
{
    /// <summary>Optional glTF or GLB file in the mod's folder holding the female resting pose (no mesh needed).
    /// Null: use the set's own resting pose.</summary>
    public string? Rest { get; init; }

    /// <summary>Optional strand list for the female body (1 to 76 strands over the same own bones).
    /// Null: use the set's own strands. Only for a set that has <see cref="BoneSetBlock.Strands"/>.</summary>
    public IReadOnlyList<StrandBlock>? Strands { get; init; }

    /// <summary>Optional springs for the female body; an empty list gives it none. Null: use the set's own springs. Since 0.2.0-dev.33.46
    /// (mod API 0.2.86).</summary>
    public IReadOnlyList<SpringBlock>? Springs { get; init; }
}

/// <summary>A clip for bones: a bone set's own, the player's, or both, laid over what the game plays. Kiln plays it while the
/// player is in <see cref="While"/>'s state, or a mod starts it with <see cref="CharacterBones.Play"/>. Its full name is
/// <c>mod:block</c>. Needs <c>clients: mod</c>. Since 0.2.0-dev.33.34, not yet seen in a real game.</summary>
[BlockClients(ClientsLevel.Mod)]
public sealed record BoneClipBlock : IBlock
{
    /// <summary>The clip's name as players read it. Null: the block's name.</summary>
    public string? Name { get; init; }

    /// <summary>The glTF or GLB file in the mod's folder that holds the animation. Required.</summary>
    public required string Gltf { get; init; }

    /// <summary>The animation's name in the file. Null: the file has one.</summary>
    public string? Animation { get; init; }

    /// <summary>The bone set whose own bones the clip may move, by block name (<c>mod:name</c> for another mod's). Null: the
    /// clip moves the player's bones only.</summary>
    public string? Set { get; init; }

    /// <summary>When Kiln plays it by itself: <c>"always"</c>, or a player state or action as <see cref="PlayerStateRef"/>
    /// reads it (<c>PlayerStateId.Sprinting</c>, <c>"Sneaking"</c>). Null: only code starts it.</summary>
    public PlayerStateRef? While { get; init; }

    /// <summary>The bones the clip moves and how much of it each takes (0 to 1), by bone or group (<c>Head</c>,
    /// <c>Legs</c>). In JSON also a list of names, each 1. Null: all the file moves.</summary>
    [JsonConverter(typeof(BoneWeightsConverter))]
    public IReadOnlyDictionary<string, float>? Bones { get; init; }

    /// <summary>Bones of the player's (or groups) that keep the direction the game gave them: what turns above them does not
    /// turn them.</summary>
    public IReadOnlyList<string> KeepsDirection { get; init; } = [];

    /// <summary>True: it starts over at its end. False: it plays once and ends.</summary>
    public bool Loop { get; init; } = true;

    /// <summary>How fast: 1 as the file has it, 0 holds its first frame.</summary>
    public float Speed { get; init; } = 1;

    /// <summary>How much of the pose it takes, 0 to 1.</summary>
    public float Weight { get; init; } = 1;

    /// <summary>Seconds it blends in and out.</summary>
    public float Fade { get; init; } = 0.2f;

    /// <summary>Where it applies among the clips a character plays: a higher order lies over a lower one.</summary>
    public int Order { get; init; }

    /// <inheritdoc cref="WeaponBlock.Was"/>
    public string? Was { get; init; }
}

/// <summary><c>"bones": ["Head", "j40"]</c> or <c>{"Head": 1, "j40": 0.5}</c>.</summary>
internal sealed class BoneWeightsConverter : JsonConverter<IReadOnlyDictionary<string, float>>
{
    public override IReadOnlyDictionary<string, float> Read(ref Utf8JsonReader r, Type t, JsonSerializerOptions o)
    {
        var bones = new Dictionary<string, float>(StringComparer.Ordinal);
        if (r.TokenType == JsonTokenType.StartArray)
        {
            while (r.Read() && r.TokenType != JsonTokenType.EndArray)
            {
                if (r.TokenType != JsonTokenType.String) throw new JsonException("bones: a list of names, or names with weights");
                bones[r.GetString()!] = 1;
            }
            return bones;
        }
        if (r.TokenType != JsonTokenType.StartObject) throw new JsonException("bones: a list of names, or names with weights");
        while (r.Read() && r.TokenType != JsonTokenType.EndObject)
        {
            var name = r.GetString()!;
            if (!r.Read() || r.TokenType != JsonTokenType.Number || !bones.TryAdd(name, r.GetSingle()))
                throw new JsonException($"bones: {name} takes one number");
        }
        return bones;
    }

    public override void Write(Utf8JsonWriter w, IReadOnlyDictionary<string, float> v, JsonSerializerOptions o)
    {
        w.WriteStartObject();
        foreach (var (name, weight) in v) w.WriteNumber(name, weight);
        w.WriteEndObject();
    }
}

internal static partial class Compiler
{
    // u8 joint numbers: the player's 102 and at most 153 of a mod's own
    private const int MaxOwnBones = 153;

    /// <summary>Tests: whether this game draws, so that the cooked files are read.</summary>
    internal static Func<bool> BonesDrawnHere = () => BlocksBridge.IsClient;

    /// <summary>The set a compiled boneSets handle stands for, before it is in the catalogue too.</summary>
    private static readonly ConditionalWeakTable<BlockHandle, BoneSetEntry> BoneSetsCompiled = new();

    private static BlockHandle? DefineBoneBlock(BlockContext ctx, Lowered low, string name, IBlock block) => block switch
    {
        BoneSetBlock s => DefineBoneSet(ctx, low, name, s),
        BoneClipBlock c => DefineBoneClip(ctx, low, name, c),
        _ => null,
    };

    private static BlockHandle DefineBoneSet(BlockContext ctx, Lowered low, string name, BoneSetBlock s)
    {
        ctx.Need(ClientsLevel.Mod, null, "bones of a mod's own are drawn by every player's own game, from the mod's files");
        var mod = ctx.Mod.Id;
        var full = $"{mod}:{name}";
        var file = BoneSource(ctx, mod, s.Model, "model");
        var bones = new List<string>();
        var swinging = new HashSet<string>(StringComparer.Ordinal);
        var joints = new Dictionary<string, int>(StringComparer.Ordinal);
        var cooked = "";
        var strandModels = 0;
        BoneGltf? gltf = null;
        if (file != null)
        {
            gltf = ReadGltf(ctx, file, s.Model, "model");
            for (var i = 0; i < gltf.Names.Length; i++)
            {
                if (!gltf.IsOwn(i)) continue;
                var bone = gltf.Names[i];
                if (!bone.All(c => char.IsAsciiLetterOrDigit(c) || c == '_') || bone.Length > 1 && bone[0] == 'j' && char.IsAsciiDigit(bone[1]))
                    throw new BlockError(ctx.Block, "model", $"{s.Model}: bone \"{bone}\": name a bone of yours with letters, digits and _ only, and not \"j\" with a digit after it (those are the player's). A name ending in .001 is an editor's copy of a bone: rename it");
                if (bones.Contains(bone)) throw new BlockError(ctx.Block, "model", $"{s.Model}: two bones are named \"{bone}\"");
                bones.Add(bone);
            }
            if (bones.Count == 0)
                throw new BlockError(ctx.Block, "model", $"{s.Model} has no bone of its own: export the skeleton with kiln skeleton player, and hang your bones below the player's (j15_Chest and so on)");
            if (bones.Count > MaxOwnBones) throw new BlockError(ctx.Block, "model", $"{s.Model} has {bones.Count} bones of its own: a set takes {MaxOwnBones}");
        }
        CheckSwing(ctx, s, gltf, swinging);
        BoneRig.Check(ctx, s, full, gltf);
        BoneStrands.Check(ctx, s, gltf);
        if (s.Rest is not null)
        {
            var restFile = BoneSource(ctx, mod, s.Rest, "rest");
            if (restFile != null && gltf != null)
                CheckRestPoseGltf(ctx, ReadGltf(ctx, restFile, s.Rest, "rest"), s.Rest, "rest", gltf, s.Model, bones);
        }
        if (s.Female is { } female)
        {
            if (female.Rest is not null)
            {
                var femRestFile = BoneSource(ctx, mod, female.Rest, "female.rest");
                if (femRestFile != null && gltf != null)
                    CheckRestPoseGltf(ctx, ReadGltf(ctx, femRestFile, female.Rest, "female.rest"), female.Rest, "female.rest", gltf, s.Model, bones);
            }
        }
        if (file != null && BonesDrawnHere())
        {
            var path = Cooked(ctx, mod, name + ".kbones");
            if (!File.Exists(path))
                ctx.Warn("model", $"{s.Model} is not cooked, so its bones are not there and models weighted to them don't draw. Run kiln cook (a set written in code needs its step in assets/cook.json)");
            else
            {
                try
                {
                    if (new FileInfo(path).Length > OwnBonesNative.MaxFileBytes)
                        throw new InvalidDataException("the bone set is larger than 32 MiB");
                    var set = BoneCooked.ReadSet(File.ReadAllBytes(path));
                    if (set.Number != BoneCatalog.Number(full))
                        ctx.Warn("model", $"assets/cooked/{name}.kbones was cooked for another name than {full}: run kiln cook");
                    else if ((s.Strands.Count > 0) != set.HasStrands)
                        ctx.Warn("model", $"assets/cooked/{name}.kbones was cooked {(set.HasStrands ? "with" : "without")} strands, and the block says {(s.Strands.Count > 0 ? "strands" : "none")}: run kiln cook");
                    else if (BoneRig.Used(s) != set.HasRig)
                        ctx.Warn("model", $"assets/cooked/{name}.kbones was cooked {(set.HasRig ? "with" : "without")} followProportions, adjustable or springs, and the block says {(set.HasRig ? "none of them" : "one of them")}: run kiln cook");
                    else
                    {
                        cooked = path;
                        bones = [.. set.Bones];
                        swinging = [.. set.Swinging];
                        strandModels = set.Routes.Count;
                        for (var i = 0; i < bones.Count; i++) joints[bones[i]] = BodyBoneNames.Joints + i;
                    }
                }
                catch (Exception e) when (BoneGltf.Unreadable(e))
                {
                    ctx.Warn("model", $"assets/cooked/{name}.kbones can't be read ({e.Message}): run kiln cook");
                }
            }
        }
        var number = BoneNumber(ctx, clip: false, full);
        var entry = new BoneSetEntry(mod, name, number, string.IsNullOrWhiteSpace(s.Name) ? name : s.Name, bones, joints, swinging, cooked, s.Was,
            [.. s.Swing.Select(l => new SwingingLine(l.RootJoint, l.TipJoint, l.Wind ?? 0))],
            [.. s.Strands.Select(st => new StrandInfo(st.RootJoint, st.TipJoint, st.Preset ?? BoneStrands.DefaultPreset))], strandModels,
            BoneRig.Entry(s, bones), s.FollowSprings);
        var handle = new BlockHandle<BoneSetBlock>(mod, name, BlockIds.Derive(mod, "bone-set", s.Was ?? name), $"{mod}.{name}", s);
        BoneSetsCompiled.AddOrUpdate(handle, entry);
        low.Json["boneSet"] = new JsonObject
        {
            ["number"] = number, ["bones"] = bones.Count, ["swinging"] = swinging.Count, ["strands"] = s.Strands.Count,
            ["cooked"] = cooked.Length > 0, ["windy"] = s.Swing.Count(l => l.Wind > 0),
        };
        if (entry.Rig is { } rig)
        {
            low.Json["boneSet"]!["following"] = rig.Following.Count;
            low.Json["boneSet"]!["adjustable"] = rig.Adjustable.Count;
            low.Json["boneSet"]!["springs"] = rig.Springs.Count;
            if (s.FollowSprings is { } other) low.Json["boneSet"]!["followSprings"] = other;
        }
        low.AfterCommit(() => BoneCatalog.Register(entry));
        return handle;
    }

    /// <summary>The swinging lines: the same checks as a creature's chains, and each a line of the set's own bones.</summary>
    private static void CheckSwing(BlockContext ctx, BoneSetBlock s, BoneGltf? gltf, HashSet<string> swinging)
    {
        if (s.Swing.Count == 0) return;
        var warned = ctx.Warnings.Count;
        try
        {
            NpcPhysics.Check(ctx, new BodyBlock { Model = s.Model, Chains = s.Swing }, "");
        }
        catch (BlockError e) when (e.Field?.StartsWith("chains", StringComparison.Ordinal) == true)
        {
            throw new BlockError(ctx.Block, "swing" + e.Field["chains".Length..], e.Problem);
        }
        for (var i = warned; i < ctx.Warnings.Count; i++)
            if (ctx.Warnings[i].Field.StartsWith("chains", StringComparison.Ordinal))
                ctx.Warnings[i] = ("swing" + ctx.Warnings[i].Field["chains".Length..], ctx.Warnings[i].Note);
        if (gltf == null) return;
        for (var i = 0; i < s.Swing.Count; i++)
        {
            int Own(string bone, string field)
            {
                for (var n = 0; n < gltf.Names.Length; n++)
                    if (gltf.Names[n] == bone && gltf.IsOwn(n)) return n;
                throw new BlockError(ctx.Block, $"swing[{i}].{field}", $"\"{bone}\" is no bone of the set's own in {s.Model}{(BoneGltf.PlayerJoint(bone) != null ? ": the player's bones are moved by the game's animations" : "")}");
            }
            var root = Own(s.Swing[i].RootJoint, "rootJoint");
            var line = new List<string>();
            for (var at = Own(s.Swing[i].TipJoint, "tipJoint"); ; at = gltf.Parents[at])
            {
                if (at < 0 || !gltf.IsOwn(at) || line.Count > gltf.Names.Length)
                    throw new BlockError(ctx.Block, $"swing[{i}].tipJoint", $"\"{s.Swing[i].TipJoint}\" does not hang below \"{s.Swing[i].RootJoint}\"");
                line.Add(gltf.Names[at]);
                if (at == root) break;
            }
            if (line.Count is < 2 or > 8)
                throw new BlockError(ctx.Block, $"swing[{i}]", $"{line.Count} bones from {s.Swing[i].RootJoint} to {s.Swing[i].TipJoint}: the game swings lines of 2 to 8");
            swinging.UnionWith(line);
        }
    }

    private static BlockHandle DefineBoneClip(BlockContext ctx, Lowered low, string name, BoneClipBlock c)
    {
        ctx.Need(ClientsLevel.Mod, null, "a bone clip is played by every player's own game, from the mod's files");
        var mod = ctx.Mod.Id;
        var full = $"{mod}:{name}";
        if (!float.IsFinite(c.Speed) || c.Speed < 0) throw new BlockError(ctx.Block, "speed", $"{c.Speed} is not 0 or more");
        if (!(c.Weight >= 0 && c.Weight <= 1)) throw new BlockError(ctx.Block, "weight", $"{c.Weight} is outside [0, 1]");
        if (!float.IsFinite(c.Fade) || c.Fade < 0) throw new BlockError(ctx.Block, "fade", $"{c.Fade} is not 0 or more seconds");

        BoneSetEntry? set = null;
        if (c.Set is { } setName)
        {
            var found = ctx.Named(setName, "set") as BlockHandle<BoneSetBlock>
                        ?? throw new BlockError(ctx.Block, "set", $"\"{setName}\" is not a boneSets block");
            if (!BoneSetsCompiled.TryGetValue(found, out set) && (set = BoneCatalog.FindSet($"{found.Mod}:{found.Name}")) == null)
                throw new BlockError(ctx.Block, "set", $"\"{setName}\" is not loaded here");
        }

        var weights = new Dictionary<int, float>();                  // the player's joints named by bones
        var own = new Dictionary<string, float>(StringComparer.Ordinal);
        // a single bone's weight wins over a group's, whichever is written first (as the cook reads them)
        foreach (var (bone, weight) in (c.Bones ?? new Dictionary<string, float>()).OrderByDescending(b => BodyBoneNames.Of(b.Key)?.Count ?? 1))
        {
            var at = $"bones.{bone}";
            if (!(weight >= 0 && weight <= 1)) throw new BlockError(ctx.Block, at, $"{weight} is outside [0, 1]");
            var (joints, mine) = ClipBone(ctx, set, bone, at);
            foreach (var j in joints) weights[j] = weight;
            if (mine != null) own[mine] = weight;
        }
        for (var i = 0; i < c.KeepsDirection.Count; i++)
            if (BodyBoneNames.Of(c.KeepsDirection[i]) == null)
                throw new BlockError(ctx.Block, $"keepsDirection[{i}]", $"\"{c.KeepsDirection[i]}\" is no bone or group of the player's: only those keep the direction the game gave them");

        var file = BoneSource(ctx, mod, c.Gltf, "gltf");
        var moved = new List<string>();
        float seconds = 0;
        bool movesPlayer = false, movesOwn = false;
        var cooked = "";
        if (file != null)
        {
            var gltf = ReadGltf(ctx, file, c.Gltf, "gltf");
            var animations = string.Join(", ", gltf.Animations.Select(a => a.Name));
            var found = c.Animation is { } wanted
                ? gltf.Animations.Where(a => a.Name == wanted).ToList()
                : gltf.Animations.ToList();
            if (found.Count != 1)
                throw new BlockError(ctx.Block, "animation", gltf.Animations.Count == 0 ? $"{c.Gltf} has no animation"
                    : c.Animation == null ? $"{c.Gltf} has {gltf.Animations.Count} animations: say which ({animations})"
                    : found.Count == 0 ? $"{c.Gltf} has no animation \"{c.Animation}\" (has {animations})" : $"{c.Gltf} has two animations \"{c.Animation}\"");
            var (_, targets, start, end) = found[0];
            // the cook samples from the first key to the last at 30 a second
            seconds = (float)(Math.Round((end - start) * 30) / 30);
            foreach (var node in targets)
            {
                var bone = gltf.Names[node];
                if (BoneGltf.PlayerJoint(bone) is { } joint)
                {
                    if (c.Bones != null && !(weights.GetValueOrDefault(joint) > 0)) continue;
                    moved.Add(BodyBoneNames.Name(joint));
                    movesPlayer = true;
                }
                else if (gltf.IsOwn(node))
                {
                    // An editor keys every bone, so a key alone says little: the cook reads the values, and says what moves without
                    // being the set's. A swinging bone is the game's, and left alone.
                    if (set == null || !set.Bones.Contains(bone) || set.Swinging.Contains(bone) ||
                        (c.Bones != null && !(own.GetValueOrDefault(bone) > 0))) continue;
                    moved.Add(bone);
                    movesOwn = true;
                }
            }
            movesPlayer |= c.KeepsDirection.Count > 0;
            if (moved.Count == 0 && c.KeepsDirection.Count == 0) throw new BlockError(ctx.Block, c.Bones == null ? "gltf" : "bones", $"{c.Gltf} moves none of the bones the clip may move");
        }
        if (file != null && BonesDrawnHere())
        {
            var path = Cooked(ctx, mod, name + ".kbclip");
            if (!File.Exists(path))
                ctx.Warn("gltf", $"{c.Gltf} is not cooked, so the clip moves nothing. Run kiln cook (a clip written in code needs its step in assets/cook.json)");
            else
            {
                try
                {
                    var clip = BoneCooked.Clip(File.ReadAllBytes(path));
                    cooked = path;
                    seconds = clip.Seconds;
                    (movesPlayer, movesOwn) = (clip.Player, clip.Own);
                    moved = clip.Joints.Select(j => j < BodyBoneNames.Joints ? BodyBoneNames.Name(j)
                        : set?.Joints.FirstOrDefault(p => p.Value == j).Key).OfType<string>().ToList();
                }
                catch (Exception e) when (BoneGltf.Unreadable(e))
                {
                    ctx.Warn("gltf", $"assets/cooked/{name}.kbclip can't be read ({e.Message}): run kiln cook");
                }
            }
        }

        PlayerStateId? state = null;
        var always = c.While is { } w && string.Equals(w.Name?.Trim(), "always", StringComparison.OrdinalIgnoreCase);
        if (c.While is { } named && !always) state = PlayerTriggers.Resolve(ctx, named, "while");

        var number = BoneNumber(ctx, clip: true, full);
        var entry = new BoneClipEntry(mod, name, number, string.IsNullOrWhiteSpace(c.Name) ? name : c.Name, set?.Number ?? 0,
            set?.Full ?? "", moved, seconds, c.Loop, c.Speed, c.Weight, c.Fade, c.Order, movesPlayer, movesOwn, cooked, c.Was);
        low.Json["boneClip"] = new JsonObject
        {
            ["number"] = number, ["set"] = entry.SetName, ["seconds"] = seconds, ["while"] = always ? "always" : state?.ToString(), ["cooked"] = cooked.Length > 0,
        };
        low.AfterCommit(() =>
        {
            BoneCatalog.Register(entry);
            if (always || state != null) BoneClipStates.Add(mod, entry.Full, state);
        });
        return new BlockHandle<BoneClipBlock>(mod, name, BlockIds.Derive(mod, "bone-clip", c.Was ?? name), $"{mod}.{name}", c);
    }

    /// <summary>What a name in a clip's <c>bones</c> or <c>keepsDirection</c> stands for: joints of the player's, or one of the set's own.</summary>
    private static (IReadOnlyList<int> Joints, string? Own) ClipBone(BlockContext ctx, BoneSetEntry? set, string name, string path)
    {
        if (BodyBoneNames.Of(name) is { } joints) return (joints, null);
        var bone = name;
        var cut = name.IndexOf('/');
        if (cut >= 0)
        {
            var of = name[..cut];
            if (set == null || (of != set.Full && of != set.Name))
                throw new BlockError(ctx.Block, path, $"\"{name}\" is a bone of another set than the clip's");
            bone = name[(cut + 1)..];
        }
        if (set == null) throw new BlockError(ctx.Block, path, $"\"{name}\" is no bone or group of the player's ({string.Join(", ", BodyBoneNames.Groups.Keys)}, j17): for a bone of a set, name the set");
        // where the set's file could not be read, its bones are not known here
        if (set.Bones.Count > 0 && !set.Bones.Contains(bone))
            throw new BlockError(ctx.Block, path, $"{set.Full} has no bone \"{bone}\" (has {string.Join(", ", set.Bones)})");
        if (set.Swinging.Contains(bone)) throw new BlockError(ctx.Block, path, $"\"{bone}\" swings by itself (the set's swing): no clip moves it");
        return ([], bone);
    }

    private static uint BoneNumber(BlockContext ctx, bool clip, string full)
    {
        var number = BoneCatalog.Number(full);
        if (number == 0) throw new BlockError(ctx.Block, null, $"the name {full} comes to the number 0, which stands for none: rename the block");
        if (BoneCatalog.Claim(clip, number, full) is { } other)
            throw new BlockError(ctx.Block, null, $"{full} and {other} come to the same number: rename one of them");
        return number;
    }

    /// <summary>A file a block names in the mod's folder. Null where the folder is not known (a unit test).</summary>
    private static string? BoneSource(BlockContext ctx, string owner, string? file, string path)
    {
        if (string.IsNullOrWhiteSpace(file) || !IsGltf(file) || file.Contains("..") || Path.IsPathRooted(file))
            throw new BlockError(ctx.Block, path, $"\"{file}\": a .glb or .gltf file in the mod's folder, with a relative path");
        var dir = BlocksBridge.ModDirectory(owner);
        if (dir.Length == 0) return null;
        var full = Path.Combine(dir, file);
        if (!File.Exists(full))
            throw new BlockError(ctx.Block, path, $"\"{file}\" is not in the mod's folder. {BlockFiles.NotPacked}");
        return full;
    }

    private static string Cooked(BlockContext ctx, string owner, string file) => Path.Combine(BlocksBridge.ModDirectory(owner), "assets", "cooked", file);

    private static BoneGltf ReadGltf(BlockContext ctx, string full, string file, string path)
    {
        try { return BoneGltf.Read(full); }
        catch (Exception e) when (BoneGltf.Unreadable(e))
        {
            throw new BlockError(ctx.Block, path, $"{file} is not a glTF file Kiln can read: {e.Message}");
        }
    }

    private static void CheckRestPoseGltf(BlockContext ctx, BoneGltf restGltf, string restFile, string field, BoneGltf bindGltf, string bindFile, IReadOnlyList<string> bindBones)
    {
        var restOwn = new Dictionary<string, int>(StringComparer.Ordinal);
        for (var i = 0; i < restGltf.Names.Length; i++)
        {
            if (!restGltf.IsOwn(i)) continue;
            if (!restOwn.TryAdd(restGltf.Names[i], i))
                throw new BlockError(ctx.Block, field, $"{restFile}: two bones are named \"{restGltf.Names[i]}\": keep the same armature as {bindFile}");
        }
        var bindOwn = new Dictionary<string, int>(StringComparer.Ordinal);
        for (var i = 0; i < bindGltf.Names.Length; i++)
            if (bindGltf.IsOwn(i)) bindOwn[bindGltf.Names[i]] = i;

        static string ParentKey(BoneGltf g, int node)
        {
            for (int at = g.Parents[node], steps = 0; at >= 0 && steps < g.Names.Length; at = g.Parents[at], steps++)
            {
                if (BoneGltf.PlayerJoint(g.Names[at]) is { } pj) return BodyBoneNames.Name(pj);
                if (g.IsOwn(at)) return g.Names[at];
            }
            return "";
        }

        foreach (var bone in bindBones)
        {
            if (!restOwn.TryGetValue(bone, out var rNode))
                throw new BlockError(ctx.Block, field, $"{restFile} is missing own bone \"{bone}\" from {bindFile}: export the resting pose from the same armature as {bindFile}");
            var wantParent = ParentKey(bindGltf, bindOwn[bone]);
            var gotParent = ParentKey(restGltf, rNode);
            if (!string.Equals(wantParent, gotParent, StringComparison.Ordinal))
                throw new BlockError(ctx.Block, field, $"{restFile}: bone \"{bone}\" hangs on \"{(gotParent.Length > 0 ? gotParent : "no bone")}\", while in {bindFile} it hangs on \"{wantParent}\": keep the same bone hierarchy as {bindFile}");
        }
        foreach (var bone in restOwn.Keys)
            if (!bindOwn.ContainsKey(bone))
                throw new BlockError(ctx.Block, field, $"{restFile} has an extra bone \"{bone}\", so export the resting pose from the same armature as {bindFile}");
    }
}
