// SPDX-License-Identifier: MIT
// OwnBonesNative against a fake kiln.internal.own_bones table: the layouts of kiln_own_bones.h, which files and rows reach
// native, and what a refused file takes with it.
using System.Numerics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Kiln;
using Xunit;

namespace VisualsTests;

[Collection("VisualsRuntime")]
public sealed unsafe class OwnBonesNativeTests : IDisposable
{
    // what the fake native side was given: per call, the file numbers, or the rows
    private static readonly List<uint[]> SetCalls = [], ClipCalls = [];
    private static readonly List<string> Names = [];
    private static readonly List<OwnBonesNative.ClipRow> Clips = [];
    private static readonly List<OwnBonesNative.TurnRow> Turns = [];
    private static ushort[] _parents = [];
    private static OwnBonesNative.RestJointRow[] _restJoints = [];
    private static uint _restRowSize;
    private static uint _entity, _playing, _turning;

    private readonly OwnBonesNative.Table* _table;
    private readonly FakeBoneHost _host = new();
    private readonly string _folder = Directory.CreateTempSubdirectory("kiln-own-bones").FullName;

    public OwnBonesNativeTests()
    {
        BoneRuntime.Reset(_host);
        SetCalls.Clear();
        Names.Clear();
        ClipCalls.Clear();
        Clips.Clear();
        Turns.Clear();
        _parents = [];
        _restJoints = [];
        _restRowSize = 0;
        _entity = _playing = _turning = 0;
        _table = (OwnBonesNative.Table*)NativeMemory.AllocZeroed((nuint)sizeof(OwnBonesNative.Table));
        _table->Header = new ServiceHeader { Size = (uint)sizeof(OwnBonesNative.Table), Version = OwnBonesNative.Version };
        _table->SetSets = &SetSets;
        _table->SetClips = &SetClips;
        _table->SetPlayerSkeleton = &SetSkeleton;
        _table->SetPlaying = &SetPlaying;
        _table->SetTurns = &SetTurns;
        _table->Drawn = &DrawnOf;
        _table->SetPlayerRest = &SetPlayerRest;
    }

    public void Dispose()
    {
        BoneRuntime.Reset();
        NativeMemory.Free(_table);
        Directory.Delete(_folder, recursive: true);
    }

    // a file whose first byte is 'X' is refused, as native refuses a list holding one broken file
    private static int Take(List<uint[]> calls, OwnBonesNative.FileRow* files, uint count, uint rowSize)
    {
        var numbers = new uint[count];
        var broken = false;
        for (var i = 0; i < count; i++)
        {
            var f = (OwnBonesNative.FileRow*)((byte*)files + i * rowSize);
            numbers[i] = f->Number;
            Names.Add(System.Text.Encoding.UTF8.GetString(f->Name, (int)f->NameLength));
            broken |= f->Size == 0 || f->Bytes[0] == (byte)'X';
        }
        calls.Add(numbers);
        return broken ? -1 : OwnBonesNative.Ok;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int SetSets(ulong owner, OwnBonesNative.FileRow* files, uint count, uint rowSize) => Take(SetCalls, files, count, rowSize);

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int SetClips(ulong owner, OwnBonesNative.FileRow* files, uint count, uint rowSize) => Take(ClipCalls, files, count, rowSize);

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int SetSkeleton(ulong owner, ushort* parents, uint count)
    {
        _parents = new Span<ushort>(parents, (int)count).ToArray();
        return OwnBonesNative.Ok;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int SetPlayerRest(ulong owner, OwnBonesNative.RestJointRow* joints, uint count, uint rowSize)
    {
        _restRowSize = rowSize;
        _restJoints = new OwnBonesNative.RestJointRow[count];
        for (var i = 0; i < count; i++)
            _restJoints[i] = *(OwnBonesNative.RestJointRow*)((byte*)joints + i * rowSize);
        return OwnBonesNative.Ok;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int SetPlaying(ulong owner, uint entity, OwnBonesNative.ClipRow* rows, uint count, uint rowSize)
    {
        _playing = entity;
        Clips.Clear();
        for (var i = 0; i < count; i++) Clips.Add(*(OwnBonesNative.ClipRow*)((byte*)rows + i * rowSize));
        return Clips.Any(r => float.IsInfinity(r.Speed)) ? 1 : OwnBonesNative.Ok;  // KILN_ERR_INVALID_ARGUMENT
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int SetTurns(ulong owner, uint entity, OwnBonesNative.TurnRow* rows, uint count, uint rowSize)
    {
        _turning = entity;
        Turns.Clear();
        for (var i = 0; i < count; i++) Turns.Add(*(OwnBonesNative.TurnRow*)((byte*)rows + i * rowSize));
        return Turns.Any(r => r.Offset.X > 1000) ? 1 : OwnBonesNative.Ok;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int DrawnOf(uint entity, uint set, uint joint, OwnBonesNative.DrawnRow* row)
    {
        if (row->Size != sizeof(OwnBonesNative.DrawnRow) || joint != 103) return -1;
        _entity = entity;
        row->X = 1000.5;
        row->Y = set;
        row->Z = -2;
        row->Rotation = new Quaternion(0, 0, 0, 1);
        row->LocalPosition = new Vector3(1, 2, 3);
        row->LocalRotation = new Quaternion(1, 0, 0, 0);
        row->LocalScale = new Vector3(4, 5, 6);
        return OwnBonesNative.Ok;
    }

    private string File(string name, string content)
    {
        var path = Path.Combine(_folder, name);
        System.IO.File.WriteAllText(path, content);
        return path;
    }

    [Fact]
    public void LayoutsAreTheAbis()
    {
        Assert.Equal(32, sizeof(OwnBonesNative.FileRow));
        Assert.Equal(16, (int)Marshal.OffsetOf<OwnBonesNative.FileRow>(nameof(OwnBonesNative.FileRow.Name)));
        Assert.Equal(48, sizeof(OwnBonesNative.ClipRow));
        Assert.Equal(56, sizeof(OwnBonesNative.TurnRow));
        Assert.Equal(88, sizeof(OwnBonesNative.DrawnRow));
        Assert.Equal(40, sizeof(OwnBonesNative.RestJointRow));
        Assert.Equal(16, (int)Marshal.OffsetOf<OwnBonesNative.RestJointRow>(nameof(OwnBonesNative.RestJointRow.Position)));
        Assert.Equal(28, (int)Marshal.OffsetOf<OwnBonesNative.RestJointRow>(nameof(OwnBonesNative.RestJointRow.Scale)));
        Assert.Equal(72u, OwnBonesNative.Table.V1BaseSize);
        Assert.Equal(80, sizeof(OwnBonesNative.Table));
        Assert.Equal(72, (int)Marshal.OffsetOf<OwnBonesNative.Table>(nameof(OwnBonesNative.Table.SetPlayerRest)));
        Assert.Equal(32, (int)Marshal.OffsetOf<OwnBonesNative.ClipRow>(nameof(OwnBonesNative.ClipRow.StartMs)));
        Assert.Equal(16, (int)Marshal.OffsetOf<OwnBonesNative.TurnRow>(nameof(OwnBonesNative.TurnRow.Turn)));
        Assert.Equal(48, (int)Marshal.OffsetOf<OwnBonesNative.DrawnRow>(nameof(OwnBonesNative.DrawnRow.LocalPosition)));
    }

    [Fact]
    public void OneBrokenFileDoesNotTakeTheOthersWithIt()
    {
        var sink = new OwnBonesNative(_table);
        sink.Sets([new(1, File("a", "good")), new(2, File("b", "X broken")), new(3, Path.Combine(_folder, "missing")),
            new(4, File("c", "good too"))]);
        // the whole list, each alone, then the good ones
        Assert.Equal([[1u, 2u, 4u], [1u], [2u], [4u], [1u, 4u]], SetCalls);
        Assert.Equal(["a", "b", "c"], Names.Distinct());  // no set of the catalog: named after the file, for native's log
        sink.Sets([]);
        Assert.Empty(SetCalls[^1]);
    }

    [Fact]
    public void ClipsOfThePlayersBonesOnlyStayAway()
    {
        var sink = new OwnBonesNative(_table);
        sink.Clips([new(7, 1, File("own", "clip")), new(8, 0, File("player", "clip"))]);
        Assert.Equal([[7u]], ClipCalls);
    }

    [Fact]
    public void RowsReachNativeAsGiven()
    {
        var sink = new OwnBonesNative(_table);
        sink.Playing(5, [new(7, 2, 0.5f, 1.5f, float.NaN, 0.1f, 0.2f, 1000, 2000)]);
        var c = Assert.Single(Clips);
        Assert.Equal((5u, 7u, 2, 0.5f, 1.5f, 0.1f, 0.2f, 0u, 1000L, 2000L),
            (_playing, c.Clip, c.Order, c.Weight, c.Speed, c.FadeIn, c.FadeOut, c.Reserved, c.StartMs, c.EndMs));
        Assert.True(float.IsNaN(c.Place));

        var turn = new Quaternion(0, 0, 0.6f, 0.8f);
        sink.Turns(5, [new(0, 3, 1, 0, 1, turn, default, Vector3.One), new(1, 102, 9, 4, 0.25f, turn, new(1, 2, 3), new(2, 2, 2))]);
        var t = Assert.Single(Turns);  // set 0 is the player's own bone: not this sink's
        Assert.Equal((5u, 1u, (ushort)102, (ushort)9, 4, 0.25f, turn, new Vector3(1, 2, 3), new Vector3(2, 2, 2)),
            (_turning, t.Set, t.Joint, t.Flags, t.Order, t.Weight, t.Turn, t.Offset, t.Scale));

        // however many there are
        sink.Playing(5, [.. Enumerable.Range(0, 3000).Select(i => new BoneClipRow((uint)i + 1, i, 1, 1, float.NaN, 0, 0, 0, 0))]);
        Assert.Equal(3000, Clips.Count);
        sink.Turns(5, [.. Enumerable.Range(0, 3000).Select(i => new BoneTurnRow(1, 102, 1, i, 1, turn, default, Vector3.One))]);
        Assert.Equal(3000, Turns.Count);
        Assert.Empty(_host.Logs);
    }

    [Fact]
    public void AListNativeRefusesIsSaidOnce()
    {
        var sink = new OwnBonesNative(_table);
        for (var i = 0; i < 2; i++)
        {
            sink.Playing(5, [new(7, 2, 1, float.PositiveInfinity, float.NaN, 0, 0, 0, 0)]);
            sink.Turns(5, [new(9, 102, 2, 0, 1, Quaternion.Identity, new(5000, 0, 0), Vector3.One)]);
        }
        Assert.Collection(_host.Logs,
            l => Assert.Contains("the clips of character 5 are not drawn, a number in them can't be used: number 7", l),
            l => Assert.Contains("the turned bones of character 5 are not drawn, a number in them can't be used: number 9 bone 102", l));
    }

    [Fact]
    public void WhereABoneIs()
    {
        var sink = new OwnBonesNative(_table);
        Assert.False(sink.Drawn(5, 0, 103, out _));  // the player's bones are the other sink's
        Assert.False(sink.Drawn(5, 9, 104, out _));
        Assert.True(sink.Drawn(5, 9, 103, out var bone));
        Assert.Equal(5u, _entity);
        Assert.Equal(new WorldPosition(1000.5, 9, -2), bone.Position);
        Assert.Equal((new Vector3(1, 2, 3), new Quaternion(1, 0, 0, 0), new Vector3(4, 5, 6)),
            (bone.LocalPosition, bone.LocalRotation, bone.LocalScale));
    }

    [Fact]
    public void ThePlayerSkeletonsRootHasNoParent()
    {
        var sink = new OwnBonesNative(_table);
        var joints = Enumerable.Range(-1, 102).Select(i => (long)i).ToList();
        joints[50] = 65535;
        sink.SendSkeleton(joints);
        Assert.Equal(102, _parents.Length);
        Assert.Equal((ushort.MaxValue, (ushort)0, ushort.MaxValue, (ushort)100), (_parents[0], _parents[1], _parents[50], _parents[101]));
        _parents = [];
        sink.SendSkeleton(joints.Take(101).ToList());
        Assert.Empty(_parents);
    }

    private sealed class BonesBackend(IKilnBackend inner, nint table) : IKilnBackend
    {
        public string Version => inner.Version;
        public bool IsTickThread => inner.IsTickThread;
        public bool OnServerWorldThread => inner.OnServerWorldThread;
        public bool HasFeature(string name) => inner.HasFeature(name);
        public void Log(ulong owner, LogLevel level, string text) => inner.Log(owner, level, text);
        public int ResourceLookups;
        public nint Service(string name, uint minVersion)
        {
            if (name == ResourceStore.Name) { ResourceLookups++; return 0; }
            return name == OwnBonesNative.Service ? table : inner.Service(name, minVersion);
        }
    }

    [Fact]
    public void MissingHierarchyCanDisappearAfterLookup()
    {
        var missing = new ReflectedResource(default, new GameType(null, default));
        Assert.Null(OwnBonesNative.ReadPlayerRest(missing, new ushort[102]));
    }

    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public void CreatorGetsFilesAndRetriesALateHierarchyWithoutWorldOrNetworkTicks(bool strands)
    {
        var previous = Backend.Current;
        var previousSink = BoneSinks.Own;
        var backend = new BonesBackend(previous, (nint)_table);
        try
        {
            Backend.Current = backend;
            BoneCatalog.Reset();
            _host.IsServer = false;
            _host.ClientWorldSession = _host.ServerWorldSession = 0;
            BoneSinks.Own = new OwnBonesNative(_table);
            BoneCatalog.Register(new BoneSetEntry("test", "hair", 1, "Hair", ["a", "b"], new Dictionary<string, int>(),
                new HashSet<string>(), File("hair", "good"), Strands: strands ? [new StrandInfo("a", "b")] : null));
            BoneRuntime.FigureTick();
            var first = backend.ResourceLookups;
            Assert.Equal(strands, first > 0);
            _host.TickMs += 16;
            BoneRuntime.FigureTick();
            Assert.Equal(first, backend.ResourceLookups);
            _host.TickMs += 1000;
            BoneRuntime.FigureTick();
            Assert.Equal(strands, backend.ResourceLookups > first);
            if (strands)
            {
                Assert.Equal(1u, Assert.Single(Assert.Single(SetCalls)));
                Assert.Contains("test:hair", Names);
                BoneCatalog.Forget("test");
                Assert.Empty(SetCalls[^1]);
                Assert.False(BoneCatalog.FigureStrands);
            }
            else Assert.Empty(SetCalls);
        }
        finally
        {
            BoneSinks.Own = previousSink;
            BoneCatalog.Reset();
            Backend.Current = previous;
        }
    }

    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public void OnlyStrandsRetryLateResourcesWithoutADrawnQuery(bool strands)
    {
        var previous = Backend.Current;
        var previousSink = BoneSinks.Own;
        var backend = new BonesBackend(previous, (nint)_table);
        try
        {
            Backend.Current = backend;
            BoneSinks.Own = new OwnBonesNative(_table);
            BoneCatalog.Register(new BoneSetEntry("test", "hair", 1, "Hair", ["a", "b"], new Dictionary<string, int>(),
                new HashSet<string>(), File("hair", "good"), Strands: strands ? [new StrandInfo("a", "b")] : null));
            BoneRuntime.ClientTick();
            var lookups = backend.ResourceLookups;
            Assert.True(lookups > 0);
            _host.TickMs += 16;
            BoneRuntime.ClientTick();
            Assert.Equal(lookups, backend.ResourceLookups);
            _host.TickMs += 2000;
            BoneRuntime.ClientTick();
            Assert.Equal(strands, backend.ResourceLookups > lookups);
            Assert.Single(SetCalls);
        }
        finally
        {
            BoneSinks.Own = previousSink;
            BoneCatalog.Reset();
            Backend.Current = previous;
        }
    }

    [Fact]
    public void RefusingTheOnlyReplacementDropsThePreviousSet()
    {
        var sink = new OwnBonesNative(_table);
        sink.Sets([new(1, File("old", "good"))]);
        sink.Sets([new(1, File("new", "X broken"))]);
        Assert.Empty(SetCalls[^1]);
    }

    [Theory]
    [InlineData(71, false, false)]
    [InlineData(72, true, false)]
    [InlineData(79, true, false)]
    [InlineData(80, true, true)]
    [InlineData(88, true, true)]
    public void ServiceLookupRespectsTheOriginalPrefixAndOptionalTail(int size, bool parents, bool rest)
    {
        var previous = Backend.Current;
        try
        {
            _table->Header.Size = (uint)size;
            Backend.Current = new BonesBackend(previous, (nint)_table);
            var sink = new OwnBonesNative(null);
            sink.SendSkeleton(Enumerable.Range(-1, 102).Select(i => (long)i).ToList());
            Assert.Equal(parents ? 102 : 0, _parents.Length);
            Assert.Equal(rest, sink.SendPlayerRest(new OwnBonesNative.RestJointRow[102]));
        }
        finally { Backend.Current = previous; }
    }

    [Fact]
    public void PlayerRestReachesNativeAndLivesWithOlder72ByteTable()
    {
        var rest = Enumerable.Range(0, 102)
            .Select(i => new OwnBonesNative.RestJointRow
            {
                Orientation = Quaternion.CreateFromAxisAngle(Vector3.UnitY, i * 0.01f),
                Position = new Vector3(0.01f * i, 0.02f * i, -0.005f * i),
                Scale = Vector3.One,
            })
            .ToArray();

        var sink = new OwnBonesNative(_table);
        Assert.True(sink.SendPlayerRest(rest));
        Assert.Equal(40u, _restRowSize);
        Assert.Equal(102, _restJoints.Length);
        Assert.Equal(rest[17], _restJoints[17]);

        // Fewer than 102 joints is refused cleanly.
        _restJoints = [];
        Assert.False(sink.SendPlayerRest(rest.Take(101).ToArray()));
        Assert.Empty(_restJoints);

        // An older 72-byte v1 table (without SetPlayerRest) still takes parents and skips SetPlayerRest cleanly.
        var oldTable = (OwnBonesNative.Table*)NativeMemory.AllocZeroed(OwnBonesNative.Table.V1BaseSize);
        try
        {
            oldTable->Header = new ServiceHeader { Size = OwnBonesNative.Table.V1BaseSize, Version = OwnBonesNative.Version };
            oldTable->SetPlayerSkeleton = &SetSkeleton;
            var oldSink = new OwnBonesNative(oldTable);
            _parents = [];
            oldSink.SendSkeleton(Enumerable.Range(-1, 102).Select(i => (long)i).ToList());
            Assert.Equal(102, _parents.Length);
            Assert.False(oldSink.SendPlayerRest(rest));
            Assert.Empty(_restJoints);
        }
        finally
        {
            NativeMemory.Free(oldTable);
        }
    }

    [Fact]
    public void PlayerRestDerivesFromInverseBindsWhenDefaultPoseDiffers()
    {
        var parents = new ushort[102];
        parents[0] = ushort.MaxValue;
        for (var i = 1; i < 102; i++) parents[i] = (ushort)((i - 1) / 2);

        // Ground-truth bind pose with a rotated head and scaled joint.
        var truth = new OwnBonesNative.RestJointRow[102];
        for (var i = 0; i < 102; i++)
        {
            truth[i] = new OwnBonesNative.RestJointRow
            {
                Orientation = i == 17 ? Quaternion.CreateFromAxisAngle(Vector3.UnitY, 0.4f) : Quaternion.Identity,
                Position = i == 0 ? Vector3.Zero : new Vector3(0.01f, 0.02f, -0.005f),
                Scale = i == 15 ? new Vector3(1.05f, 1.0f, 1.0f) : Vector3.One,
            };
        }

        // Compute global bind matrices and inverse binds directly in double precision.
        var globals = new double[102][];
        var invBinds = new double[102][];
        for (var i = 0; i < 102; i++)
        {
            var q = truth[i].Orientation;
            var m = Matrix4x4.CreateScale(truth[i].Scale) * Matrix4x4.CreateFromQuaternion(q) *
                    Matrix4x4.CreateTranslation(truth[i].Position);
            // Convert System.Numerics row-vector matrix to our column-vector 3x4 convention.
            double[] local =
            [
                m.M11, m.M21, m.M31, m.M41,
                m.M12, m.M22, m.M32, m.M42,
                m.M13, m.M23, m.M33, m.M43,
            ];
            globals[i] = i == 0 ? local : Mul34ForTest(globals[parents[i]], local);
            Assert.True(Matrix4x4.Invert(ToRowMajor(globals[i]), out var invM));
            invBinds[i] =
            [
                invM.M11, invM.M21, invM.M31, invM.M41,
                invM.M12, invM.M22, invM.M32, invM.M42,
                invM.M13, invM.M23, invM.M33, invM.M43,
            ];
        }

        // Exact agreement within 0.1 mm when defaultPoseJoints == bind.
        Assert.True(OwnBonesNative.DefaultMatchesBind(truth, parents, globals, tolerance: 1e-4));

        // Perturb defaultPoseJoints on joint 17 by 2 mm: mismatch detected, derivation recovers exact bind within 0.01 mm.
        var shifted = (OwnBonesNative.RestJointRow[])truth.Clone();
        shifted[17].Position += new Vector3(0.002f, 0, 0);
        Assert.False(OwnBonesNative.DefaultMatchesBind(shifted, parents, globals, tolerance: 1e-4));

        var derived = OwnBonesNative.DeriveLocalRestFromBinds(parents, invBinds, globals);
        Assert.NotNull(derived);
        Assert.True(OwnBonesNative.DefaultMatchesBind(derived!, parents, globals, tolerance: 1e-5));

        globals[101][3] = double.NaN;
        Assert.False(OwnBonesNative.DefaultMatchesBind(truth, parents, globals, tolerance: 1e-4));
        Assert.Null(OwnBonesNative.DeriveLocalRestFromBinds(parents, invBinds, globals));
        globals[101][3] = 0;
        globals[101][1] += 0.2; // shear cannot be represented by a quaternion and three scales
        Assert.Null(OwnBonesNative.DeriveLocalRestFromBinds(parents, invBinds, globals));
    }

    private static Matrix4x4 ToRowMajor(double[] m) => new(
        (float)m[0], (float)m[4], (float)m[8], 0,
        (float)m[1], (float)m[5], (float)m[9], 0,
        (float)m[2], (float)m[6], (float)m[10], 0,
        (float)m[3], (float)m[7], (float)m[11], 1);

    private static double[] Mul34ForTest(double[] a, double[] b)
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
}
