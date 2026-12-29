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

/// <summary>One body's resting pose, strands and custom colliders inside a <c>KST1</c> set.</summary>
internal sealed record CookedStrandBody(
    IReadOnlyList<CookedPoseJoint> Rest,
    IReadOnlyList<CookedStrand> Strands,
    IReadOnlyList<CookedStrandCollider> Colliders);

/// <summary>Parsed <c>KST1</c> source-to-companion model GUID route.</summary>
internal sealed record CookedStrandRoute(Guid Source, Guid Companion);

/// <summary>Parsed <c>.kbones</c> (<c>KBN1</c> plus optional <c>KST1</c> strand extension).</summary>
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

    /// <summary>Body 1 (female) when <paramref name="female"/> is true and present, else body 0.</summary>
    public CookedStrandBody Body(bool female) => Bodies.Count == 0 ? EmptyBody : (female && Bodies.Count > 1 ? Bodies[1] : Bodies[0]);

    public IReadOnlyList<CookedStrand> Strands => Body(false).Strands;
    public IReadOnlyList<CookedStrandCollider> Colliders => Body(false).Colliders;
}

/// <summary>The cooked files, as far as the managed side reads them.</summary>
internal static class BoneCooked
{
    // kiln-game-value: not a game value: Kiln's own .kbones (KBN1+KST1) and .kbclip (KBC1) binary record sizes
    private const int SetHeader = 48, SetBone = 48, ClipHeader = 36, ClipTrack = 12;
    // kiln-game-value: not a game value: KST1 block header, set header, pose joint (28 B), body header (8 B), strand header (28 B), collider and route byte sizes
    private const int ExtHeader = 12, SetBodyHeader = 12, PoseJointSize = 28, BodyHeaderSize = 8, StrandHeader = 28, ColliderSize = 32, RouteSize = 32, MaxSettingsFloats = 256;

    /// <summary><c>KBN1</c> (+ optional <c>KST1</c>): the own bones in order (their joint numbers are 102 on), which of them swing, and the set's number.</summary>
    public static (IReadOnlyList<string> Bones, IReadOnlySet<string> Swinging, uint Number) Set(byte[] b)
    {
        var parsed = ReadSet(b);
        return (parsed.Bones, parsed.Swinging, parsed.Number);
    }

    /// <summary>Parses and validates a <c>KBN1</c> file including any optional trailing <c>KST1</c> strand block.</summary>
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

        var hasStrands = namesEnd != b.Length;
        if (hasStrands && ((setFlags & 1) != 0 || swinging.Count > 0))
            throw new InvalidDataException("a bone set cannot use both swing and strands");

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
            kbnRest.Add(NormalizePose(rx, ry, rz, rw, px, py, pz, maxPose));
            for (var axis = 0; axis < 3; axis++)
            {
                var scale = TakeF32(b, ref posePos);
                if (!float.IsFinite(scale) || MathF.Abs(scale) > maxPose || (hasStrands && scale != 1))
                    throw new InvalidDataException("invalid bone rest scale");
            }
        }

        if (!hasStrands)
            return new CookedBoneSet(bones, swinging, number, HasStrands: false, [], [], []);

        var pos = namesEnd;
        if (b.Length - pos < ExtHeader) throw new InvalidDataException("KST1 strand block header is truncated");
        if (!b.AsSpan(pos, 4).SequenceEqual("KST1"u8))
            throw new InvalidDataException("unknown trailing data after bone names (expected KST1)");
        pos += 4;
        var extVer = TakeU16(b, ref pos);
        var solverVer = TakeU16(b, ref pos);
        var payloadLen = TakeU32(b, ref pos);
        if (extVer != table.Format) throw new InvalidDataException("KST1 strand block version is not 1");
        if (solverVer != table.SolverVersion) throw new InvalidDataException("KST1 solver motion version is not 1");
        if ((long)payloadLen != b.Length - pos) throw new InvalidDataException("KST1 payload length does not match the end of the file");

        if (b.Length - pos < SetBodyHeader) throw new InvalidDataException("KST1 set header is truncated");
        var bodyCount = TakeU16(b, ref pos);
        var routeCount = TakeU16(b, ref pos);
        var kstFlags = TakeU32(b, ref pos);
        var setReserved = TakeU32(b, ref pos);

        if (bodyCount < table.MinBodies || bodyCount > table.MaxBodies) throw new InvalidDataException("KST1 body count must be 1 or 2");
        if (routeCount > table.MaxRoutes) throw new InvalidDataException("KST1 route count exceeds 4096");
        if (kstFlags != 0) throw new InvalidDataException("KST1 set has unknown flags");
        if (setReserved != 0) throw new InvalidDataException("KST1 reserved field must be 0");

        var bindPose = ReadPoseJoints(b, ref pos, own, maxPose, "KST1 bind pose is truncated");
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
                : ReadPoseJoints(b, ref pos, own, maxPose, "KST1 female rest pose is truncated");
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
                    if (supportIndex < table.KnownBodyShapes && (bodyShapes & (1u << supportIndex)) == 0)
                        throw new InvalidDataException("KST1 strand support is excluded by body_shapes");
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

        if (b.Length - pos < routeCount * RouteSize) throw new InvalidDataException("KST1 routes are truncated");
        var routes = new List<CookedStrandRoute>(routeCount);
        var seenSources = new HashSet<Guid>();
        for (var ri = 0; ri < routeCount; ri++)
        {
            var src = TakeGuid(b, ref pos);
            var comp = TakeGuid(b, ref pos);
            if (src == Guid.Empty) throw new InvalidDataException("KST1 route source GUID is zero");
            if (comp == Guid.Empty) throw new InvalidDataException("KST1 route companion GUID is zero");
            if (src == comp) throw new InvalidDataException("KST1 route source and companion GUIDs are equal");
            if (!seenSources.Add(src)) throw new InvalidDataException("KST1 route source GUID is duplicated");
            routes.Add(new CookedStrandRoute(src, comp));
        }

        if (pos != b.Length) throw new InvalidDataException("KST1 payload has unread trailing bytes");

        return new CookedBoneSet(bones, swinging, number, HasStrands: true, bindPose, bodies, routes);
    }

    private static double LocalLength(CookedPoseJoint joint)
    {
        double x = joint.PosX, y = joint.PosY, z = joint.PosZ;
        if (Math.Abs(x) > 100 || Math.Abs(y) > 100 || Math.Abs(z) > 100)
            throw new InvalidDataException("KST1 local joint position exceeds 100 m");
        return Math.Sqrt(x * x + y * y + z * z);
    }

    private static CookedPoseJoint NormalizePose(float rx, float ry, float rz, float rw, float px, float py, float pz, float maxPose)
    {
        foreach (var v in new[] { rx, ry, rz, rw, px, py, pz })
            if (!float.IsFinite(v) || MathF.Abs(v) > maxPose)
                throw new InvalidDataException("KST1 pose joint value is not a usable number");
        var norm2 = rx * rx + ry * ry + rz * rz + rw * rw;
        if (norm2 < 0.25f) throw new InvalidDataException("KST1 pose joint turn has no direction");
        var inv = 1f / MathF.Sqrt(norm2);
        return new CookedPoseJoint(rx * inv, ry * inv, rz * inv, rw * inv, px, py, pz);
    }

    private static List<CookedPoseJoint> ReadPoseJoints(byte[] b, ref int pos, int own, float maxPose, string truncatedMsg)
    {
        if (b.Length - pos < own * PoseJointSize) throw new InvalidDataException(truncatedMsg);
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
            list.Add(NormalizePose(rx, ry, rz, rw, px, py, pz, maxPose));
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
