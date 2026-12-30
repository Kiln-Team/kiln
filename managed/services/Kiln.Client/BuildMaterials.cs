// SPDX-License-Identifier: MIT
// Kiln.BuildMaterials: a mod's own materials in the build menu's list for wall, roof or terrain shapes
// (kiln.build.materials, native/core/abi/services/kiln_build_materials.h, served by kiln-tools). Since 0.2.0-dev.33.45.
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Kiln;

/// <summary>A kind of building shape: each has its own list of materials in the build menu (<see cref="BuildMaterials"/>).
/// Since 0.2.0-dev.33.45 (mod API 0.2.85).</summary>
public enum BuildShapeKind : uint
{
    /// <summary>Terrain shapes, and the terrain materials.</summary>
    Terrain = 0,

    /// <summary>Walls, floors, stairs and every other building shape that is no roof.</summary>
    Wall = 1,

    /// <summary>Roof shapes, and the roof materials.</summary>
    Roof = 2,
}

/// <summary>
/// Puts more materials into the list the build menu offers for a kind of shape (wall, roof or terrain), also ones the
/// player doesn't have, and takes them out again. Client only. Since 0.2.0-dev.33.45 (mod API 0.2.85).
/// </summary>
/// <remarks>
/// <para>The game keeps a selected material only while this list has it, so add a material before you select it with
/// <see cref="BuildingInput.Select"/>. A material the player doesn't have should show with the count 0, behind the
/// player's own, in every tab of the list. One the player has stays where it is, with its count.</para>
/// <para><b>What the game accepts is not changed.</b> A wall or roof shape takes only the materials of its own group (its
/// <c>VoxelBlueprintMaterialPool</c>): wall materials on walls, roof materials on roofs. Any other material can stand in
/// the list, but once it is selected the game shows no preview and places nothing. The cost, the player's stock and
/// materials the player has no right to (a DLC's) stay the game's too: a server mod can make building free
/// (<c>PlayerRules.BuildCost = 0</c>). The guide has the other ways: docs/kiln/modding/building-input.md.</para>
/// <para><b>Room.</b> The game's list has 105 places, 64 on game builds 26404966 and 26430625. The player's own materials
/// come first, then the added ones in the order they were added; a few places stay free for the game. What doesn't fit
/// isn't shown, and kiln.log says so once. <c>GameInput.AmmoOf(AmmoKinds.BuildingMaterial)</c> (Kiln.Ui) reads what the
/// list shows.</para>
/// <para>Each mod has its own list. A material stays while any mod lists it, a mod's list ends when the mod unloads, and
/// a call after the mod unloaded does nothing. Kiln doesn't check the item: an id that is no material does nothing useful,
/// and breaks nothing. Any thread; nothing here waits for the game. Not checked in a real game yet: tell us what you
/// see.</para>
/// </remarks>
/// <example><code>
/// if (!BuildMaterials.Available || !BuildingInput.Available) return;  // Capabilities.Why(BuildMaterials.Capability) says why
/// BuildMaterials.Add(BuildShapeKind.Wall, palmWoodBlock);
/// var r = BuildingInput.Select(wallShape, slot: 0, material: palmWoodBlock);
/// </code></example>
[ClientOnly]
[AnyThread]
public static unsafe class BuildMaterials
{
    /// <summary>The capability row: on in a game client whose material list Kiln knows; off on a dedicated server.</summary>
    public const string Capability = "client.build_materials";

    internal static readonly ServiceCapRows Rows = new(BuildMaterialsNative.Service, ReportRows);

    static BuildMaterials() => Rows.Ensure();

    /// <summary>Materials can be added here: a game client, and <see cref="Capability"/> is on. Any thread; never
    /// throws.</summary>
    [CapabilityGuard(Capability)]
    public static bool Available => BuildMaterialsNative.Members != null && Capabilities.Is(Capability);

    /// <summary>Lists <paramref name="material"/> for <paramref name="shape"/> until this mod removes it or unloads. Any
    /// thread. Since 0.2.0-dev.33.45 (mod API 0.2.85).</summary>
    /// <param name="shape">The kind of shape whose list gets the material.</param>
    /// <param name="material">The material's item, as the player carries it.</param>
    /// <returns>True when this mod lists the material now, also when it did before; false when the mod has unloaded.
    /// Whether the menu has room for it: <see cref="BuildMaterials"/>.</returns>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="shape"/> is no <see cref="BuildShapeKind"/>.</exception>
    /// <exception cref="ArgumentException"><paramref name="material"/> is <see cref="ItemId.None"/>.</exception>
    /// <exception cref="KilnUnavailableException"><see cref="Capability"/> is off here; the message says why.</exception>
    /// <exception cref="InvalidOperationException">Called outside mod code.</exception>
    [RequiresCapability(Capability)]
    [MethodImpl(MethodImplOptions.NoInlining), System.Security.DynamicSecurityMethod]
    public static bool Add(BuildShapeKind shape, ItemId material)
    {
        if (!ModContext.TryCaller("BuildMaterials.Add", Assembly.GetCallingAssembly(), out var mod)) return false;
        CheckShape(shape);
        if (material.IsNone) throw new ArgumentException("a material item is required", nameof(material));
        var t = Require();
        mod = RequireMod(mod, "BuildMaterials.Add");
        return t->Add(mod.Owner, (uint)shape, material.Value) switch
        {
            BuildMaterialsNative.Ok => true,
            BuildMaterialsNative.Unavailable => throw ServiceCaps.Unavailable(Capability, "kiln.build.materials answered unavailable"),
            _ => false,  // the mod is unloading
        };
    }

    /// <summary>Takes <paramref name="material"/> out of this mod's list for <paramref name="shape"/>. Another mod's entry
    /// and what the player carries stay. Any thread. Since 0.2.0-dev.33.45 (mod API 0.2.85).</summary>
    /// <param name="shape">The kind of shape.</param>
    /// <param name="material">The material's item.</param>
    /// <returns>True when this mod listed it; false when it did not, when the mod has unloaded, or when Kiln has no such
    /// list here.</returns>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="shape"/> is no <see cref="BuildShapeKind"/>.</exception>
    /// <exception cref="ArgumentException"><paramref name="material"/> is <see cref="ItemId.None"/>.</exception>
    /// <exception cref="InvalidOperationException">Called outside mod code.</exception>
    [MethodImpl(MethodImplOptions.NoInlining), System.Security.DynamicSecurityMethod]
    public static bool Remove(BuildShapeKind shape, ItemId material)
    {
        if (!ModContext.TryCaller("BuildMaterials.Remove", Assembly.GetCallingAssembly(), out var mod)) return false;
        CheckShape(shape);
        if (material.IsNone) throw new ArgumentException("a material item is required", nameof(material));
        mod = RequireMod(mod, "BuildMaterials.Remove");
        var t = BuildMaterialsNative.Members;
        return t != null && t->Remove(mod.Owner, (uint)shape, material.Value) == BuildMaterialsNative.Ok;
    }

    /// <summary>Takes every material of this mod out of the list for <paramref name="shape"/>. Any thread. Since
    /// 0.2.0-dev.33.45 (mod API 0.2.85).</summary>
    /// <param name="shape">The kind of shape.</param>
    /// <returns>True when this mod listed at least one; false otherwise or when the mod has unloaded.</returns>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="shape"/> is no <see cref="BuildShapeKind"/>.</exception>
    /// <exception cref="InvalidOperationException">Called outside mod code.</exception>
    [MethodImpl(MethodImplOptions.NoInlining), System.Security.DynamicSecurityMethod]
    public static bool Clear(BuildShapeKind shape)
    {
        if (!ModContext.TryCaller("BuildMaterials.Clear", Assembly.GetCallingAssembly(), out var mod)) return false;
        CheckShape(shape);
        mod = RequireMod(mod, "BuildMaterials.Clear");
        var t = BuildMaterialsNative.Members;
        return t != null && t->Remove(mod.Owner, (uint)shape, 0) == BuildMaterialsNative.Ok;
    }

    /// <summary>The materials this mod lists for <paramref name="shape"/>, in the order it added them; empty when none,
    /// when the mod has unloaded, or when Kiln has no such list here. Any thread. Since 0.2.0-dev.33.45 (mod API
    /// 0.2.85).</summary>
    /// <param name="shape">The kind of shape.</param>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="shape"/> is no <see cref="BuildShapeKind"/>.</exception>
    /// <exception cref="InvalidOperationException">Called outside mod code.</exception>
    [MethodImpl(MethodImplOptions.NoInlining), System.Security.DynamicSecurityMethod]
    public static IReadOnlyList<ItemId> Get(BuildShapeKind shape)
    {
        if (!ModContext.TryCaller("BuildMaterials.Get", Assembly.GetCallingAssembly(), out var mod)) return [];
        CheckShape(shape);
        mod = RequireMod(mod, "BuildMaterials.Get");
        return ReadItems(mod.Owner, shape);
    }

    /// <summary>The materials all mods together list for <paramref name="shape"/>, each once, in the order they were added:
    /// the order the menu shows them in. Empty when the calling mod has unloaded. Any thread. Since 0.2.0-dev.33.45 (mod
    /// API 0.2.85).</summary>
    /// <param name="shape">The kind of shape.</param>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="shape"/> is no <see cref="BuildShapeKind"/>.</exception>
    [MethodImpl(MethodImplOptions.NoInlining), System.Security.DynamicSecurityMethod]
    public static IReadOnlyList<ItemId> GetAll(BuildShapeKind shape)
    {
        if (!ModContext.TryReader("BuildMaterials.GetAll", Assembly.GetCallingAssembly(), out _)) return [];
        CheckShape(shape);
        return ReadItems(0, shape);
    }

    private static IReadOnlyList<ItemId> ReadItems(ulong owner, BuildShapeKind shape)
    {
        var t = BuildMaterialsNative.Members;
        if (t == null) return [];
        var raw = Array.Empty<uint>();
        while (true)
        {
            uint total = 0;
            int rc;
            fixed (uint* p = raw) rc = t->Get(owner, (uint)shape, p, (uint)raw.Length, &total);
            if (rc == BuildMaterialsNative.Ok) return Array.ConvertAll(raw[..(int)total], v => new ItemId(v));
            if (rc != BuildMaterialsNative.BufferTooSmall || total <= raw.Length) return [];
            raw = new uint[total];
        }
    }

    private static void CheckShape(BuildShapeKind shape)
    {
        if ((uint)shape >= BuildMaterialsNative.ShapeCount)
            throw new ArgumentOutOfRangeException(nameof(shape), shape, "shape must be Terrain, Wall or Roof");
    }

    private static ModContext RequireMod(ModContext? mod, string api)
    {
        if (mod is null)
            throw new InvalidOperationException($"{api} must be called from mod code (OnLoad, a tick, a client tick, Client.Post work, an event handler or a Kiln task)");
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
