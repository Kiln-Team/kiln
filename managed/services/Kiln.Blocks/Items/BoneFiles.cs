// SPDX-License-Identifier: MIT
// What the blocks boneSets and boneClips read from files: the node names and animations of a glTF file (every side; a
// dedicated server cooks nothing), and of the cooked .kbones and .kbclip files the parts the managed side needs (a game
// client). The layouts are the cook's; the native side reads the rest of them.
using System.Buffers.Binary;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace Kiln;

/// <summary>A glTF file's nodes and animations, without its buffers.</summary>
internal sealed class BoneGltf
{
    private const int MaxNodes = 65535;

    public required string[] Names { get; init; }
    public required int[] Parents { get; init; }
    /// <summary>Nodes that are a mesh, a camera or a light: never a bone.</summary>
    public required bool[] Things { get; init; }
    /// <summary>Each animation: its name, the nodes it has a channel for, and its first and last key time in seconds.</summary>
    public required IReadOnlyList<(string Name, IReadOnlyList<int> Targets, double Start, double End)> Animations { get; init; }

    /// <summary>The joint of the player's skeleton a node name stands for ("j17", "j17_Head"); null for any other name.</summary>
    public static int? PlayerJoint(string name) =>
        !BodyBoneNames.Groups.ContainsKey(name) && BodyBoneNames.Of(name) is [var joint] ? joint : null;

    /// <summary>A node that hangs below a bone of the player's and is none itself: a bone of the mod's own.</summary>
    public bool IsOwn(int node)
    {
        if (Things[node] || Names[node].Length == 0 || PlayerJoint(Names[node]) != null) return false;
        for (int at = Parents[node], steps = 0; at >= 0 && steps < Names.Length; at = Parents[at], steps++)
            if (PlayerJoint(Names[at]) != null) return true;
        return false;
    }

    public static BoneGltf Read(string file)
    {
        var bytes = File.ReadAllBytes(file);
        JsonNode? doc;
        if (bytes.Length >= 20 && bytes.AsSpan(0, 4).SequenceEqual("glTF"u8))
        {
            var length = BinaryPrimitives.ReadInt32LittleEndian(bytes.AsSpan(12));
            if (BinaryPrimitives.ReadUInt32LittleEndian(bytes.AsSpan(16)) != 0x4E4F534A || length <= 0 || length > bytes.Length - 20)
                throw new InvalidDataException("no JSON chunk");
            doc = JsonNode.Parse(Encoding.UTF8.GetString(bytes, 20, length));
        }
        else doc = JsonNode.Parse(bytes);
        if (doc is not JsonObject root || root["nodes"] is not JsonArray nodes || nodes.Count is 0 or > MaxNodes)
            throw new InvalidDataException("no nodes");
        var names = new string[nodes.Count];
        var parents = new int[nodes.Count];
        var things = new bool[nodes.Count];
        Array.Fill(parents, -1);
        for (var i = 0; i < nodes.Count; i++)
        {
            var node = nodes[i] as JsonObject ?? throw new InvalidDataException("a node is not an object");
            names[i] = (string?)node["name"] ?? "";
            things[i] = node["mesh"] != null || node["camera"] != null || node["extensions"]?["KHR_lights_punctual"] != null;
            if (node["children"] is { } children)
            {
                if (children is not JsonArray kids) throw new InvalidDataException("a node's children must be a list");
                foreach (var k in kids)
                {
                    if (k is not JsonValue v || !v.TryGetValue<int>(out var child) || child < 0 || child >= nodes.Count)
                        throw new InvalidDataException("a child that is no node");
                    if (parents[child] != -1) throw new InvalidDataException("a node is listed as a child twice");
                    parents[child] = i;
                }
            }
        }
        // Walk each parent edge at most twice, including in a file with no roots.
        var visited = new byte[nodes.Count];
        for (var i = 0; i < nodes.Count; i++)
        {
            var at = i;
            while (at >= 0 && visited[at] == 0) { visited[at] = 1; at = parents[at]; }
            if (at >= 0 && visited[at] == 1) throw new InvalidDataException("a node is its own ancestor");
            for (at = i; at >= 0 && visited[at] == 1; at = parents[at]) visited[at] = 2;
        }
        var accessors = root["accessors"] as JsonArray;
        var animations = new List<(string, IReadOnlyList<int>, double, double)>();
        foreach (var a in root["animations"] as JsonArray ?? [])
        {
            var channels = a?["channels"] as JsonArray ?? [];
            var samplers = a?["samplers"] as JsonArray ?? [];
            var targets = new SortedSet<int>();
            double start = double.MaxValue, end = double.MinValue;
            foreach (var channel in channels)
            {
                if ((string?)channel?["target"]?["path"] is not ("rotation" or "translation" or "scale")) continue;
                if (channel["target"]!["node"] is not { } target) continue;
                var node = (int)target;
                if (node < 0 || node >= nodes.Count) throw new InvalidDataException("an animation moves a node that isn't there");
                targets.Add(node);
                var sampler = (int?)channel["sampler"] is { } s && s >= 0 && s < samplers.Count ? samplers[s] : throw new InvalidDataException("a channel without its sampler");
                var input = (int?)sampler?["input"] is { } x && accessors != null && x >= 0 && x < accessors.Count ? accessors[x] : throw new InvalidDataException("a sampler without its times");
                if (input?["min"] is not JsonArray { Count: > 0 } lo || input["max"] is not JsonArray { Count: > 0 } hi) throw new InvalidDataException("key times without min and max");
                start = Math.Min(start, (double)lo[0]!);
                end = Math.Max(end, (double)hi[0]!);
            }
            if (targets.Count == 0) start = end = 0;
            // an animation without a name goes by its place, as the cook names it
            animations.Add(((string?)a?["name"] is { Length: > 0 } called ? called : $"animation{animations.Count}", targets.ToList(), start, end));
        }
        return new BoneGltf { Names = names, Parents = parents, Things = things, Animations = animations };
    }

    /// <summary>True for what <see cref="Read"/> throws at a file that isn't one.</summary>
    public static bool Unreadable(Exception e) => e is IOException or UnauthorizedAccessException or JsonException or InvalidDataException
        or InvalidOperationException or FormatException or OverflowException or ArgumentException;
}

/// <summary>Parsed <c>KST1</c> strand record.</summary>
internal sealed record CookedStrand(
    ushort RootJoint,
    ushort TipJoint,
    uint ColliderMask,
    ushort BodyShapes,
    ushort SettingsCount,
    byte SupportKind,
    byte SupportIndex,
    float OutwardX,
    float OutwardY,
    float OutwardZ,
    float[] Settings)
{
    public bool UsesBody => BodyShapes != 0;
    public bool UsesBodyShape(int index) => index >= 0 && index < BoneStrands.Table.BodyColliderSlots && (BodyShapes & (1u << index)) != 0;
}

/// <summary>Parsed <c>KST1</c> collider record (game bind model space, metres).</summary>
internal sealed record CookedStrandCollider(ushort JointA, ushort JointB, float Ax, float Ay, float Az, float Bx, float By, float Bz, float Radius)
{
    public bool IsSphere => JointA == JointB && Ax == Bx && Ay == By && Az == Bz;
}

/// <summary>One own bone's local pose (relative to parent, game space; scale 1).</summary>
internal readonly record struct CookedPoseJoint(float RotX, float RotY, float RotZ, float RotW, float PosX, float PosY, float PosZ);

/// <summary>Parsed <c>KRG1</c> spring record: its numbers in <see cref="BoneRig.Settings"/>' order with x as the game has it, then its frame's turn.</summary>
internal sealed record CookedSpring(ushort Joint, bool ScaleWithBoneSize, float[] Settings);

/// <summary>One body's resting pose, strands and custom colliders inside a <c>KST1</c> set, and its springs from a <c>KRG1</c>.</summary>
internal sealed record CookedStrandBody(
    IReadOnlyList<CookedPoseJoint> Rest,
    IReadOnlyList<CookedStrand> Strands,
    IReadOnlyList<CookedStrandCollider> Colliders)
{
    public IReadOnlyList<CookedSpring> Springs { get; init; } = [];
}

/// <summary>Parsed source-to-companion model GUID route, from a <c>KST1</c> or a <c>KRG1</c>.</summary>
internal sealed record CookedStrandRoute(Guid Source, Guid Companion);

/// <summary>Parsed <c>.kbones</c> (<c>KBN1</c> plus an optional <c>KST1</c> strand block and an optional <c>KRG1</c> rig block). Bind, bodies and routes are
/// there with either block.</summary>
internal sealed record CookedBoneSet(
    IReadOnlyList<string> Bones,
    IReadOnlySet<string> Swinging,
    uint Number,
    bool HasStrands,
    IReadOnlyList<CookedPoseJoint> Bind,
    IReadOnlyList<CookedStrandBody> Bodies,
    IReadOnlyList<CookedStrandRoute> Routes)
{
    private static readonly CookedStrandBody EmptyBody = new([], [], []);

    /// <summary>The flags of each own bone (<see cref="BoneRig.Follows"/>, <see cref="BoneRig.CanAdjust"/>). Empty: the file has no <c>KRG1</c>.</summary>
    public IReadOnlyList<byte> BoneFlags { get; init; } = [];
    public bool HasRig => BoneFlags.Count > 0;

    /// <summary>The full name of the set whose strength and tuning its springs take over; null: none.</summary>
    public string? FollowSprings { get; init; }

    /// <summary>Body 1 (female) when <paramref name="female"/> is true and present, else body 0.</summary>
    public CookedStrandBody Body(bool female) => Bodies.Count == 0 ? EmptyBody : (female && Bodies.Count > 1 ? Bodies[1] : Bodies[0]);

    public IReadOnlyList<CookedStrand> Strands => Body(false).Strands;
    public IReadOnlyList<CookedStrandCollider> Colliders => Body(false).Colliders;
}

/// <summary>The cooked files, as far as the managed side reads them.</summary>
internal static class BoneCooked
{
    // kiln-game-value: not a game value: Kiln's own .kbones (KBN1+KST1+KRG1) and .kbclip (KBC1) binary record sizes
    private const int SetHeader = 48, SetBone = 48, ClipHeader = 36, ClipTrack = 12;
    // kiln-game-value: not a game value: KST1 block header, set header, pose joint (28 B), body header (8 B), strand header (28 B), collider and route byte sizes
    private const int ExtHeader = 12, SetBodyHeader = 12, PoseJointSize = 28, BodyHeaderSize = 8, StrandHeader = 28, ColliderSize = 32, RouteSize = 32, MaxSettingsFloats = 256;
    // kiln-game-value: not a game value: KRG1 set header and spring header byte sizes
    private const int RigHeaderSize = 16, SpringHeaderSize = 8;

    /// <summary><c>KBN1</c> (+ optional <c>KST1</c> and <c>KRG1</c>): the own bones in order (their joint numbers are 102 on), which of them swing, and the set's number.</summary>
    public static (IReadOnlyList<string> Bones, IReadOnlySet<string> Swinging, uint Number) Set(byte[] b)
    {
        var parsed = ReadSet(b);
        return (parsed.Bones, parsed.Swinging, parsed.Number);
    }

    /// <summary>Parses and validates a <c>KBN1</c> file including its optional <c>KST1</c> strand block and <c>KRG1</c> rig block, in that order. It refuses
    /// what the native reader refuses.</summary>
    public static CookedBoneSet ReadSet(byte[] b)
    {
        if (b.Length > OwnBonesNative.MaxFileBytes) throw new InvalidDataException("the bone set is larger than 32 MiB");
        if (b.Length < SetHeader || !b.AsSpan(0, 4).SequenceEqual("KBN1"u8) || U16(b, 4) != 1 || U16(b, 6) != BodyBoneNames.Joints)
            throw new InvalidDataException("not a bone set of this version");
        int own = U16(b, 8), setFlags = U16(b, 10), namesStart = SetHeader + own * SetBone;
        if (own == 0 || own > BoneStrands.Table.MaxBones || namesStart > b.Length) throw new InvalidDataException("cut off");
        if ((setFlags & ~1) != 0) throw new InvalidDataException("unknown bone set flags");
        var number = BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(44));
        if (number == 0) throw new InvalidDataException("set number is 0");
        if (new Guid(b.AsSpan(12, 16)) == Guid.Empty) throw new InvalidDataException("the bone set names no skeleton");

        var bones = new List<string>(own);
        var seenNames = new HashSet<string>(StringComparer.Ordinal);
        var parents = new ushort[own];
        var swinging = new HashSet<string>(StringComparer.Ordinal);
        var namesEnd = namesStart;
        for (var i = 0; i < own; i++)
        {
            var rowAt = SetHeader + i * SetBone;
            var parent = U16(b, rowAt);
            var boneFlags = U16(b, rowAt + 2);
            if (parent >= BodyBoneNames.Joints + i) throw new InvalidDataException("a bone's parent does not come before it");
            if ((boneFlags & ~1) != 0) throw new InvalidDataException("unknown bone flags");
            parents[i] = parent;
            // kiln-game-value: not a game value: KBN1 bone record's final 4 bytes hold name_offset
            var at = (long)BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(rowAt + SetBone - 4));
            if (at != namesEnd) throw new InvalidDataException("bone names are not packed in joint order");
            var end = Array.IndexOf(b, (byte)0, namesEnd);
            if (end < 0) throw new InvalidDataException("a name outside the file");
            if (end == at) throw new InvalidDataException("a bone's name is empty");
            var name = Encoding.UTF8.GetString(b, (int)at, end - (int)at);
            if (!name.All(c => char.IsAsciiLetterOrDigit(c) || c == '_') || name.Length > 1 && name[0] == 'j' && char.IsAsciiDigit(name[1]))
                throw new InvalidDataException("invalid own bone name");
            if (!seenNames.Add(name)) throw new InvalidDataException("two bones have the same name");
            bones.Add(name);
            if ((boneFlags & 1) != 0) swinging.Add(name);
            namesEnd = end + 1;
        }

        var whole = b;
        var hasBlocks = namesEnd != b.Length;
        var rigAt = IsRig(b, namesEnd) ? namesEnd : -1;
        var hasStrands = hasBlocks && rigAt < 0;
        if (hasBlocks && ((setFlags & 1) != 0 || swinging.Count > 0))
            throw new InvalidDataException(hasStrands ? "a bone set cannot use both swing and strands" : "a bone set cannot use swing with followProportions, adjustable or springs");

        var table = BoneStrands.Table;
        var maxPose = (float)table.MaxPoseCoord;
        var kbnRest = new List<CookedPoseJoint>(own);
        for (var i = 0; i < own; i++)
        {
            var posePos = SetHeader + i * SetBone + 4;
            var rx = TakeF32(b, ref posePos);
            var ry = TakeF32(b, ref posePos);
            var rz = TakeF32(b, ref posePos);
            var rw = TakeF32(b, ref posePos);
            var px = TakeF32(b, ref posePos);
            var py = TakeF32(b, ref posePos);
            var pz = TakeF32(b, ref posePos);
            kbnRest.Add(NormalizePose(rx, ry, rz, rw, px, py, pz, maxPose, "KBN1"));
            for (var axis = 0; axis < 3; axis++)
            {
                var scale = TakeF32(b, ref posePos);
                if (!float.IsFinite(scale) || MathF.Abs(scale) > maxPose || (hasBlocks && scale != 1))
                    throw new InvalidDataException("invalid bone rest scale");
            }
        }

        if (!hasStrands)
        {
            var plain = new CookedBoneSet(bones, swinging, number, HasStrands: false, [], [], []);
            return rigAt < 0 ? plain : ReadRig(whole, rigAt, parents, plain, kbnRest);
        }

        var pos = namesEnd;
        if (b.Length - pos < ExtHeader) throw new InvalidDataException("KST1 strand block header is truncated");
        if (!b.AsSpan(pos, 4).SequenceEqual("KST1"u8))
            throw new InvalidDataException("unknown trailing data after bone names (expected KST1 or KRG1)");
        pos += 4;
        var extVer = TakeU16(b, ref pos);
        var solverVer = TakeU16(b, ref pos);
        var payloadLen = TakeU32(b, ref pos);
        if (extVer != table.Format) throw new InvalidDataException("KST1 strand block version is not 1");
        if (solverVer != table.SolverVersion) throw new InvalidDataException("KST1 solver motion version is not 1");
        if ((long)payloadLen != b.Length - pos)
        {
            // a KRG1 may follow: from here on the KST1 is read as if it ended the file
            if (payloadLen > b.Length - pos || !IsRig(b, pos + (int)payloadLen))
                throw new InvalidDataException("KST1 payload length does not match the end of the file or the start of a KRG1 block");
            rigAt = pos + (int)payloadLen;
            b = b[..rigAt];
        }

        if (b.Length - pos < SetBodyHeader) throw new InvalidDataException("KST1 set header is truncated");
        var bodyCount = TakeU16(b, ref pos);
        var routeCount = TakeU16(b, ref pos);
        var kstFlags = TakeU32(b, ref pos);
        var setReserved = TakeU32(b, ref pos);

        if (bodyCount < table.MinBodies || bodyCount > table.MaxBodies) throw new InvalidDataException("KST1 body count must be 1 or 2");
        if (routeCount > table.MaxRoutes) throw new InvalidDataException("KST1 route count exceeds 4096");
        if (kstFlags != 0) throw new InvalidDataException("KST1 set has unknown flags");
        if (setReserved != 0) throw new InvalidDataException("KST1 reserved field must be 0");

        var bindPose = ReadPoseJoints(b, ref pos, own, maxPose, "KST1", "bind pose");
        var totalJoints = BodyBoneNames.Joints + own;
        var bodies = new List<CookedStrandBody>(bodyCount);

        for (var bi = 0; bi < bodyCount; bi++)
        {
            if (b.Length - pos < BodyHeaderSize) throw new InvalidDataException("KST1 body header is truncated");
            var strandCount = TakeU16(b, ref pos);
            var colliderCount = TakeU16(b, ref pos);
            var bodyReserved = TakeU32(b, ref pos);

            if (strandCount < 1 || strandCount > table.MaxStrands) throw new InvalidDataException("KST1 strand count must be between 1 and 76");
            if (colliderCount > table.MaxColliders) throw new InvalidDataException("KST1 collider count exceeds 32");
            if (bodyReserved != 0) throw new InvalidDataException("KST1 body reserved field must be 0");

            IReadOnlyList<CookedPoseJoint> bodyRest = bi == 0
                ? kbnRest
                : ReadPoseJoints(b, ref pos, own, maxPose, "KST1", "female rest pose");
            for (var i = 0; i < own; i++)
            {
                var bind = LocalLength(bindPose[i]);
                var rest = LocalLength(bodyRest[i]);
                // Allow for rounding both positions to float32 after the cook checks 1 mm.
                if (Math.Abs(rest - bind) > 0.001 + Math.Max(bind, rest) / (1 << 23))
                    throw new InvalidDataException("KST1 rest link differs from bind by more than 1 mm");
            }

            var validMask = colliderCount == 32 ? 0xffffffffu : colliderCount == 0 ? 0u : (1u << colliderCount) - 1u;
            var boneOwner = new int[own];
            Array.Fill(boneOwner, -1);

            var strands = new List<CookedStrand>(strandCount);
            var anyBody = false;
            for (var si = 0; si < strandCount; si++)
            {
                if (b.Length - pos < StrandHeader) throw new InvalidDataException("KST1 strand record header is truncated");
                var rootJoint = TakeU16(b, ref pos);
                var tipJoint = TakeU16(b, ref pos);
                var mask = TakeU32(b, ref pos);
                var bodyShapes = TakeU16(b, ref pos);
                var settingsCount = TakeU16(b, ref pos);
                var supportKind = b[pos++];
                var supportIndex = b[pos++];
                var strandReserved = TakeU16(b, ref pos);
                var outX = TakeF32(b, ref pos);
                var outY = TakeF32(b, ref pos);
                var outZ = TakeF32(b, ref pos);

                if (rootJoint < BodyBoneNames.Joints || rootJoint >= totalJoints)
                    throw new InvalidDataException("KST1 strand root joint is not an own bone of this set");
                if (tipJoint < BodyBoneNames.Joints || tipJoint >= totalJoints)
                    throw new InvalidDataException("KST1 strand tip joint is not an own bone of this set");
                if (rootJoint == tipJoint)
                    throw new InvalidDataException("KST1 strand root and tip joint cannot be the same bone");
                if ((mask & ~validMask) != 0)
                    throw new InvalidDataException("KST1 strand collider mask references a collider past collider_count");
                var usesBody = bodyShapes != 0;
                if (usesBody) anyBody = true;
                if (settingsCount < table.SettingsFloats || settingsCount > MaxSettingsFloats)
                    throw new InvalidDataException("KST1 strand settings count is out of range");
                if (strandReserved != 0)
                    throw new InvalidDataException("KST1 strand reserved field must be 0");
                if (supportKind > BoneStrands.SupportBodyShape)
                    throw new InvalidDataException("KST1 strand support kind must be 0, 1 or 2");
                if (supportKind == BoneStrands.SupportNone && supportIndex != 0)
                    throw new InvalidDataException("KST1 strand support index must be 0 when support kind is none");
                if (supportKind == BoneStrands.SupportOwnCollider && supportIndex >= colliderCount)
                    throw new InvalidDataException("KST1 strand support index references a collider past collider_count");
                if (supportKind == BoneStrands.SupportBodyShape)
                {
                    if (!usesBody)
                        throw new InvalidDataException("KST1 strand body support requires body_shapes != 0");
                    if (supportIndex >= table.BodyColliderSlots)
                        throw new InvalidDataException($"KST1 strand body support index must be below {table.BodyColliderSlots}");
                }
                foreach (var v in new[] { outX, outY, outZ })
                    if (!float.IsFinite(v) || MathF.Abs(v) > (float)table.MaxOutwardCoord)
                        throw new InvalidDataException("KST1 strand outward vector is out of range");

                var chain = new List<ushort>();
                var cur = tipJoint;
                var reached = false;
                while (cur >= BodyBoneNames.Joints)
                {
                    chain.Add(cur);
                    if (cur == rootJoint) { reached = true; break; }
                    cur = parents[cur - BodyBoneNames.Joints];
                }
                if (!reached) throw new InvalidDataException("KST1 strand tip is not a descendant of its root along one branch");
                if (chain.Count < table.MinBones || chain.Count > table.MaxBones)
                    throw new InvalidDataException("KST1 strand length must be between 2 and 153 bones");

                foreach (var j in chain)
                {
                    var oi = j - BodyBoneNames.Joints;
                    if (j != rootJoint && ((float)LocalLength(bindPose[oi]) is < 1e-6f or > 10 || (float)LocalLength(bodyRest[oi]) is < 1e-6f or > 10))
                        throw new InvalidDataException("KST1 strand link must measure between 0.000001 and 10 m");
                    if (boneOwner[oi] != -1) throw new InvalidDataException("KST1 two strands share a bone");
                    boneOwner[oi] = si;
                }

                if (b.Length - pos < settingsCount * 4) throw new InvalidDataException("KST1 strand settings are truncated");
                var raw = new float[settingsCount];
                for (var fi = 0; fi < settingsCount; fi++) raw[fi] = TakeF32(b, ref pos);

                var fidx = 0;
                foreach (var spec in table.SettingsOrder)
                {
                    for (var k = 0; k < spec.FloatCount; k++)
                    {
                        var v = raw[fidx++];
                        if (!float.IsFinite(v) || v < (float)spec.Min || v > (float)spec.Max)
                            throw new InvalidDataException($"KST1 strand setting {spec.Name} is out of range");
                    }
                }
                for (var fi = table.SettingsFloats; fi < settingsCount; fi++)
                    if (!float.IsFinite(raw[fi]))
                        throw new InvalidDataException("KST1 extra strand setting is not a finite number");

                strands.Add(new CookedStrand(rootJoint, tipJoint, mask, bodyShapes, settingsCount, supportKind, supportIndex, outX, outY, outZ, raw));
            }

            if (anyBody && colliderCount > table.MaxOwnCollidersWithBody)
                throw new InvalidDataException($"KST1 set uses body shapes and has more than {table.MaxOwnCollidersWithBody} own colliders (the solver's {table.MaxColliders} slots leave {table.BodyColliderSlots} for body shapes)");

            // Carrying strands must precede any strand hanging on one of their bones.
            for (var si = 0; si < strands.Count; si++)
            {
                var anc = parents[strands[si].RootJoint - BodyBoneNames.Joints];
                while (anc >= BodyBoneNames.Joints)
                {
                    var carrier = boneOwner[anc - BodyBoneNames.Joints];
                    if (carrier >= si)
                        throw new InvalidDataException("KST1 strand hangs on a bone of a carrying strand that comes later in the file");
                    anc = parents[anc - BodyBoneNames.Joints];
                }
            }

            if (b.Length - pos < colliderCount * ColliderSize) throw new InvalidDataException("KST1 colliders are truncated");
            var colliders = new List<CookedStrandCollider>(colliderCount);
            for (var ci = 0; ci < colliderCount; ci++)
            {
                var ja = TakeU16(b, ref pos);
                var jb = TakeU16(b, ref pos);
                var ax = TakeF32(b, ref pos);
                var ay = TakeF32(b, ref pos);
                var az = TakeF32(b, ref pos);
                var bx = TakeF32(b, ref pos);
                var by = TakeF32(b, ref pos);
                var bz = TakeF32(b, ref pos);
                var radius = TakeF32(b, ref pos);
                if (ja >= totalJoints || jb >= totalJoints) throw new InvalidDataException("KST1 collider joint is out of range");
                foreach (var v in new[] { ax, ay, az, bx, by, bz })
                    if (!float.IsFinite(v) || MathF.Abs(v) > (float)table.MaxColliderCoord)
                        throw new InvalidDataException("KST1 collider endpoint is out of range");
                if (!float.IsFinite(radius) || radius < (float)table.MinColliderRadius || radius > (float)table.MaxColliderRadius)
                    throw new InvalidDataException("KST1 collider radius is out of range");
                colliders.Add(new CookedStrandCollider(ja, jb, ax, ay, az, bx, by, bz, radius));
            }

            // Active custom colliders used by strand si must not attach to a bone owned by (or below) strand si or any later strand.
            for (var si = 0; si < strands.Count; si++)
            {
                var mask = strands[si].ColliderMask;
                if (strands[si].SupportKind == BoneStrands.SupportOwnCollider)
                    mask |= 1u << strands[si].SupportIndex;
                for (var ci = 0; ci < colliders.Count; ci++)
                {
                    if ((mask & (1u << ci)) == 0) continue;
                    foreach (var j in new[] { colliders[ci].JointA, colliders[ci].JointB })
                    {
                        var anc = j;
                        while (anc >= BodyBoneNames.Joints)
                        {
                            var carrier = boneOwner[anc - BodyBoneNames.Joints];
                            if (carrier >= si)
                                throw new InvalidDataException("KST1 strand collider attaches to a bone of the same or a later strand");
                            anc = parents[anc - BodyBoneNames.Joints];
                        }
                    }
                }
            }

            bodies.Add(new CookedStrandBody(bodyRest, strands, colliders));
        }

        var routes = ReadRoutes(b, ref pos, routeCount, "KST1");
        if (pos != b.Length) throw new InvalidDataException("KST1 payload has unread trailing bytes");

        var set = new CookedBoneSet(bones, swinging, number, HasStrands: true, bindPose, bodies, routes);
        return rigAt < 0 ? set : ReadRig(whole, rigAt, parents, set, kbnRest);
    }

    private static bool IsRig(byte[] b, int at) => b.Length - at >= 4 && b.AsSpan(at, 4).SequenceEqual("KRG1"u8);

    private static List<CookedStrandRoute> ReadRoutes(byte[] b, ref int pos, int count, string tag)
    {
        if (b.Length - pos < (long)count * RouteSize) throw new InvalidDataException($"{tag} routes are truncated");
        var routes = new List<CookedStrandRoute>(count);
        var seen = new HashSet<Guid>();
        for (var i = 0; i < count; i++)
        {
            var at = pos;
            var src = TakeGuid(b, ref pos);
            var comp = TakeGuid(b, ref pos);
            if (src == Guid.Empty) throw new InvalidDataException($"{tag} route source GUID is zero");
            if (comp == Guid.Empty) throw new InvalidDataException($"{tag} route companion GUID is zero");
            if (src == comp) throw new InvalidDataException($"{tag} route source and companion GUIDs are equal");
            if (!seen.Add(src)) throw new InvalidDataException($"{tag} route source GUID is duplicated");
            if (tag == "KRG1" && i > 0 && b.AsSpan(at, 16).SequenceCompareTo(b.AsSpan(at - RouteSize, 16)) < 0)
                throw new InvalidDataException("KRG1 routes are not in the order of their source GUIDs");
            routes.Add(new CookedStrandRoute(src, comp));
        }
        return routes;
    }

    /// <summary>The <c>KRG1</c> from its tag at <paramref name="pos"/> to the end of the file. <paramref name="set"/> is what came before it: a plain set, or one with
    /// a <c>KST1</c>, whose bind pose, rests and routes are the set's.</summary>
    private static CookedBoneSet ReadRig(byte[] b, int pos, ushort[] parents, CookedBoneSet set, IReadOnlyList<CookedPoseJoint> kbnRest)
    {
        var own = set.Bones.Count;
        if (b.Length - pos < ExtHeader) throw new InvalidDataException("KRG1 rig block header is truncated");
        pos += 4;
        if (TakeU16(b, ref pos) != BoneRig.Format) throw new InvalidDataException("KRG1 rig block version is not 1");
        if (TakeU16(b, ref pos) != BoneRig.SpringSolver) throw new InvalidDataException("KRG1 spring motion version is not 1");
        if (TakeU32(b, ref pos) != b.Length - pos) throw new InvalidDataException("KRG1 payload length does not match the end of the file");

        if (b.Length - pos < RigHeaderSize) throw new InvalidDataException("KRG1 set header is truncated");
        var bodyCount = TakeU16(b, ref pos);
        var reserved = (uint)TakeU16(b, ref pos);
        var flags = TakeU32(b, ref pos);
        var routeCount = TakeU32(b, ref pos);
        reserved |= TakeU32(b, ref pos);
        if (bodyCount is < 1 or > 2) throw new InvalidDataException("KRG1 body count must be 1 or 2");
        if (reserved != 0) throw new InvalidDataException("KRG1 reserved field must be 0");
        if ((flags & ~(BoneRig.HasRests | BoneRig.FollowsSprings)) != 0) throw new InvalidDataException("KRG1 set has unknown flags");
        if (routeCount > BoneRig.MaxRoutes) throw new InvalidDataException($"KRG1 route count exceeds {BoneRig.MaxRoutes}");
        var hasRests = (flags & BoneRig.HasRests) != 0;
        if (set.HasStrands)
        {
            if (hasRests) throw new InvalidDataException("KRG1 has rests of its own beside KST1's");
            if (routeCount != 0) throw new InvalidDataException("KRG1 has routes of its own beside KST1's");
            if (bodyCount != set.Bodies.Count) throw new InvalidDataException("KRG1 and KST1 have different body counts");
        }
        else if (!hasRests) throw new InvalidDataException("KRG1 without KST1 must have the bind pose and the rests");

        var padded = (own + 3) / 4 * 4;
        if (b.Length - pos < padded) throw new InvalidDataException("KRG1 bone flags are truncated");
        var boneFlags = b.AsSpan(pos, own).ToArray();
        if (boneFlags.Any(f => (f & ~(BoneRig.Follows | BoneRig.CanAdjust)) != 0)) throw new InvalidDataException("KRG1 bone has unknown flags");
        if (b.AsSpan(pos + own, padded - own).ContainsAnyExcept((byte)0)) throw new InvalidDataException("KRG1 padding after the bone flags must be 0");
        pos += padded;

        var bind = set.Bind;
        IReadOnlyList<CookedStrandBody> bodies = set.Bodies;
        if (hasRests)
        {
            var maxPose = (float)BoneStrands.Table.MaxPoseCoord;
            bind = ReadPoseJoints(b, ref pos, own, maxPose, "KRG1", "bind pose");
            bodies = bodyCount == 1 ? [new(kbnRest, [], [])]
                : [new(kbnRest, [], []), new(ReadPoseJoints(b, ref pos, own, maxPose, "KRG1", "female rest pose"), [], [])];
            if (bind.Concat(bodies.SelectMany(x => x.Rest)).Any(j => MathF.Abs(j.PosX) > 100 || MathF.Abs(j.PosY) > 100 || MathF.Abs(j.PosZ) > 100))
                throw new InvalidDataException("KRG1 local joint position exceeds 100 m");
        }
        bodies = [.. bodies.Select(x => x with { Springs = ReadSprings(b, ref pos, parents, x) })];

        var routes = set.Routes;
        if (!set.HasStrands) routes = ReadRoutes(b, ref pos, (int)routeCount, "KRG1");
        string? follows = null;
        if ((flags & BoneRig.FollowsSprings) != 0)
        {
            if (b.Length - pos < 2) throw new InvalidDataException("KRG1 name of the set it follows is truncated");
            var length = TakeU16(b, ref pos);
            var room = (length + 2 + 3) / 4 * 4 - 2;
            if (length == 0) throw new InvalidDataException("KRG1 name of the set it follows is empty");
            if (b.Length - pos < room) throw new InvalidDataException("KRG1 name of the set it follows is truncated");
            follows = Encoding.UTF8.GetString(b, pos, length);
            if (b.AsSpan(pos + length, room - length).ContainsAnyExcept((byte)0)) throw new InvalidDataException("KRG1 padding after the name of the set it follows must be 0");
            pos += room;
        }
        if (pos != b.Length) throw new InvalidDataException("KRG1 payload has unread trailing bytes");
        return set with { Bind = bind, Bodies = bodies, Routes = routes, BoneFlags = boneFlags, FollowSprings = follows };
    }

    private static List<CookedSpring> ReadSprings(byte[] b, ref int pos, ushort[] parents, CookedStrandBody body)
    {
        if (b.Length - pos < 4) throw new InvalidDataException("KRG1 body header is truncated");
        var count = TakeU16(b, ref pos);
        if (TakeU16(b, ref pos) != 0) throw new InvalidDataException("KRG1 body reserved field must be 0");
        if (count > parents.Length) throw new InvalidDataException("KRG1 body has more springs than the set has bones");
        var inStrand = new HashSet<int>();
        foreach (var strand in body.Strands)
            for (int at = strand.TipJoint; inStrand.Add(at) && at != strand.RootJoint; at = parents[at - BodyBoneNames.Joints]) { }
        var springs = new List<CookedSpring>(count);
        for (var i = 0; i < count; i++)
        {
            if (b.Length - pos < SpringHeaderSize) throw new InvalidDataException("KRG1 spring record header is truncated");
            var joint = TakeU16(b, ref pos);
            var floats = TakeU16(b, ref pos);
            var flags = TakeU32(b, ref pos);
            if (joint < BodyBoneNames.Joints || joint >= BodyBoneNames.Joints + parents.Length) throw new InvalidDataException("KRG1 spring joint is not an own bone of this set");
            if (i > 0 && joint == springs[^1].Joint) throw new InvalidDataException("KRG1 two springs move the same bone");
            if (i > 0 && joint < springs[^1].Joint) throw new InvalidDataException("KRG1 springs are not in the order of their joints");
            if (inStrand.Contains(joint)) throw new InvalidDataException("KRG1 spring moves a strand's bone");
            if (floats < BoneRig.SettingsFloats || floats > BoneRig.MaxSettingsFloats) throw new InvalidDataException("KRG1 spring settings count is out of range");
            if ((flags & ~1u) != 0) throw new InvalidDataException("KRG1 spring has unknown flags");
            if (b.Length - pos < floats * 4) throw new InvalidDataException("KRG1 spring settings are truncated");
            var raw = new float[floats];
            for (var f = 0; f < floats; f++) raw[f] = TakeF32(b, ref pos);
            var n = 0;
            foreach (var spec in BoneRig.Settings)
                for (var k = 0; k < spec.FloatCount; k++, n++)
                    if (!(raw[n] >= (float)spec.Min && raw[n] <= (float)spec.Max))
                        throw new InvalidDataException($"KRG1 spring setting {spec.Name} is out of range");
            var turn = raw[n] * raw[n] + raw[n + 1] * raw[n + 1] + raw[n + 2] * raw[n + 2] + raw[n + 3] * raw[n + 3];
            if (!(turn is >= 0.999f and <= 1.001f)) throw new InvalidDataException("KRG1 spring frame is not a turn of length 1");
            if (raw.Any(f => !float.IsFinite(f))) throw new InvalidDataException("KRG1 extra spring setting is not a finite number");
            springs.Add(new CookedSpring(joint, (flags & 1) != 0, raw[..BoneRig.SettingsFloats]));
        }
        return springs;
    }

    private static double LocalLength(CookedPoseJoint joint)
    {
        double x = joint.PosX, y = joint.PosY, z = joint.PosZ;
        if (Math.Abs(x) > 100 || Math.Abs(y) > 100 || Math.Abs(z) > 100)
            throw new InvalidDataException("KST1 local joint position exceeds 100 m");
        return Math.Sqrt(x * x + y * y + z * z);
    }

    private static CookedPoseJoint NormalizePose(float rx, float ry, float rz, float rw, float px, float py, float pz, float maxPose, string tag)
    {
        foreach (var v in new[] { rx, ry, rz, rw, px, py, pz })
            if (!float.IsFinite(v) || MathF.Abs(v) > maxPose)
                throw new InvalidDataException($"{tag} pose joint value is not a usable number");
        var norm2 = rx * rx + ry * ry + rz * rz + rw * rw;
        if (norm2 < 0.25f) throw new InvalidDataException($"{tag} pose joint turn has no direction");
        var inv = 1f / MathF.Sqrt(norm2);
        return new CookedPoseJoint(rx * inv, ry * inv, rz * inv, rw * inv, px, py, pz);
    }

    private static List<CookedPoseJoint> ReadPoseJoints(byte[] b, ref int pos, int own, float maxPose, string tag, string pose)
    {
        if (b.Length - pos < own * PoseJointSize) throw new InvalidDataException($"{tag} {pose} is truncated");
        var list = new List<CookedPoseJoint>(own);
        for (var i = 0; i < own; i++)
        {
            var rx = TakeF32(b, ref pos);
            var ry = TakeF32(b, ref pos);
            var rz = TakeF32(b, ref pos);
            var rw = TakeF32(b, ref pos);
            var px = TakeF32(b, ref pos);
            var py = TakeF32(b, ref pos);
            var pz = TakeF32(b, ref pos);
            list.Add(NormalizePose(rx, ry, rz, rw, px, py, pz, maxPose, tag));
        }
        return list;
    }

    /// <summary><c>KBC1</c>: the joints the clip has tracks for, its length, and whether it moves the player's bones, the set's, or both.</summary>
    public static (IReadOnlyList<int> Joints, float Seconds, bool Player, bool Own) Clip(byte[] b)
    {
        if (b.Length < ClipHeader || !b.AsSpan(0, 4).SequenceEqual("KBC1"u8) || U16(b, 4) != 1)
            throw new InvalidDataException("not a bone clip of this version");
        int tracks = U16(b, 10), flags = U16(b, 14);
        var seconds = BinaryPrimitives.ReadSingleLittleEndian(b.AsSpan(16));
        if (ClipHeader + tracks * ClipTrack > b.Length || !float.IsFinite(seconds) || seconds < 0) throw new InvalidDataException("cut off");
        var joints = Enumerable.Range(0, tracks).Select(i => (int)U16(b, ClipHeader + i * ClipTrack)).ToArray();
        return (joints, seconds, (flags & 2) != 0, (flags & 4) != 0);
    }

    private static ushort U16(byte[] b, int at) => BinaryPrimitives.ReadUInt16LittleEndian(b.AsSpan(at));
    private static ushort TakeU16(byte[] b, ref int pos) { var v = BinaryPrimitives.ReadUInt16LittleEndian(b.AsSpan(pos)); pos += 2; return v; }
    private static uint TakeU32(byte[] b, ref int pos) { var v = BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(pos)); pos += 4; return v; }
    private static float TakeF32(byte[] b, ref int pos) { var v = BinaryPrimitives.ReadSingleLittleEndian(b.AsSpan(pos)); pos += 4; return v; }
    private static Guid TakeGuid(byte[] b, ref int pos) { var v = new Guid(b.AsSpan(pos, 16)); pos += 16; return v; }
}
