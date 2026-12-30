// SPDX-License-Identifier: MIT
// Read-only room queries across Kiln's limit catalogue (native/core/abi/services/kiln_limits.h, kiln.limits v1).
using System.Runtime.InteropServices;

namespace Kiln;

/// <summary>Observational queries for the room left in Kiln's tracked game and framework limits. Since 0.2.0-dev.33.45.</summary>
public static unsafe class Limits
{
    internal const string ServiceName = "kiln.limits";
    internal const uint ServiceVersion = 1;

    private const int Ok = 0;
    private const int ErrInvalidArgument = 1;
    private const int ErrUnavailable = 3;

    /// <summary>Reads a consistent snapshot of the room left in the limit named by <paramref name="name"/>.
    /// Process-scoped keys take <paramref name="world"/> as null; world-scoped keys require
    /// <see cref="CapacityWorldKind.Server"/> or <see cref="CapacityWorldKind.Client"/>. Prediction shares its existing
    /// owner and is not a selector. This query is observational, reserves nothing, and makes no promise about future
    /// growth; <see cref="CapacityInfo.Available"/> gives the room left in the key's documented unit. Since 0.2.0-dev.33.45.</summary>
    /// <param name="name">The stable lowercase dotted limit key (for example <c>vfx.mesh.bytes</c> or <c>world.programs</c>).</param>
    /// <param name="world">Which world for a world-scoped limit, or null for a process-scoped limit.</param>
    /// <returns>The limit's last committed budget snapshot, or a refusal result whose <see cref="CapacityQueryResult.Reason"/>
    /// names the readiness state (<c>NotReady</c>, <c>NoWorld</c>, <c>WorldEnded</c>, <c>UnknownExternalUsage</c>,
    /// <c>AccountingMismatch</c>, or <c>NotFound</c>).</returns>
    /// <exception cref="ArgumentNullException"><paramref name="name"/> is null.</exception>
    /// <exception cref="ArgumentException"><paramref name="name"/> is empty or malformed, or <paramref name="world"/> is
    /// neither <see cref="CapacityWorldKind.Server"/> nor <see cref="CapacityWorldKind.Client"/>, or does not match the
    /// limit's scope.</exception>
    /// <exception cref="KilnUnavailableException"><c>kiln.limits</c> is not available in this process.</exception>
    [AnyThread, RequiresCapability(ServiceName)]
    public static CapacityQueryResult GetRoom(string name, CapacityWorldKind? world = null)
    {
        ArgumentNullException.ThrowIfNull(name);
        // Native catalogue keys are lowercase ASCII (KILN_LIMIT_KEY_MAX).
        if (name.Length is 0 or > 96 || !name.Contains('.') || name[0] == '.' || name[^1] == '.' ||
            name.Contains("..", StringComparison.Ordinal))
            throw new ArgumentException("Expected a lowercase dotted limit name.", nameof(name));
        Span<byte> bytes = stackalloc byte[name.Length];
        for (int i = 0; i < name.Length; ++i)
        {
            if (name[i] is not (>= 'a' and <= 'z' or >= '0' and <= '9' or '.' or '_'))
                throw new ArgumentException("Expected a lowercase dotted limit name.", nameof(name));
            bytes[i] = (byte)name[i];
        }
        if (world is { } wk && wk is not (CapacityWorldKind.Server or CapacityWorldKind.Client))
            throw new ArgumentException($"world kind {(uint)wk} is not Server or Client", nameof(world));

        var table = Services.Get<LimitsTable>(ServiceName, ServiceVersion);
        if (table == null || table->GetRoom == null)
            throw ServiceCaps.Unavailable(ServiceName, "kiln.limits is not available in this process");

        var worldKind = world.HasValue ? (uint)world.Value : KilnCapacityInfo.NoWorldKind;
        var reply = KilnCapacityInfo.New();
        int rc;
        fixed (byte* p = bytes)
            rc = table->GetRoom(new NativeStr { Ptr = p, Len = (nuint)bytes.Length }, worldKind, &reply);

        return rc switch
        {
            Ok => CapacityMapping.ToResult(reply),
            ErrInvalidArgument => throw new ArgumentException(
                $"Limit '{name}' request is invalid or its world selector does not match the limit's scope.", nameof(world)),
            ErrUnavailable => throw ServiceCaps.Unavailable(ServiceName),
            _ => throw new InvalidOperationException($"kiln.limits returned {rc}"),
        };
    }

    /// <summary>KilnLimitsApi v1 (native/core/abi/services/kiln_limits.h).</summary>
    [StructLayout(LayoutKind.Sequential)]
    internal struct LimitsTable
    {
        public ServiceHeader Header;
        public delegate* unmanaged[Cdecl]<NativeStr, uint, KilnCapacityInfo*, int> GetRoom;
    }
}
