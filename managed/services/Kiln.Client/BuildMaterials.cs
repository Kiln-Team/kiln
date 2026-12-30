// SPDX-License-Identifier: MIT
// Kiln.BuildMaterials: per-mod additions to the build menu's material list for wall, roof or terrain shapes
// (kiln.build.materials, native/core/abi/services/kiln_build_materials.h, served by kiln-tools). Since 0.2.0-dev.33.45.
using System.Runtime.InteropServices;

namespace Kiln;

/// <summary>Which shape kind's build-menu material list to extend (<see cref="BuildMaterials"/>;
/// <c>kiln_build_materials.h</c>'s <c>KILN_BUILD_SHAPE_*</c>). Since 0.2.0-dev.33.45 (mod API 0.2.85).</summary>
public enum BuildShapeKind : uint
{
    /// <summary>Terrain shapes (the terrain material list).</summary>
    Terrain = 0,

    /// <summary>Wall and general building-block shapes (the default building material list).</summary>
    Wall = 1,

    /// <summary>Roof shapes (the roof material list).</summary>
    Roof = 2,
}

/// <summary>
/// Adds and removes building materials in the list the game client's build menu offers for a shape kind (wall, roof or
/// terrain), per mod, with a read beside it. Client only. Since 0.2.0-dev.33.45 (mod API 0.2.85).
/// </summary>
/// <remarks>
/// <para>Game client only, on game builds whose material selector Kiln has qualified (capability
/// <c>client.build_materials</c>; <see cref="Available"/>). Materials added here should appear in the build menu and
/// HUD wheel (at stock 0 when the player does not already own them) and should stay selected when chosen through
/// <see cref="BuildingInput.Select"/> or the menu instead of reverting. Owned rows from backpack, base stock and linked
/// storage keep their real count and position.</para>
/// <para>Mechanism only: Kiln does not filter which non-zero <see cref="ItemId"/> a mod adds. Building costs, owned
/// stock, entitlements and the server's own checks stay the game's. On wall and roof shapes, the game's
/// <c>ResolveSelectedMaterial</c> checks that the selected item belongs to the held shape's
/// <c>VoxelBlueprintMaterialPool</c> for both client preview and server placement; an item outside that pool stays
/// listed in the menu, but the game refuses to preview or place it unless the mod handles placement on the server
/// (for example <c>HammerMaterials.Set</c> with a pool-accepted material selected, a <c>BuildingMaterialPoolBlock</c>
/// for a custom shape at boot, or <c>Kiln.Build</c>).</para>
/// <para>Each mod owns its own additions. Removing a material (or unloading the mod) takes out only that mod's entry;
/// an item another live mod still lists remains until that mod removes it too. Every member may be called from any
/// thread and never waits for the game. Not checked in a real game yet: tell us what you see.</para>
/// </remarks>
/// <example><code>
/// if (!BuildMaterials.Available) { Log.Info(Capabilities.Why(BuildMaterials.Capability)); return; }
/// BuildMaterials.Add(BuildShapeKind.Wall, palmWoodBlock);
/// var r = BuildingInput.Select(wallShape, slot: 0, material: palmWoodBlock);
/// </code></example>
[ClientOnly]
[AnyThread]
public static unsafe class BuildMaterials
{
    /// <summary>The capability row: available on a game client whose build has qualified material selector taps.</summary>
    public const string Capability = "client.build_materials";

    /// <summary>Maximum number of materials one mod may add for one <see cref="BuildShapeKind"/>.</summary>
    public const int MaxMaterialsPerMod = 512;

    internal static readonly ServiceCapRows Rows = new(BuildMaterialsNative.Service, ReportRows);

    static BuildMaterials() => Rows.Ensure();

    /// <summary>True when build-menu material additions work here: the capability row is available and
    /// <c>kiln.build.materials</c> is present. Any thread; never throws.</summary>
    [CapabilityGuard(Capability)]
    public static bool Available => BuildMaterialsNative.Members != null && Capabilities.Is(Capability);

    /// <summary>Adds <paramref name="material"/> to the build menu's list for <paramref name="shape"/> on behalf of the
    /// calling mod. Idempotent when this mod already added it. Any thread. Since 0.2.0-dev.33.45 (mod API 0.2.85).</summary>
    /// <param name="shape">Which shape kind's material list to extend.</param>
    /// <param name="material">The material item id to list; must not be <see cref="ItemId.None"/>.</param>
    /// <returns>True when the material is listed for this mod; false when this mod already reached
    /// <see cref="MaxMaterialsPerMod"/> for <paramref name="shape"/> or is unloading.</returns>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="shape"/> is not a valid <see cref="BuildShapeKind"/>.</exception>
    /// <exception cref="ArgumentException"><paramref name="material"/> is <see cref="ItemId.None"/>.</exception>
    /// <exception cref="KilnUnavailableException"><see cref="Capability"/> is off here.</exception>
    /// <exception cref="InvalidOperationException">Called outside mod code.</exception>
    [RequiresCapability(Capability)]
    public static bool Add(BuildShapeKind shape, ItemId material)
    {
        CheckShape(shape);
        if (material.IsNone) throw new ArgumentException("a material item is required", nameof(material));
        var t = Require();
        var mod = RequireMod("BuildMaterials.Add");
        var rc = t->Add(mod.Owner, (uint)shape, material.Value);
        return rc switch
        {
            BuildMaterialsNative.Ok => true,
            BuildMaterialsNative.BufferTooSmall or BuildMaterialsNative.Revoked => false,
            BuildMaterialsNative.Unavailable => throw ServiceCaps.Unavailable(Capability, "kiln.build.materials answered unavailable"),
            BuildMaterialsNative.InvalidArgument => throw new ArgumentException("kiln.build.materials refused the arguments"),
            _ => false,
        };
    }

    /// <summary>Removes <paramref name="material"/> from the calling mod's additions for <paramref name="shape"/>.
    /// Does not affect other mods' additions or the player's own owned stock. Any thread. Since 0.2.0-dev.33.45 (mod API 0.2.85).</summary>
    /// <param name="shape">Which shape kind's material list to update.</param>
    /// <param name="material">The material item id to remove; must not be <see cref="ItemId.None"/>.</param>
    /// <returns>True when this mod had added <paramref name="material"/> for <paramref name="shape"/> and it was removed;
    /// false when this mod had not added it or the service is unavailable.</returns>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="shape"/> is not a valid <see cref="BuildShapeKind"/>.</exception>
    /// <exception cref="ArgumentException"><paramref name="material"/> is <see cref="ItemId.None"/>.</exception>
    /// <exception cref="InvalidOperationException">Called outside mod code.</exception>
    public static bool Remove(BuildShapeKind shape, ItemId material)
    {
        CheckShape(shape);
        if (material.IsNone) throw new ArgumentException("a material item is required", nameof(material));
        var mod = RequireMod("BuildMaterials.Remove");
        var t = BuildMaterialsNative.Members;
        return t != null && t->Remove(mod.Owner, (uint)shape, material.Value) == BuildMaterialsNative.Ok;
    }

    /// <summary>Removes every material the calling mod added for <paramref name="shape"/>. Does not affect other mods'
    /// additions. Any thread. Since 0.2.0-dev.33.45 (mod API 0.2.85).</summary>
    /// <param name="shape">Which shape kind's material list to clear for this mod.</param>
    /// <returns>True when at least one entry of this mod was removed; false when none or unavailable.</returns>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="shape"/> is not a valid <see cref="BuildShapeKind"/>.</exception>
    /// <exception cref="InvalidOperationException">Called outside mod code.</exception>
    public static bool Clear(BuildShapeKind shape)
    {
        CheckShape(shape);
        var mod = RequireMod("BuildMaterials.Clear");
        var t = BuildMaterialsNative.Members;
        return t != null && t->Remove(mod.Owner, (uint)shape, 0) == BuildMaterialsNative.Ok;
    }

    /// <summary>Returns the materials the calling mod currently adds for <paramref name="shape"/>, in add order.
    /// Empty when none or when the service is unavailable. Any thread. Since 0.2.0-dev.33.45 (mod API 0.2.85).</summary>
    /// <param name="shape">Which shape kind's additions to read.</param>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="shape"/> is not a valid <see cref="BuildShapeKind"/>.</exception>
    /// <exception cref="InvalidOperationException">Called outside mod code.</exception>
    public static IReadOnlyList<ItemId> Get(BuildShapeKind shape)
    {
        CheckShape(shape);
        var mod = RequireMod("BuildMaterials.Get");
        return ReadItems(mod.Owner, shape);
    }

    /// <summary>Returns the deduplicated union of materials currently added by all mods for <paramref name="shape"/>,
    /// in registration order. Empty when none or when the service is unavailable. Any thread. Since 0.2.0-dev.33.45
    /// (mod API 0.2.85).</summary>
    /// <param name="shape">Which shape kind's combined additions to read.</param>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="shape"/> is not a valid <see cref="BuildShapeKind"/>.</exception>
    public static IReadOnlyList<ItemId> GetAll(BuildShapeKind shape)
    {
        CheckShape(shape);
        return ReadItems(0, shape);
    }

    private static IReadOnlyList<ItemId> ReadItems(ulong owner, BuildShapeKind shape)
    {
        var t = BuildMaterialsNative.Members;
        if (t == null) return [];
        uint total = 0;
        var rc = t->Get(owner, (uint)shape, null, 0, &total);
        if ((rc != BuildMaterialsNative.Ok && rc != BuildMaterialsNative.BufferTooSmall) || total == 0) return [];
        // Retry once if entries grew concurrently between the sizing call and the fill call.
        for (var attempt = 0; attempt < 2; attempt++)
        {
            var cap = Math.Min(total, 4096u);
            var raw = new uint[cap];
            uint next = 0;
            fixed (uint* p = raw) rc = t->Get(owner, (uint)shape, p, cap, &next);
            if (rc == BuildMaterialsNative.Ok || (rc == BuildMaterialsNative.BufferTooSmall && (attempt == 1 || cap >= 4096u)))
            {
                var n = (int)Math.Min(next, cap);
                var result = new ItemId[n];
                for (var i = 0; i < n; i++) result[i] = new ItemId(raw[i]);
                return result;
            }
            if (rc != BuildMaterialsNative.BufferTooSmall || next <= cap) break;
            total = next;
        }
        return [];
    }

    private static void CheckShape(BuildShapeKind shape)
    {
        if ((uint)shape >= BuildMaterialsNative.ShapeCount)
            throw new ArgumentOutOfRangeException(nameof(shape), shape, "shape must be Terrain, Wall or Roof");
    }

    private static ModContext RequireMod(string api)
    {
        var mod = ModContext.CurrentMod
            ?? throw new InvalidOperationException($"{api} must be called from mod code (OnLoad, a tick, a client tick, Client.Post work, an event handler or a Kiln task)");
        if (mod.Owner == 0)
            throw new InvalidOperationException($"{api}: mod '{mod.Info.Id}' has no native owner (it was not loaded by Kiln's host)");
        return mod;
    }

    private static BuildMaterialsNative.Table* Require()
    {
        Rows.Ensure();
        var t = BuildMaterialsNative.Members;
        if (t == null)
            throw ServiceCaps.Unavailable(Capability, BuildMaterialsNative.Header != null
                ? "this kiln.build.materials has an incompatible table size (a Kiln before 0.2.0-dev.33.45)"
                : "kiln.build.materials is not here");
        if (!Capabilities.Is(Capability)) throw ServiceCaps.Unavailable(Capability);
        return t;
    }

    private static void ReportRows()
    {
        if (BuildMaterialsNative.Members != null || Capabilities.TryGetRow(Capability, out _)) return;
        var h = BuildMaterialsNative.Header;
        if (h != null)
        {
            ServiceCaps.Report(Capability, CapabilityState.Unavailable, CapabilityReason.ServiceOlder,
                $"kiln.build.materials v{h->Version} has a {h->Size}-byte table without build-material list support");
            return;
        }
        var (reason, text) = ServiceCaps.Cause(CapabilityReason.ServiceMissing, "kiln.build.materials is not here", BuildMaterialsNative.Service);
        ServiceCaps.Report(Capability, CapabilityState.Unavailable, reason, text);
    }
}

/// <summary>kiln.build.materials v1 (native/core/abi/services/kiln_build_materials.h, 32 bytes). Byte-exact with the
/// header: Kiln.Api.Tests' BuildMaterialsTests check every size, offset and enum value.</summary>
internal static unsafe class BuildMaterialsNative
{
    public const string Service = "kiln.build.materials";
    public const uint Version = 1;
    public const uint ShapeCount = 3;
    public const int Ok = 0, InvalidArgument = 1, NotFound = 2, Unavailable = 3, BufferTooSmall = 5, Revoked = 6;

    /// <summary>KilnBuildMaterialsApi (32 bytes).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct Table
    {
        public ServiceHeader Header;
        public delegate* unmanaged[Cdecl]<ulong, uint, uint, int> Add;
        public delegate* unmanaged[Cdecl]<ulong, uint, uint, int> Remove;
        public delegate* unmanaged[Cdecl]<ulong, uint, uint*, uint, uint*, int> Get;
    }

    private sealed record Found(IKilnBackend Backend, nint Table);
    private static volatile Found? _found;

    public static ServiceHeader* Header
    {
        get
        {
            var backend = Backend.Current;
            if (_found is { } found && ReferenceEquals(found.Backend, backend)) return (ServiceHeader*)found.Table;
            var h = Services.Get<ServiceHeader>(Service, Version);
            if (h != null) _found = new Found(backend, (nint)h);
            return h;
        }
    }

    public static Table* Members
    {
        get
        {
            var h = Header;
            return h != null && h->Size >= (uint)sizeof(Table) ? (Table*)h : null;
        }
    }

    internal static void ResetForTests() => _found = null;
}
