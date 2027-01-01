// SPDX-License-Identifier: MIT
// Native interop for kiln.internal.own_bones v1 (native/core/abi/services/kiln_own_bones.h): the sink for the bones of
// mods' own sets. It reads the cooked files and hands them over, passes on what each character plays, which bones code
// turns and which ones a character's look adjusts (in the world and in the game's previews), how strongly bones spring, and
// reads where a bone is. own_pose.cpp makes and fills the poses.
using System.Numerics;
using System.Runtime.InteropServices;
using System.Text;

namespace Kiln;

internal sealed unsafe class OwnBonesNative : IBoneSink, IOwnShapeSink, ISpringSink
{
    public const string Service = "kiln.internal.own_bones";
    public const uint Version = 1;
    public const int Ok = 0;
    private const int InvalidArgument = 1;
    internal const long MaxFileBytes = 32 * 1024 * 1024;

    /// <summary>The player character's skeleton (ModelHierarchyResource), 102 joints.</summary>
    private static readonly Guid PlayerSkeleton = new("87b29df6-6518-43ef-9298-e3f85a6204b9");
    private const int PlayerJoints = 102;

    /// <summary>KilnOwnBonesFile (32 B).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct FileRow
    {
        public uint Number;
        public uint Size;
        public byte* Bytes;
        public byte* Name;  // UTF-8, for the log
        public ulong NameLength;
    }

    /// <summary>KilnOwnBonesClip (48 B).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct ClipRow
    {
        public uint Clip;
        public int Order;
        public float Weight, Speed, Place, FadeIn, FadeOut;
        public uint Reserved;
        public long StartMs, EndMs;
    }

    /// <summary>KilnOwnBonesTurn (56 B).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct TurnRow
    {
        public uint Set;
        public ushort Joint, Flags;
        public int Order;
        public float Weight;
        public Quaternion Turn;
        public Vector3 Offset, Scale;
    }

    /// <summary>KilnOwnBonesDrawn (88 B).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct DrawnRow
    {
        public uint Size, Reserved;
        public double X, Y, Z;
        public Quaternion Rotation;
        public Vector3 LocalPosition;
        public Quaternion LocalRotation;
        public Vector3 LocalScale;
    }

    /// <summary>KilnOwnBonesRestJoint (40 B).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct RestJointRow
    {
        public Quaternion Orientation;
        public Vector3 Position;
        public Vector3 Scale;
    }

    /// <summary>KilnOwnBonesShape (48 B).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct ShapeRow
    {
        public uint Set;
        public ushort Joint, Reserved;
        public Quaternion Turn;
        public Vector3 Offset, Scale;
    }

    /// <summary>KilnOwnBonesTuning (32 B).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct TuningRow
    {
        public ushort Joint, Reserved;  // joint 0: the whole set
        public float Strength, Stiffness, Damping, Gravity, Inertia, Tilt, Squash;
    }

    /// <summary>KilnOwnBonesApi v1 (72 B base; 80 B with SetPlayerRest; 104 B with the shapes and the spring strength; 112 B with the
    /// springs' tuning).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct Table
    {
        // kiln-game-value: not a game value: KilnOwnBonesApi v1 initial table size (bytes)
        public const uint V1BaseSize = 72;
        public ServiceHeader Header;
        public delegate* unmanaged[Cdecl]<ulong, FileRow*, uint, uint, int> SetSets;
        public delegate* unmanaged[Cdecl]<ulong, FileRow*, uint, uint, int> SetClips;
        public delegate* unmanaged[Cdecl]<ulong, ushort*, uint, int> SetPlayerSkeleton;
        public delegate* unmanaged[Cdecl]<ulong, uint, ClipRow*, uint, uint, int> SetPlaying;
        public delegate* unmanaged[Cdecl]<ulong, uint, TurnRow*, uint, uint, int> SetTurns;
        public delegate* unmanaged[Cdecl]<uint, uint, uint, DrawnRow*, int> Drawn;
        public delegate* unmanaged[Cdecl]<ulong, int> ClearOwner;
        public delegate* unmanaged[Cdecl]<void*, int> Status;
        // Appended after v1's initial 72-byte table: read only when Header.Size >= RestSize.
        public delegate* unmanaged[Cdecl]<ulong, RestJointRow*, uint, uint, int> SetPlayerRest;
        // Since 0.2.0-dev.33.46, together: read only when Header.Size >= ShapesSize.
        public delegate* unmanaged[Cdecl]<ulong, uint, ShapeRow*, uint, uint, int> SetShapes;
        public delegate* unmanaged[Cdecl]<ulong, int, ShapeRow*, uint, uint, int> SetPreviewShapes;
        public delegate* unmanaged[Cdecl]<ulong, uint, float, int> SetSpringStrength;
        // Since 1.1.2: read only when Header.Size >= TuningSize.
        public delegate* unmanaged[Cdecl]<ulong, uint, TuningRow*, uint, uint, int> SetSpringTuning;
    }

    // kiln-game-value: not a game value: KilnOwnBonesApi v1 table sizes with set_player_rest, with the shapes, and with set_spring_tuning (bytes)
    internal const uint RestSize = 80, ShapesSize = 104, TuningSize = 112;

    /// <summary>The save slot that stands for the figure of the editor, the barber, the inventory and the dye window.</summary>
    internal const int Figure = -1;

    private static readonly OwnBonesNative Instance = new(null);
    private readonly Table* _given;  // tests give their own
    private Table* _found;
    private bool _looked;
    private readonly object _gate = new();
    private ulong _owner;
    private IReadOnlyList<BoneSetFile> _sets = [];
    private IReadOnlyList<BoneClipFile> _clips = [];
    private bool _skeletonSent;
    private bool _restSent;
    private bool _restWarned;
    private bool _usesRest;
    private readonly Dictionary<int, OwnBoneRow[]> _previews = [];  // by save slot, as asked for: a set that isn't here yet too
    private readonly Dictionary<uint, float> _strengths = [];
    private readonly Dictionary<uint, IReadOnlyList<SpringTuningRow>> _tunings = [];
    private long _retryRestAt = long.MaxValue;

    static OwnBonesNative() => ServiceCaps.WhenFound(Service, () => Instance.Found());

    internal OwnBonesNative(Table* table) => _given = table;

    /// <summary>Called as kiln.visuals starts: from here on the bones of mods' sets go to native. A dedicated server
    /// poses nothing.</summary>
    internal static void EnsureStarted()
    {
        if (Client.Available && !Client.IsClient) return;
        BoneSinks.Own = Instance;
        BoneSinks.Shapes = Instance;
        BoneSinks.Springs = Instance;
        SpringStrengths.TellAll();
    }

    /// <summary>The own bones of the figure in the game's own character preview (none: as their mods made them).</summary>
    internal static void ShowInPreview(OwnBoneRow[] rows) => Instance.Preview(Figure, rows);

    /// <summary>The own bones of one figure of the main menu's character list.</summary>
    internal static void ShowInPreviewSlot(ushort saveSlot, OwnBoneRow[] rows) => Instance.Preview(saveSlot, rows);

    /// <summary>Clears every figure of the main menu's character list.</summary>
    internal static void ClearPreviewSlots() => Instance.ClearSlots();

    private Table* T
    {
        get
        {
            if (_given != null) return _given;
            if (!_looked)
            {
                // Get<T> itself checks sizeof(T). Only the original prefix is mandatory.
                var t = (Table*)Services.Get<ServiceHeader>(Service, Version);
                _found = t != null && t->Header.Version >= Version && t->Header.Size >= Table.V1BaseSize ? t : null;
                _looked = true;
            }
            return _found;
        }
    }

    private static bool HasPlayerRest(Table* t) =>
        t != null && t->Header.Size >= RestSize && t->SetPlayerRest != null;

    private static bool HasShapes(Table* t) => t != null && t->Header.Size >= ShapesSize && t->SetShapes != null &&
        t->SetPreviewShapes != null && t->SetSpringStrength != null;

    private static bool HasTuning(Table* t) => HasShapes(t) && t->Header.Size >= TuningSize && t->SetSpringTuning != null;

    private ulong Owner => _owner != 0 ? _owner : _owner = Backend.Current.OwnerCreate("kiln.visuals.bones");

    // The service's table came after the first look: what was given meanwhile is given now.
    private void Found()
    {
        lock (_gate)
        {
            _looked = false;
            _skeletonSent = false;
            _restSent = false;
            _restWarned = false;
            SendSkeleton();
            SendSets();
            SayStrands();
            SendClips();
            SendKept();
        }
        OwnBoneShapeSync.GiveAgain();
    }

    public void Sets(IReadOnlyList<BoneSetFile> sets)
    {
        lock (_gate)
        {
            _sets = sets;
            _usesRest = sets.Any(s => BoneCatalog.FindSet(s.Set)?.Strands is { Count: > 0 } || OwnBoneFiles.HasRig(s.Path));
            SendSkeleton();
            SendSets();
            SayStrands();
            SendKept();
        }
    }

    public void Clips(IReadOnlyList<BoneClipFile> clips)
    {
        lock (_gate)
        {
            _clips = clips;
            SendClips();
        }
    }

    public void Playing(uint entity, IReadOnlyList<BoneClipRow> rows)
    {
        var t = T;
        if (t == null || entity == 0) return;
        var native = new ClipRow[rows.Count];
        for (var i = 0; i < native.Length; i++)
        {
            var r = rows[i];
            native[i] = new ClipRow
            {
                Clip = r.Clip, Order = r.Order, Weight = r.Weight, Speed = r.Speed, Place = r.Place, FadeIn = r.FadeIn,
                FadeOut = r.FadeOut, StartMs = r.StartMs, EndMs = r.EndMs,
            };
        }
        fixed (ClipRow* p = native)
            if (t->SetPlaying(Owner, entity, p, (uint)native.Length, (uint)sizeof(ClipRow)) == InvalidArgument)
                Refused("clips", entity, rows.Select(r => BoneCatalog.FindClip(r.Clip)?.Full ?? $"number {r.Clip}"));
    }

    public void Turns(uint entity, IReadOnlyList<BoneTurnRow> rows)
    {
        var t = T;
        if (t == null || entity == 0) return;
        // set 0: the player's own bones, which the other sink turns
        var kept = rows.Where(r => r.Set != 0).OrderBy(r => r.Order).ToList();
        var native = new TurnRow[kept.Count];
        for (var i = 0; i < native.Length; i++)
        {
            var r = kept[i];
            native[i] = new TurnRow
            {
                Set = r.Set, Joint = r.Joint, Flags = r.Flags, Order = r.Order, Weight = r.Weight, Turn = r.Turn,
                Offset = r.Offset, Scale = r.Scale,
            };
        }
        fixed (TurnRow* p = native)
            if (t->SetTurns(Owner, entity, p, (uint)native.Length, (uint)sizeof(TurnRow)) == InvalidArgument)
                Refused("turned bones", entity, kept.Select(r => $"{BoneCatalog.FindSet(r.Set)?.Full ?? $"number {r.Set}"} bone {r.Joint}"));
    }

    public void Shapes(uint entity, IReadOnlyList<OwnBoneRow> rows)
    {
        var t = T;
        if (t == null || entity == 0 || !CanShape(t, rows.Count)) return;
        BoneRuntime.TellFiles();   // the sets first: a row names one
        var native = Native(rows);
        fixed (ShapeRow* p = native)
            if (t->SetShapes(Owner, entity, p, (uint)native.Length, (uint)sizeof(ShapeRow)) == InvalidArgument)
                Refused("adjusted bones", entity, rows.Select(Name));
    }

    internal void Preview(int slot, OwnBoneRow[] rows)
    {
        if (rows.Length != 0) BoneRuntime.TellFiles();   // outside the gate: it tells this sink the sets, also in the menu
        lock (_gate)
        {
            if (rows.Length == 0 && !_previews.Remove(slot)) return;
            if (rows.Length != 0) _previews[slot] = rows;
            SendPreview(slot, rows);
        }
    }

    internal void ClearSlots()
    {
        lock (_gate)
            foreach (var slot in _previews.Keys.Where(static s => s != Figure).ToList())
            {
                SendPreview(slot, []);
                _previews.Remove(slot);
            }
    }

    public void Strength(uint set, float strength)
    {
        lock (_gate)
        {
            _strengths[set] = strength;
            var t = T;
            if (HasShapes(t)) t->SetSpringStrength(Owner, set, strength);
        }
    }

    public void Tuning(uint set, IReadOnlyList<SpringTuningRow> rows)
    {
        lock (_gate)
        {
            if (rows.Count == 0) _tunings.Remove(set);
            else _tunings[set] = rows;
            SendTuning(set, rows);
        }
    }

    private bool _tuningMissed;

    private void SendTuning(uint set, IReadOnlyList<SpringTuningRow> rows)
    {
        var t = T;
        if (t == null) return;
        if (!HasTuning(t))
        {
            if (rows.Count == 0 || _tuningMissed) return;
            _tuningMissed = true;
            Backend.Current.Log(0, LogLevel.Info, "visuals: bones: springs move as their mods made them here, and only how strongly can be changed: " +
                "native kiln.visuals can't tune them (an older core or another game build)");
            return;
        }
        var native = new TuningRow[rows.Count];
        for (var i = 0; i < native.Length; i++)
        {
            var by = rows[i].By;
            native[i] = new TuningRow
            {
                Joint = rows[i].Joint, Strength = by.Strength, Stiffness = by.Stiffness, Damping = by.Damping, Gravity = by.GravityScale,
                Inertia = by.Inertia, Tilt = by.Tilt, Squash = by.Squash,
            };
        }
        fixed (TuningRow* p = native)
            if (t->SetSpringTuning(Owner, set, p, (uint)native.Length, (uint)sizeof(TuningRow)) == InvalidArgument)
                Warn($"the springs of {BoneCatalog.FindSet(set)?.Full ?? $"number {set}"} could not be tuned");
    }

    // Under _gate: what doesn't come again by itself, after native's table or the sets came.
    private void SendKept()
    {
        var t = T;
        if (!HasShapes(t)) return;
        foreach (var (slot, rows) in _previews) SendPreview(slot, rows);
        foreach (var (set, strength) in _strengths) t->SetSpringStrength(Owner, set, strength);
        foreach (var (set, rows) in _tunings) SendTuning(set, rows);
    }

    private void SendPreview(int slot, OwnBoneRow[] rows)
    {
        var t = T;
        if (t == null || !CanShape(t, rows.Length)) return;
        var native = Native(rows);
        fixed (ShapeRow* p = native)
            if (t->SetPreviewShapes(Owner, slot, p, (uint)native.Length, (uint)sizeof(ShapeRow)) == InvalidArgument)
                Warn($"the adjusted bones of a character preview are not drawn: {string.Join(", ", rows.Select(Name).Take(8))}");
    }

    private bool _shapesMissed;

    private bool CanShape(Table* t, int rows)
    {
        if (HasShapes(t)) return true;
        if (rows != 0 && !_shapesMissed)
        {
            _shapesMissed = true;
            Backend.Current.Log(0, LogLevel.Info, "visuals: bones: what looks change about mods' bones is not drawn here: native kiln.visuals " +
                "can't do it (an older core or another game build)");
        }
        return false;
    }

    // Native takes a list whole or not at all: a row it would refuse stays here. That is one of a set this game doesn't have (its rows
    // come again when the catalogue changes), and one of a bone this game's version of the set doesn't have.
    private static ShapeRow[] Native(IReadOnlyList<OwnBoneRow> rows) =>
    [
        .. rows.Where(static r => r.Valid && BoneCatalog.FindSet(r.Set) is { Cooked.Length: > 0 } set && r.Joint < PlayerJoints + set.Joints.Count)
            .Select(static r => new ShapeRow { Set = r.Set, Joint = r.Joint, Turn = r.Turn, Offset = r.Offset, Scale = r.Scale }),
    ];

    private static string Name(OwnBoneRow r) => $"{BoneCatalog.FindSet(r.Set)?.Full ?? $"number {r.Set}"} bone {r.Joint}";

    public bool Drawn(uint entity, uint set, uint joint, out BoneDrawnRow bone)
    {
        bone = default;
        var t = T;
        if (t == null || entity == 0 || set == 0) return false;
        if (!_skeletonSent)
            lock (_gate) SendSkeleton();
        var row = new DrawnRow { Size = (uint)sizeof(DrawnRow) };
        if (t->Drawn(entity, set, joint, &row) != Ok) return false;
        bone = new BoneDrawnRow(new WorldPosition(row.X, row.Y, row.Z), row.Rotation, row.LocalPosition, row.LocalRotation,
            row.LocalScale);
        return true;
    }

    // Hair can be the only consumer of the skeleton, with no calls to Drawn after the initial catalog load.
    internal void RetryPlayerRest()
    {
        var due = Volatile.Read(ref _retryRestAt);
        if (due == long.MaxValue || BoneRuntime.Host.TickMs < due) return;
        lock (_gate)
            if (BoneRuntime.Host.TickMs >= _retryRestAt) SendSkeleton();
    }

    // The player parents and both representations of the bind pose must come from one resource snapshot.
    private void SendSkeleton()
    {
        var t = T;
        var needRest = _usesRest && !_restSent && HasPlayerRest(t);
        Volatile.Write(ref _retryRestAt, needRest ? BoneRuntime.Host.TickMs + 1000 : long.MaxValue);
        if (t == null || (_skeletonSent && !needRest) || !ReflectedResources.Available) return;
        try
        {
            var hierarchy = ReflectedResources.Get(PlayerSkeleton, "keen::ModelHierarchyResource");
            if (hierarchy is null || ResourceStore.Read(hierarchy.Id) is not { } bytes) return;
            var raw = ResourceLayout.GetAll<long>(bytes, hierarchy.Type, "jointParentIndices", null);
            if (!_skeletonSent) SendSkeleton(raw);
            if (!needRest || !_skeletonSent || raw.Length != PlayerJoints) return;
            var rest = ReadPlayerRest(hierarchy, ToParents(raw), bytes);
            if (rest is not null && SendPlayerRest(rest))
                Volatile.Write(ref _retryRestAt, long.MaxValue);
            else if (!_restWarned)
            {
                _restWarned = true;
                Warn("the player's bind pose is unavailable, so strands show at rest until it can be read");
            }
        }
        catch (Exception e) when (e is ArgumentException or InvalidDataException or InvalidOperationException or InvalidCastException)
        {
            if (_restWarned) return;
            _restWarned = true;
            Warn($"the player skeleton can't be read, so where a mod's bone is stays unknown: {e.Message}");
        }
    }

    internal void SendSkeleton(IReadOnlyList<long> joints)
    {
        var t = T;
        if (t == null || joints.Count != PlayerJoints) return;
        var parents = ToParents(joints);
        fixed (ushort* p = parents) _skeletonSent = t->SetPlayerSkeleton(Owner, p, (uint)parents.Length) == Ok;
    }

    private static ushort[] ToParents(IReadOnlyList<long> joints)
    {
        var parents = new ushort[PlayerJoints];
        for (var i = 0; i < parents.Length; i++)
            parents[i] = joints[i] >= 0 && joints[i] < PlayerJoints ? (ushort)joints[i] : ushort.MaxValue;
        return parents;
    }

    /// <summary>Reads the player skeleton's 102 parent-local bind joints for the strand solver. Uses
    /// <c>defaultPoseJoints</c> when its chained matrices agree with the inverse of <c>skinToJointMatrices</c> within
    /// 0.1 mm (and 1e-4 on linear terms); otherwise derives parent-local TRS directly from <c>skinToJointMatrices</c>
    /// so the solver's bind always matches the matrices the skin was made with.</summary>
    internal static RestJointRow[]? ReadPlayerRest(ReflectedResource hierarchy, IReadOnlyList<ushort> parents, byte[]? snapshot = null)
    {
        if (parents.Count != PlayerJoints) return null;
        snapshot ??= ResourceStore.Read(hierarchy.Id);
        if (snapshot is null) return null;
        float[] Read(string list, string field) => ResourceLayout.GetAll<float>(snapshot, hierarchy.Type, list, field);
        RestJointRow[]? fromDefault = null;
        try
        {
            // defaultPoseJoints is padded to alignedJointCount (104 for the 102-joint player skeleton): take the first 102.
            var ox = Read("defaultPoseJoints", "orientation.x");
            var oy = Read("defaultPoseJoints", "orientation.y");
            var oz = Read("defaultPoseJoints", "orientation.z");
            var ow = Read("defaultPoseJoints", "orientation.w");
            var px = Read("defaultPoseJoints", "position.x");
            var py = Read("defaultPoseJoints", "position.y");
            var pz = Read("defaultPoseJoints", "position.z");
            var sx = Read("defaultPoseJoints", "scale.x");
            var sy = Read("defaultPoseJoints", "scale.y");
            var sz = Read("defaultPoseJoints", "scale.z");
            if (ox.Length >= PlayerJoints && oy.Length >= PlayerJoints && oz.Length >= PlayerJoints && ow.Length >= PlayerJoints &&
                px.Length >= PlayerJoints && py.Length >= PlayerJoints && pz.Length >= PlayerJoints &&
                sx.Length >= PlayerJoints && sy.Length >= PlayerJoints && sz.Length >= PlayerJoints)
            {
                fromDefault = new RestJointRow[PlayerJoints];
                for (var i = 0; i < PlayerJoints; i++)
                {
                    fromDefault[i] = new RestJointRow
                    {
                        Orientation = new Quaternion(ox[i], oy[i], oz[i], ow[i]),
                        Position = new Vector3(px[i], py[i], pz[i]),
                        Scale = new Vector3(sx[i], sy[i], sz[i]),
                    };
                }
            }
        }
        catch (Exception e) when (e is ArgumentException or InvalidDataException or InvalidOperationException or InvalidCastException)
        {
            fromDefault = null;
        }

        double[][]? invBinds = null;
        try
        {
            var rxx = Read("skinToJointMatrices", "rot.x.x");
            var rxy = Read("skinToJointMatrices", "rot.x.y");
            var rxz = Read("skinToJointMatrices", "rot.x.z");
            var ryx = Read("skinToJointMatrices", "rot.y.x");
            var ryy = Read("skinToJointMatrices", "rot.y.y");
            var ryz = Read("skinToJointMatrices", "rot.y.z");
            var rzx = Read("skinToJointMatrices", "rot.z.x");
            var rzy = Read("skinToJointMatrices", "rot.z.y");
            var rzz = Read("skinToJointMatrices", "rot.z.z");
            var tx = Read("skinToJointMatrices", "pos.x");
            var ty = Read("skinToJointMatrices", "pos.y");
            var tz = Read("skinToJointMatrices", "pos.z");
            if (rxx.Length >= PlayerJoints && rxy.Length >= PlayerJoints && rxz.Length >= PlayerJoints &&
                ryx.Length >= PlayerJoints && ryy.Length >= PlayerJoints && ryz.Length >= PlayerJoints &&
                rzx.Length >= PlayerJoints && rzy.Length >= PlayerJoints && rzz.Length >= PlayerJoints &&
                tx.Length >= PlayerJoints && ty.Length >= PlayerJoints && tz.Length >= PlayerJoints)
            {
                invBinds = new double[PlayerJoints][];
                for (var i = 0; i < PlayerJoints; i++)
                {
                    // keen::Matrix43 stores columns rot.x, rot.y, rot.z and translation pos (row-major 3x4).
                    invBinds[i] =
                    [
                        rxx[i], ryx[i], rzx[i], tx[i],
                        rxy[i], ryy[i], rzy[i], ty[i],
                        rxz[i], ryz[i], rzz[i], tz[i],
                    ];
                }
            }
        }
        catch (Exception e) when (e is ArgumentException or InvalidDataException or InvalidOperationException or InvalidCastException)
        {
            invBinds = null;
        }

        if (invBinds is null) return fromDefault;
        var bindGlobals = new double[PlayerJoints][];
        for (var i = 0; i < PlayerJoints; i++)
        {
            if (!TryInvertAffine34(invBinds[i], out var g)) return null;
            bindGlobals[i] = g;
        }

        // Check whether defaultPoseJoints chains to the exact bind matrices within 0.1 mm (1e-4).
        if (fromDefault is not null && DefaultMatchesBind(fromDefault, parents, bindGlobals, tolerance: 1e-4))
            return fromDefault;

        return DeriveLocalRestFromBinds(parents, invBinds, bindGlobals);
    }

    internal static bool DefaultMatchesBind(IReadOnlyList<RestJointRow> local, IReadOnlyList<ushort> parents,
        IReadOnlyList<double[]> bindGlobals, double tolerance)
    {
        var globals = new double[PlayerJoints][];
        for (var i = 0; i < PlayerJoints; i++)
        {
            var m = Trs34(local[i]);
            var p = parents[i];
            if (p != ushort.MaxValue && p >= i) return false;
            globals[i] = p == ushort.MaxValue ? m : Mul34(globals[p], m);
            for (var k = 0; k < 12; k++)
                if (!double.IsFinite(globals[i][k]) || !double.IsFinite(bindGlobals[i][k]) ||
                    Math.Abs(globals[i][k] - bindGlobals[i][k]) > tolerance)
                    return false;
        }
        return true;
    }

    internal static RestJointRow[]? DeriveLocalRestFromBinds(IReadOnlyList<ushort> parents,
        IReadOnlyList<double[]> invBinds, IReadOnlyList<double[]> bindGlobals)
    {
        var rows = new RestJointRow[PlayerJoints];
        for (var i = 0; i < PlayerJoints; i++)
        {
            var p = parents[i];
            if (p != ushort.MaxValue && p >= i) return null;
            var local = p == ushort.MaxValue ? bindGlobals[i] : Mul34(invBinds[p], bindGlobals[i]);
            if (!TryDecomposeTrs34(local, out rows[i])) return null;
        }
        // A sheared matrix can yield a quaternion but cannot be represented by this joint layout.
        return DefaultMatchesBind(rows, parents, bindGlobals, tolerance: 1e-4) ? rows : null;
    }

    private static double[] Trs34(RestJointRow j)
    {
        double qx = j.Orientation.X, qy = j.Orientation.Y, qz = j.Orientation.Z, qw = j.Orientation.W;
        var qn = Math.Sqrt(qx * qx + qy * qy + qz * qz + qw * qw);
        if (qn > 0) { qx /= qn; qy /= qn; qz /= qn; qw /= qn; }
        double r00 = 1 - 2 * (qy * qy + qz * qz), r01 = 2 * (qx * qy - qz * qw), r02 = 2 * (qx * qz + qy * qw);
        double r10 = 2 * (qx * qy + qz * qw), r11 = 1 - 2 * (qx * qx + qz * qz), r12 = 2 * (qy * qz - qx * qw);
        double r20 = 2 * (qx * qz - qy * qw), r21 = 2 * (qy * qz + qx * qw), r22 = 1 - 2 * (qx * qx + qy * qy);
        double sx = j.Scale.X, sy = j.Scale.Y, sz = j.Scale.Z;
        return
        [
            r00 * sx, r01 * sy, r02 * sz, j.Position.X,
            r10 * sx, r11 * sy, r12 * sz, j.Position.Y,
            r20 * sx, r21 * sy, r22 * sz, j.Position.Z,
        ];
    }

    private static double[] Mul34(double[] a, double[] b)
    {
        var c = new double[12];
        for (var r = 0; r < 3; r++)
        {
            double a0 = a[r * 4], a1 = a[r * 4 + 1], a2 = a[r * 4 + 2], a3 = a[r * 4 + 3];
            c[r * 4 + 0] = a0 * b[0] + a1 * b[4] + a2 * b[8];
            c[r * 4 + 1] = a0 * b[1] + a1 * b[5] + a2 * b[9];
            c[r * 4 + 2] = a0 * b[2] + a1 * b[6] + a2 * b[10];
            c[r * 4 + 3] = a0 * b[3] + a1 * b[7] + a2 * b[11] + a3;
        }
        return c;
    }

    private static bool TryInvertAffine34(double[] m, out double[] inv)
    {
        double a00 = m[0], a01 = m[1], a02 = m[2], t0 = m[3];
        double a10 = m[4], a11 = m[5], a12 = m[6], t1 = m[7];
        double a20 = m[8], a21 = m[9], a22 = m[10], t2 = m[11];
        double c00 = a11 * a22 - a12 * a21, c01 = a02 * a21 - a01 * a22, c02 = a01 * a12 - a02 * a11;
        double c10 = a12 * a20 - a10 * a22, c11 = a00 * a22 - a02 * a20, c12 = a02 * a10 - a00 * a12;
        double c20 = a10 * a21 - a11 * a20, c21 = a01 * a20 - a00 * a21, c22 = a00 * a11 - a01 * a10;
        var det = a00 * c00 + a01 * c10 + a02 * c20;
        if (!double.IsFinite(det) || Math.Abs(det) < 1e-12)
        {
            inv = [];
            return false;
        }
        var d = 1.0 / det;
        double i00 = c00 * d, i01 = c01 * d, i02 = c02 * d;
        double i10 = c10 * d, i11 = c11 * d, i12 = c12 * d;
        double i20 = c20 * d, i21 = c21 * d, i22 = c22 * d;
        inv =
        [
            i00, i01, i02, -(i00 * t0 + i01 * t1 + i02 * t2),
            i10, i11, i12, -(i10 * t0 + i11 * t1 + i12 * t2),
            i20, i21, i22, -(i20 * t0 + i21 * t1 + i22 * t2),
        ];
        return true;
    }

    private static bool TryDecomposeTrs34(double[] m, out RestJointRow row)
    {
        row = default;
        var sx = Math.Sqrt(m[0] * m[0] + m[4] * m[4] + m[8] * m[8]);
        var sy = Math.Sqrt(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]);
        var sz = Math.Sqrt(m[2] * m[2] + m[6] * m[6] + m[10] * m[10]);
        if (!(sx > 1e-4 && sy > 1e-4 && sz > 1e-4) || !double.IsFinite(sx + sy + sz)) return false;
        double r00 = m[0] / sx, r10 = m[4] / sx, r20 = m[8] / sx;
        double r01 = m[1] / sy, r11 = m[5] / sy, r21 = m[9] / sy;
        double r02 = m[2] / sz, r12 = m[6] / sz, r22 = m[10] / sz;
        var det = r00 * (r11 * r22 - r12 * r21) - r01 * (r10 * r22 - r12 * r20) + r02 * (r10 * r21 - r11 * r20);
        if (!double.IsFinite(det) || det < 0.5) return false;
        double qx, qy, qz, qw;
        var trace = r00 + r11 + r22;
        if (trace > 0)
        {
            var s = Math.Sqrt(trace + 1.0) * 2.0;
            qw = 0.25 * s;
            qx = (r21 - r12) / s;
            qy = (r02 - r20) / s;
            qz = (r10 - r01) / s;
        }
        else if (r00 > r11 && r00 > r22)
        {
            var s = Math.Sqrt(1.0 + r00 - r11 - r22) * 2.0;
            qw = (r21 - r12) / s;
            qx = 0.25 * s;
            qy = (r01 + r10) / s;
            qz = (r02 + r20) / s;
        }
        else if (r11 > r22)
        {
            var s = Math.Sqrt(1.0 + r11 - r00 - r22) * 2.0;
            qw = (r02 - r20) / s;
            qx = (r01 + r10) / s;
            qy = 0.25 * s;
            qz = (r12 + r21) / s;
        }
        else
        {
            var s = Math.Sqrt(1.0 + r22 - r00 - r11) * 2.0;
            qw = (r10 - r01) / s;
            qx = (r02 + r20) / s;
            qy = (r12 + r21) / s;
            qz = 0.25 * s;
        }
        var qn = Math.Sqrt(qx * qx + qy * qy + qz * qz + qw * qw);
        if (!(qn > 0) || !double.IsFinite(qn)) return false;
        row = new RestJointRow
        {
            Orientation = new Quaternion((float)(qx / qn), (float)(qy / qn), (float)(qz / qn), (float)(qw / qn)),
            Position = new Vector3((float)m[3], (float)m[7], (float)m[11]),
            Scale = new Vector3((float)sx, (float)sy, (float)sz),
        };
        return true;
    }

    internal bool SendPlayerRest(IReadOnlyList<RestJointRow> joints)
    {
        var t = T;
        if (!HasPlayerRest(t) || joints.Count < PlayerJoints) return false;
        var rows = new RestJointRow[PlayerJoints];
        for (var i = 0; i < PlayerJoints; i++) rows[i] = joints[i];
        fixed (RestJointRow* p = rows)
            _restSent = t->SetPlayerRest(Owner, p, (uint)rows.Length, (uint)sizeof(RestJointRow)) == Ok;
        return _restSent;
    }

    // Moving hair that is on says so once, for each new list: without a line nobody can tell it from hair that never started.
    private void SayStrands()
    {
        if (T == null) return;
        var sets = _sets.Select(s => BoneCatalog.FindSet(s.Set)).Where(s => s is { Strands.Count: > 0 }).ToList();
        var text = sets.Count == 0 ? "" : $"strands: {sets.Count} set(s) for {sets.Sum(s => s!.StrandModels)} model(s) of {string.Join(", ", sets.Select(s => s!.Mod).Distinct().Order(StringComparer.Ordinal))}";
        if (text == _strandsSaid) return;
        _strandsSaid = text;
        if (text.Length > 0) Backend.Current.Log(0, LogLevel.Info, "visuals: bones: " + text);
    }

    private string _strandsSaid = "";

    private void SendSets() => Send(_sets.Select(s => (s.Set, s.Path, BoneCatalog.FindSet(s.Set)?.Full)), T == null ? null : T->SetSets);

    // clips of the player's bones only (set 0) are the other sink's
    private void SendClips() =>
        Send(_clips.Where(c => c.Set != 0).Select(c => (c.Clip, c.Path, BoneCatalog.FindClip(c.Clip)?.Full)), T == null ? null : T->SetClips);

    private void Send(IEnumerable<(uint Number, string Path, string? Name)> files,
        delegate* unmanaged[Cdecl]<ulong, FileRow*, uint, uint, int> set)
    {
        if (set == null) return;
        var read = new List<(uint Number, byte[] Bytes, byte[] Name)>();
        foreach (var (number, path, name) in files)
        {
            if (number == 0) Warn($"{path} is left out: it has no number");
            else if (ReadFile(path) is { } bytes) read.Add((number, bytes, Encoding.UTF8.GetBytes(name ?? Path.GetFileName(path))));
        }
        // native takes a list whole or not at all: when it refuses one, each file is tried alone and the good ones are sent,
        // so one mod's broken file doesn't take every mod's bones with it
        if (Hand(set, read) == Ok || read.Count == 0) return;
        if (read.Count == 1)
        {
            Hand(set, []); // The refused replacement must not leave the previous mod's rows active.
            return;
        }
        Hand(set, read.Where(f => Hand(set, [f]) == Ok).ToList());
    }

    private int Hand(delegate* unmanaged[Cdecl]<ulong, FileRow*, uint, uint, int> set, IReadOnlyList<(uint Number, byte[] Bytes, byte[] Name)> files)
    {
        var pins = new GCHandle[files.Count * 2];
        var rows = new FileRow[files.Count];
        try
        {
            for (var i = 0; i < files.Count; i++)
            {
                pins[i * 2] = GCHandle.Alloc(files[i].Bytes, GCHandleType.Pinned);
                pins[i * 2 + 1] = GCHandle.Alloc(files[i].Name, GCHandleType.Pinned);
                rows[i] = new FileRow
                {
                    Number = files[i].Number, Size = (uint)files[i].Bytes.Length, Bytes = (byte*)pins[i * 2].AddrOfPinnedObject(),
                    Name = (byte*)pins[i * 2 + 1].AddrOfPinnedObject(), NameLength = (ulong)files[i].Name.Length,
                };
            }
            fixed (FileRow* p = rows) return set(Owner, p, (uint)rows.Length, (uint)sizeof(FileRow));
        }
        finally
        {
            foreach (var pin in pins)
                if (pin.IsAllocated) pin.Free();
        }
    }

    // The files come from mods: one too big or unreadable is left out and said. Native checks what is in them.
    private static byte[]? ReadFile(string path)
    {
        try
        {
            if (new FileInfo(path).Length <= MaxFileBytes) return File.ReadAllBytes(path);
            Warn($"{path} is left out: it is bigger than {MaxFileBytes >> 20} MiB");
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or ArgumentException or NotSupportedException)
        {
            Warn($"{path} can't be read: {e.Message}");
        }
        return null;
    }

    // Native takes a list whole or not at all, and refuses one with a number in it that is none or beyond any body.
    private static void Refused(string what, uint entity, IEnumerable<string> names) => BoneRuntime.Once($"own:{what}:{entity}", LogLevel.Warn,
        $"visuals: bones: the {what} of character {entity} are not drawn, a number in them can't be used: {string.Join(", ", names.Distinct().Take(8))}");

    private static void Warn(string text) => Backend.Current.Log(0, LogLevel.Warn, "visuals: bones: " + text);
}
