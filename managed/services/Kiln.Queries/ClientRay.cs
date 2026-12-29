// SPDX-License-Identifier: MIT
using System.Runtime.InteropServices;

namespace Kiln;

/// <summary>Client collider layers. Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
[Flags]
public enum ClientRayMask
{
    /// <summary>No hit. Invalid as a request.</summary>
    None = 0,
    /// <summary>Terrain.</summary>
    World = 1,
    /// <summary>Solid bodies, including natural and placed props.</summary>
    Solid = 8,
    /// <summary>The nearer of World and Solid.</summary>
    WorldAndSolid = World | Solid,
}

/// <summary>A world-space segment in metres. Direction is normalized for you. Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
/// <param name="From">Where the segment starts, in world metres.</param>
/// <param name="Direction">Which way it goes, in world space. Any length but zero.</param>
/// <param name="Length">How far it goes, in metres: above 0, at most 64.</param>
public readonly record struct ClientRay(WorldPosition From, WorldPosition Direction, double Length)
{
    /// <summary>Along the negative world Y axis.</summary>
    public static ClientRay Down(WorldPosition from, double length) => new(from, new(0, -1, 0), length);
}

/// <summary>One client physics answer. Check Ok before reading the layer. Position is the world-space contact
/// in metres, or the endpoint when free. Normal is a unit world vector on a hit. Distance and Length are metres.
/// Entity is zero when the surface has no entity. Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
/// <param name="Ok">The answer is known: a hit or a clear way.</param>
/// <param name="Reason">Why the answer is unknown. Null when <paramref name="Ok"/> is true.</param>
/// <param name="Layer">What was hit, World or Solid. None on a clear way or an unknown answer.</param>
/// <param name="Position">The contact, or the end of the segment when the way is clear, in world metres.</param>
/// <param name="Normal">The surface's direction at the contact, one metre long. Only on a hit.</param>
/// <param name="Distance">From the start to <paramref name="Position"/>, in metres. The whole length when the way is clear.</param>
/// <param name="Length">The length that was asked for, in metres.</param>
/// <param name="Entity">What was hit. Zero when the surface has no entity.</param>
public readonly record struct ClientRayReading(bool Ok, string? Reason, ClientRayMask Layer, WorldPosition Position,
    WorldPosition Normal, double Distance, double Length, EntityId Entity) : IKilnResult
{
    /// <summary>A known contact with a collider.</summary>
    public bool Hit => Ok && Layer != ClientRayMask.None;
    /// <summary>Known to be clear over the whole segment.</summary>
    public bool Free => Ok && Layer == ClientRayMask.None;
    /// <summary>Contact Y in world metres. Null on a miss or an unknown result.</summary>
    public double? Height => Hit ? Position.Y : null;
}

public static unsafe partial class Queries
{
    /// <summary>Largest number of segments in one call. Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
    public const int MaxClientRays = 16;

    /// <summary>The client ray is installed. Each call still needs a live client Before or After stage.</summary>
    [AnyThread, CapabilityGuard("queries.client_ray")]
    public static bool ClientRayAvailable => Capabilities.Is(QueriesCaps.ClientRay) && QueriesNative.ClientRays != null;

    /// <summary>First client collider surface along a world-space direction, up to 64 metres. Since
    /// 0.2.0-dev.33.43 (mod API 0.2.83). Use in a client Before or After, including workers. Else the answer
    /// is unknown (NotNow). Exclude zero for no exclusion. Set staticOnly for terrain and static props,
    /// skipping players, creatures and moving or linked bodies.</summary>
    [AnyThread, RequiresCapability("queries.client_ray")]
    public static ClientRayReading RaycastClient(WorldPosition from, WorldPosition direction, double length,
        ClientRayMask mask = ClientRayMask.WorldAndSolid, EntityId exclude = default, bool staticOnly = false)
    {
        var ray = new ClientRay(from, direction, length);
        ClientRayReading answer = default;
        RaycastClientBatch(MemoryMarshal.CreateReadOnlySpan(ref ray, 1), MemoryMarshal.CreateSpan(ref answer, 1),
            mask, exclude, staticOnly);
        return answer;
    }

    /// <summary>As <see cref="RaycastClient"/> for one to sixteen segments sharing a filter and one physics read.
    /// Writes one result per ray, in order. Check each result's Ok. Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
    [AnyThread, RequiresCapability("queries.client_ray")]
    public static void RaycastClientBatch(ReadOnlySpan<ClientRay> rays, Span<ClientRayReading> results,
        ClientRayMask mask = ClientRayMask.WorldAndSolid, EntityId exclude = default, bool staticOnly = false)
    {
        if (rays.Length is < 1 or > MaxClientRays || results.Length < rays.Length)
            throw new ArgumentException("Supply 1 to 16 rays and space for each result.");
        if (mask == ClientRayMask.None || (mask & ~ClientRayMask.WorldAndSolid) != 0)
            throw new ArgumentOutOfRangeException(nameof(mask));
        QueriesNative.RayRequest* requests = stackalloc QueriesNative.RayRequest[rays.Length];
        QueriesNative.ClientRayResult* answers = stackalloc QueriesNative.ClientRayResult[rays.Length];
        for (int i = 0; i < rays.Length; i++)
        {
            ref readonly var ray = ref rays[i];
            Finite(ray.From, "Queries.RaycastClient", nameof(rays));
            var d = ray.Direction;
            var norm = Math.Sqrt(d.X * d.X + d.Y * d.Y + d.Z * d.Z);
            if (!(norm > 0 && double.IsFinite(norm) && ray.Length > 0 && ray.Length <= MaxCastLength))
                throw new ArgumentException("Use a finite nonzero direction and a length in (0, 64] metres.", nameof(rays));
            var end = new WorldPosition(ray.From.X + d.X / norm * ray.Length, ray.From.Y + d.Y / norm * ray.Length,
                ray.From.Z + d.Z / norm * ray.Length);
            requests[i] = new QueriesNative.RayRequest
            {
                Size = (uint)sizeof(QueriesNative.RayRequest), From = new(ray.From), To = new(end),
            };
            answers[i] = new QueriesNative.ClientRayResult { Size = (uint)sizeof(QueriesNative.ClientRayResult) };
        }
        QueriesCaps.Require(QueriesCaps.ClientRay);
        var table = QueriesNative.ClientRays;
        if (table == null) throw QueriesCaps.Off(QueriesCaps.ClientRay);
        int rc = table->ClientRays(Services.CallerOwner, requests, (uint)rays.Length, (uint)mask, exclude.Value,
            staticOnly ? 1u : 0u, answers);
        if (rc == QueriesNative.Unavailable) throw QueriesCaps.Off(QueriesCaps.ClientRay);
        if (rc == QueriesNative.InvalidArgument) throw new ArgumentException("Invalid client ray segment.", nameof(rays));
        if (rc != QueriesNative.Ok) throw new InvalidOperationException($"Queries.RaycastClient failed ({rc})");
        for (int i = 0; i < rays.Length; i++)
        {
            ref readonly var a = ref answers[i];
            results[i] = new ClientRayReading(a.Ok != 0, a.Ok != 0 ? null : CellsReason(a.Reason),
                (ClientRayMask)a.Layer, a.Position.Position, a.Normal.Position, a.Distance, rays[i].Length, new(a.Entity));
        }
    }
}

internal static unsafe partial class QueriesNative
{
    [StructLayout(LayoutKind.Sequential)]
    internal struct ClientRayResult
    {
        public uint Size, Ok;
        public NativeStr Reason;
        public uint Layer, Entity;
        public Vec3 Position, Normal;
        public double Distance;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct ClientRayTail
    {
        public EntitiesWithTail Previous;
        public delegate* unmanaged[Cdecl]<ulong, RayRequest*, uint, uint, uint, uint, ClientRayResult*, int> ClientRays;
    }

    internal static ClientRayTail* ClientRays
    {
        get
        {
            var t = (ClientRayTail*)T;
            return t != null && ((Table*)t)->Header.Size >= (uint)sizeof(ClientRayTail) && t->ClientRays != null ? t : null;
        }
    }
}
