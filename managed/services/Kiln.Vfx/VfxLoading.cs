// SPDX-License-Identifier: MIT
// Vfx.Prepare, Vfx.LoadInfo and VfxUsage.Pictures (since 1.1.1): when an effect is loaded, and what the effects' textures take on this
// client (kiln_vfx.h prepare, load_info, picture_use; docs/kiln/services/vfx.md "Is it loaded?").
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Kiln;

/// <summary>Where an effect's textures and data are (<see cref="VfxLoadInfo.State"/>). Since 1.1.1.</summary>
public enum VfxLoadState
{
    /// <summary>Not in graphics memory. Its next play loads it and starts a few frames late.</summary>
    Unloaded,
    /// <summary>On its way.</summary>
    Loading,
    /// <summary>There: a play shows at once.</summary>
    Loaded,
}

/// <summary>Whether an effect is loaded on this client, and what keeps it so (<see cref="Vfx.LoadInfo"/>). Since 1.1.1.</summary>
public readonly record struct VfxLoadInfo
{
    /// <summary>Where it is now. An effect nobody plays or keeps can stay loaded for a long time, until another needs the room.</summary>
    public VfxLoadState State { get; init; }

    /// <summary>Kiln keeps it loaded for the session: every effect block while all of them fit, else those there is room for, and what
    /// <see cref="Vfx.Preload"/> asked for.</summary>
    public bool Held { get; init; }

    /// <summary>How many seconds your mod's <see cref="Vfx.Prepare"/> still keeps it loaded, 0 without one.</summary>
    public float PreparedSeconds { get; init; }

    /// <summary>How many different textures it has. Null for an effect Kiln did not build, the game's own for example.</summary>
    public int? Pictures { get; init; }

    /// <summary>The graphics memory those take on this card, in bytes. One it shares with another effect counts in full. Null as
    /// <see cref="Pictures"/>.</summary>
    public long? PictureBytes { get; init; }
}

/// <summary>The game's effect texture pool on this client (<see cref="VfxUsage.Pictures"/>). Since 1.1.1.</summary>
public readonly record struct VfxPictureUse
{
    /// <summary>How large the pool is, in bytes. The game's own effects use it too.</summary>
    public long PoolBytes { get; init; }

    /// <summary>What of it is free now. Little is normal: effects nobody plays stay in it until another needs the room.</summary>
    public long FreeBytes { get; init; }

    /// <summary>What the textures of all mods' effects take together, loaded or not.</summary>
    public long ModBytes { get; init; }

    /// <summary>What the textures of the effects take that Kiln keeps loaded.</summary>
    public long HeldBytes { get; init; }

    /// <summary>How many textures the pool has places for.</summary>
    public int Slots { get; init; }

    /// <summary>How many of those are taken.</summary>
    public int SlotsUsed { get; init; }

    /// <summary>The effects of all mods don't fit at once, so some load when they first play and make room for each other.</summary>
    public bool TakesTurns { get; init; }
}

public static unsafe partial class Vfx
{
    /// <summary>Loads an effect now and keeps it loaded for <paramref name="seconds"/>, so that a play in that time shows at once: when a boss
    /// raises the staff, not when the spell lands. It matters for an effect that is not kept anyway (<see cref="VfxLoadInfo.Held"/>). When
    /// the time is over it stays until another effect needs the room. Calling again starts the time again, 0 takes it back. Ends when your mod unloads or
    /// the world closes. It asks for room as a play does: where what plays takes all of it, nothing loads. Read it back with
    /// <see cref="LoadInfo"/>. This game client only: a server answers false. Since 1.1.1.</summary>
    /// <param name="vfx">The effect.</param>
    /// <param name="seconds">0 to 600.</param>
    /// <returns>True: taken (a game name that is not looked up yet waits for that). False: on a server, seconds out of range, an effect the
    /// game doesn't have, 1,024 effects prepared already, or Kiln can't reach the game's effects.</returns>
    /// <seealso cref="LoadInfo"/>
    [AnyThread, ClientOnly, MethodImpl(MethodImplOptions.NoInlining), System.Security.DynamicSecurityMethod]
    public static bool Prepare(VfxId vfx, float seconds = 30)
    {
        if (!(seconds is >= 0 and <= 600) || !ModContext.TryCaller("Vfx.Prepare", Assembly.GetCallingAssembly(), out var mod) || mod is null) return false;
        var table = VfxNative.Loading;
        if (table == null || table->Prepare == null) return false;
        var owner = mod.Owner;
        if (vfx.Guid == Guid.Empty && vfx.GameName is { } name)
        {
            VfxNames.WhenResolved(name, g => Send(g));
            return true;
        }
        return Send(vfx.Guid);

        bool Send(Guid g) => g != Guid.Empty && table->Prepare(owner, &g, seconds) == VfxNative.Ok;
    }

    /// <summary>Whether an effect is loaded on this client, what keeps it so and what its textures take. Null on a server, for an effect the
    /// game doesn't have (or a game name not looked up yet), before the game has set its effects up, and on a game build where Kiln can't read it
    /// (<c>Capabilities.Why("vfx.texture_turns")</c>). Since 1.1.1.</summary>
    /// <seealso cref="Prepare"/>
    [AnyThread, ClientOnly, MethodImpl(MethodImplOptions.NoInlining), System.Security.DynamicSecurityMethod]
    public static VfxLoadInfo? LoadInfo(VfxId vfx)
    {
        if (!ModContext.TryCaller("Vfx.LoadInfo", Assembly.GetCallingAssembly(), out var mod)) return null;
        var table = VfxNative.Loading;
        var guid = vfx.Guid;
        if (table == null || table->LoadInfo == null || guid == Guid.Empty) return null;
        VfxNative.LoadAnswer info = new() { Size = (uint)sizeof(VfxNative.LoadAnswer) };
        if (table->LoadInfo(mod?.Owner ?? 0, &guid, &info) != VfxNative.Ok) return null;
        var pictures = (info.Flags & VfxNative.LoadPictures) != 0;
        return new VfxLoadInfo
        {
            State = (VfxLoadState)info.State,
            Held = (info.Flags & VfxNative.LoadHeld) != 0,
            PreparedSeconds = info.PreparedMs / 1000f,
            Pictures = pictures ? (int)info.Pictures : null,
            PictureBytes = pictures ? (long)info.PictureBytes : null,
        };
    }

    private static VfxPictureUse? ReadPictures()
    {
        var table = VfxNative.Loading;
        VfxNative.PictureAnswer p = new() { Size = (uint)sizeof(VfxNative.PictureAnswer) };
        if (table == null || table->PictureUse == null || table->PictureUse(&p) != VfxNative.Ok) return null;
        return new VfxPictureUse
        {
            PoolBytes = (long)p.PoolBytes,
            FreeBytes = (long)p.FreeBytes,
            ModBytes = (long)p.ModBytes,
            HeldBytes = (long)p.HeldBytes,
            Slots = (int)p.Slots,
            SlotsUsed = (int)p.SlotsUsed,
            TakesTurns = p.TakesTurns != 0,
        };
    }
}

internal static unsafe partial class VfxNative
{
    public const uint LoadHeld = 1, LoadPictures = 2;

    /// <summary>KilnVfxLoadInfo.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct LoadAnswer
    {
        public uint Size, State, Flags, PreparedMs;
        public ulong PictureBytes;
        public uint Pictures, Pad;
    }

    /// <summary>KilnVfxPictureUse.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct PictureAnswer
    {
        public uint Size, TakesTurns;
        public ulong PoolBytes, FreeBytes, ModBytes, HeldBytes;
        public uint Slots, SlotsUsed;
    }

    /// <summary>The table with what 1.1.1 appended (kiln_vfx.h).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct LoadingTable
    {
        public CullingTable Culling;
        public delegate* unmanaged[Cdecl]<ulong, Guid*, float, int> Prepare;
        public delegate* unmanaged[Cdecl]<ulong, Guid*, LoadAnswer*, int> LoadInfo;
        public delegate* unmanaged[Cdecl]<PictureAnswer*, int> PictureUse;
    }

    /// <summary>The same table, or null: no kiln.vfx here, or one older than 1.1.1.</summary>
    public static LoadingTable* Loading
    {
        get
        {
            var t = T;
            return t != null && t->Header.Size >= sizeof(LoadingTable) ? (LoadingTable*)t : null;
        }
    }
}
