// SPDX-License-Identifier: MIT
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Kiln.TestKit;

/// <summary>A solid box in world metres, with its top at Max.Y. Moving boxes are skipped by staticOnly.
/// Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
/// <param name="Min">The box's lowest corner, in world metres.</param>
/// <param name="Max">The box's highest corner, in world metres.</param>
/// <param name="Entity">What a hit answers. Zero for a surface without an entity.</param>
/// <param name="Moving">A moving or linked body, which staticOnly skips.</param>
public readonly record struct FakeClientProp(WorldPosition Min, WorldPosition Max, EntityId Entity = default, bool Moving = false);

public sealed partial class HarnessQueries
{
    /// <summary>False (default) makes client rays unknown. True with an empty scene gives a known miss.</summary>
    public bool ClientRayReady
    {
        get { lock (State.Lock) return State.ClientRayReady; }
        set { lock (State.Lock) State.ClientRayReady = value; }
    }

    /// <summary>World Y of the horizontal World plane, in metres. Null (default) means no ground.</summary>
    public double? ClientGround
    {
        get { lock (State.Lock) return State.ClientGround; }
        set
        {
            if (value is double height && !double.IsFinite(height)) throw new ArgumentOutOfRangeException(nameof(value));
            lock (State.Lock) State.ClientGround = value;
        }
    }

    /// <summary>Solid boxes for the client ray. Initially empty. Both accessors take a copy.</summary>
    public IReadOnlyList<FakeClientProp> ClientProps
    {
        get { lock (State.Lock) return [.. State.ClientProps]; }
        set
        {
            ArgumentNullException.ThrowIfNull(value);
            FakeClientProp[] copy = [.. value];
            foreach (var p in copy)
            {
                if (!Range(p.Min.X, p.Max.X) || !Range(p.Min.Y, p.Max.Y) || !Range(p.Min.Z, p.Max.Z))
                    throw new ArgumentException("Each box needs finite bounds and positive volume.", nameof(value));
            }
            lock (State.Lock) State.ClientProps = copy;
        }
    }

    private static bool Range(double min, double max) => double.IsFinite(min) && double.IsFinite(max) && min < max;
}

internal sealed unsafe partial class QueriesFake
{
    private const string ClientRayFeature = "queries.client_ray";

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int ClientRays(ulong owner, QueriesAbi.RayRequest* rays, uint count, uint mask, uint exclude,
        uint staticOnly, QueriesAbi.ClientRayResult* results)
    {
        try
        {
            if (rays == null || results == null || count is 0 or > 16 || mask is not (1 or 8 or 9) || staticOnly > 1)
                return FakeTables.InvalidArgument;
            if (FakeTables.Active(QueriesAbi.Service) is not { } harness || FakeTables.Off(ClientRayFeature))
                return FakeTables.Unavailable;
            var state = KitFakes.State<QueriesFakeState>(harness);
            lock (state.Lock)
            {
                for (int i = 0; i < count; i++)
                {
                    ref readonly var ray = ref rays[i];
                    if (ray.Size != sizeof(QueriesAbi.RayRequest) || ray.Realm != 0 ||
                        results[i].Size != sizeof(QueriesAbi.ClientRayResult) || !Finite(ray.From) || !Finite(ray.To))
                        return FakeTables.InvalidArgument;
                    ref var r = ref results[i];
                    r = new() { Size = (uint)sizeof(QueriesAbi.ClientRayResult) };
                    if (!state.ClientRayReady) r.Reason = Str("NotLoaded");
                    else if (!IsRay(ray.From, ray.To)) r.Reason = Str("TooShort");
                    else CastClient(state, ray.From, ray.To, mask, exclude, staticOnly != 0, ref r);
                }
            }
            return FakeTables.Ok;
        }
        catch { return FakeTables.Internal; }
    }

    private static void CastClient(QueriesFakeState state, QueriesAbi.Vec3 a, QueriesAbi.Vec3 b,
        uint mask, uint exclude, bool fixedOnly, ref QueriesAbi.ClientRayResult result)
    {
        var dx = b.X - a.X;
        var dy = b.Y - a.Y;
        var dz = b.Z - a.Z;
        double best = 1;
        if ((mask & 1) != 0 && state.ClientGround is double height && dy != 0)
        {
            var t = (height - a.Y) / dy;
            if (t is >= 0 and <= 1)
            {
                best = t;
                result.Layer = 1;
                result.Normal.Y = dy < 0 ? 1 : -1;
            }
        }
        if ((mask & 8) != 0)
        {
            foreach (var box in state.ClientProps)
            {
                if (exclude != 0 && box.Entity.Value == exclude) continue;
                if (fixedOnly && (box.Moving || box.Entity.Value is > 0 and <= 1023)) continue;
                double enter = double.NegativeInfinity, exit = best;
                int face = 0;
                if (!Clip(a.X, dx, box.Min.X, box.Max.X, 1, ref enter, ref exit, ref face) ||
                    !Clip(a.Y, dy, box.Min.Y, box.Max.Y, 2, ref enter, ref exit, ref face) ||
                    !Clip(a.Z, dz, box.Min.Z, box.Max.Z, 3, ref enter, ref exit, ref face) || exit < 0) continue;
                best = Math.Max(0, enter);
                result.Layer = 8;
                result.Entity = box.Entity.Value;
                result.Normal = new()
                {
                    X = Math.Abs(face) == 1 ? Math.Sign(face) : 0,
                    Y = Math.Abs(face) == 2 ? Math.Sign(face) : 0,
                    Z = Math.Abs(face) == 3 ? Math.Sign(face) : 0,
                };
            }
        }
        result.Ok = 1;
        result.Distance = best * Math.Sqrt(dx * dx + dy * dy + dz * dz);
        result.Position = new() { X = a.X + best * dx, Y = a.Y + best * dy, Z = a.Z + best * dz };
    }

    private static bool Clip(double start, double delta, double min, double max, int axis,
        ref double enter, ref double exit, ref int face)
    {
        if (delta == 0) return start >= min && start <= max;
        var near = ((delta > 0 ? min : max) - start) / delta;
        var far = ((delta > 0 ? max : min) - start) / delta;
        if (near > enter)
        {
            face = delta > 0 ? -axis : axis;
            enter = near;
        }
        exit = Math.Min(exit, far);
        return enter <= exit;
    }
}
