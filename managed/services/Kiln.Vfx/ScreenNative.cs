// SPDX-License-Identifier: MIT
// Mirror of native/core/abi/services/kiln_screen.h (kiln.screen v1). Layouts are checked by size at run time.
using System.Runtime.InteropServices;

namespace Kiln;

internal static unsafe class ScreenNative
{
    public const string Name = "kiln.screen";
    public const uint Version = 1;

    [StructLayout(LayoutKind.Sequential)]
    public struct Effect
    {
        public uint Size;
        public int Order;
        public float Strength, FadeIn, Seconds, FadeOut, Exposure, Contrast, Saturation, Gamma, Temperature;
        public fixed float Tint[4];
        public fixed float Vignette[4];
        public float VignetteRadius, VignetteSoftness;
        public fixed float Fill[4];
    }

    /// <summary>The effect with its place and its distance (since 1.1.1), 120 bytes. <see cref="Effect"/> stays the v1 prefix; its Size says how
    /// much kiln.screen reads.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct PlacedEffect
    {
        public Effect V1;
        public uint Place;
        public float DistanceFrom, DistanceFull, DistanceSky;
        public uint DistanceAround;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct Status
    {
        public uint Size;
        public byte Enabled, Ready, Transfer, Reserved;
        public uint Playing, Format, Width, Height;
        public ulong Plays, Refused, Frames, Skipped;
        public double PipelineMs;
        public fixed byte Reason[128];
    }

    /// <summary>The status with the place under the game's UI (since 1.1.1), 384 bytes.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct WorldStatus
    {
        public Status V1;
        public byte Available;
        public fixed byte Reserved[3];
        public uint Playing;
        public ulong Frames;
        public uint Width, Height;
        public float GpuMs;
        public uint Reserved2;
        public fixed byte WorldReason[160];
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct Table
    {
        public ServiceHeader Header;
        public delegate* unmanaged[Cdecl]<Status*, int> GetStatus;
        public delegate* unmanaged[Cdecl]<ulong, Effect*, uint> Play;
        public delegate* unmanaged[Cdecl]<uint, int, int> Stop;
        public delegate* unmanaged[Cdecl]<uint, float, int> SetStrength;
        public delegate* unmanaged[Cdecl]<uint, int> IsPlaying;
        public delegate* unmanaged[Cdecl]<ulong, int, uint> StopOwner;
    }

    public static (int Effect, int Status, int Table) Sizes => (sizeof(Effect), sizeof(Status), sizeof(Table));

    /// <summary>kiln_screen.h's KilnScreenEffectInfo (since 1.0), 24 bytes: one effect read back.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct Info
    {
        public uint Size;
        public float Strength, Shown;
        public uint Phase;
        public double SecondsIn;
    }

    /// <summary>The table with effect_info, appended in 1.0 after the backdrop's slots (Kiln.Ui's UiBackdrop mirrors those). <see cref="Table"/>
    /// stays the v1 prefix every kiln.screen has; effect_info is used only when the header's size covers it (<see cref="EffectInfoFn"/>).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct InfoTable
    {
        public Table V1;
        public void* Backdrop, BackdropStatus;
        public delegate* unmanaged[Cdecl]<uint, Info*, int> EffectInfo;
    }

    /// <summary>The table with effect_of (since 1.1.1), which says too that kiln.screen knows places: used only when the header's size covers it
    /// (<see cref="EffectOfFn"/>).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct PlacesTable
    {
        public InfoTable V1;
        public delegate* unmanaged[Cdecl]<uint, PlacedEffect*, int> EffectOf;
    }

    /// <summary>kiln.screen's effect_of (since 1.1.1), or null: no kiln.screen here, or one older than that.</summary>
    public static delegate* unmanaged[Cdecl]<uint, PlacedEffect*, int> EffectOfFn
    {
        get
        {
            var t = T;
            if (t == null || sizeof(PlacedEffect) != 120 || sizeof(WorldStatus) != 384 || t->Header.Size < (uint)sizeof(PlacesTable)) return null;
            return ((PlacesTable*)t)->EffectOf;
        }
    }

    /// <summary>The effect <paramref name="handle"/> plays, or null: no kiln.screen with effect_of here, no such effect, or it has ended.</summary>
    public static PlacedEffect? ReadEffect(uint handle)
    {
        var f = EffectOfFn;
        if (f == null) return null;
        PlacedEffect e = default;
        e.V1.Size = (uint)sizeof(PlacedEffect);
        return f(handle, &e) == 0 ? e : null;
    }

    /// <summary>The status, the place under the game's UI included where kiln.screen knows it.</summary>
    public static WorldStatus ReadStatus(Table* t)
    {
        WorldStatus s = default;
        s.V1.Size = (uint)(EffectOfFn != null ? sizeof(WorldStatus) : sizeof(Status));
        t->GetStatus(&s.V1);
        return s;
    }

    /// <summary>kiln.screen's effect_info (since 1.0), or null: no kiln.screen here, or one older than that.</summary>
    public static delegate* unmanaged[Cdecl]<uint, Info*, int> EffectInfoFn
    {
        get
        {
            var t = T;
            if (t == null || sizeof(Info) != 24 || t->Header.Size < (uint)((int)Marshal.OffsetOf<InfoTable>(nameof(InfoTable.EffectInfo)) + sizeof(nint))) return null;
            return ((InfoTable*)t)->EffectInfo;
        }
    }

    /// <summary>What effect_info says of <paramref name="handle"/>, or null: no kiln.screen with effect_info here, no such effect, or it has
    /// ended.</summary>
    public static Info? ReadInfo(uint handle)
    {
        var f = EffectInfoFn;
        if (f == null) return null;
        var i = new Info { Size = (uint)sizeof(Info) };
        return f(handle, &i) == 0 ? i : null;
    }

    private static Table* _table;
    private static int _looked;

    /// <summary>The kiln.screen table, or null (dedicated server, kiln-screen.dll missing, or off by kiln/config/screen.json).</summary>
    public static Table* T
    {
        get
        {
            if (_table != null) return _table;
            if (Volatile.Read(ref _looked) != 0) return null;
            var t = Services.Get<Table>(Name, Version);
            if (t != null && (t->Header.Size < (uint)sizeof(Table) || Sizes != (100, 192, 56)))
            {
                ScreenLog.Warn($"kiln.screen's table is {t->Header.Size} bytes and this Kiln.Vfx expects {sizeof(Table)}: screen effects are off");
                t = null;
            }
            _table = t;
            Volatile.Write(ref _looked, 1);
            return _table;
        }
    }

    /// <summary>What kiln_screen_effect_defaults gives, with the effect's fields over it. The effect has been checked.</summary>
    public static Effect From(ScreenEffect e)
    {
        var n = new Effect
        {
            Size = (uint)sizeof(Effect),
            Order = e.Order ?? 0,
            Strength = e.Strength ?? 1,
            FadeIn = e.FadeIn ?? 0,
            Seconds = e.Seconds ?? -1,
            FadeOut = e.FadeOut ?? 0,
            Exposure = e.Exposure ?? 0,
            Contrast = e.Contrast ?? 1,
            Saturation = e.Saturation ?? 1,
            Gamma = e.Gamma ?? 1,
            Temperature = e.Temperature ?? 0,
            VignetteRadius = e.Vignette?.Radius ?? 0.5f,
            VignetteSoftness = e.Vignette?.Softness ?? 0.5f,
        };
        Colour(n.Tint, e.Tint?.Color, e.Tint?.Amount ?? 0, (1, 1, 1));
        Colour(n.Vignette, e.Vignette?.Color, e.Vignette is { } v ? v.Amount ?? 1 : 0, (0, 0, 0));
        Colour(n.Fill, e.Fill?.Color, e.Fill?.Amount ?? 0, (0, 0, 0));
        return n;
    }

    /// <summary><see cref="From"/>, with the place and the distance.</summary>
    public static PlacedEffect Placed(ScreenEffect e)
    {
        var n = new PlacedEffect
        {
            V1 = From(e),
            Place = (uint)(e.Place ?? (e.Distance != null ? ScreenPlace.World : ScreenPlace.Screen)),
            DistanceFrom = e.Distance?.FromOrDefault ?? 0,
            DistanceFull = e.Distance?.FullOrDefault ?? -1,
            DistanceSky = e.Distance?.SkyOrDefault ?? 1,
            DistanceAround = (uint)(e.Distance?.Around ?? ScreenAround.Player),
        };
        n.V1.Size = (uint)sizeof(PlacedEffect);
        return n;
    }

    /// <summary>The effect as a mod would write it: every number that has a value of its own, and no tint, vignette, fill or distance where there
    /// is none.</summary>
    public static ScreenEffect ToEffect(in PlacedEffect p)
    {
        var n = p.V1;
        return new ScreenEffect
        {
            Order = n.Order, Strength = n.Strength, FadeIn = n.FadeIn, Seconds = n.Seconds < 0 ? null : n.Seconds, FadeOut = n.FadeOut,
            Exposure = n.Exposure, Contrast = n.Contrast, Saturation = n.Saturation, Gamma = n.Gamma, Temperature = n.Temperature,
            Tint = Colour(n.Tint),
            Vignette = n.Vignette[3] > 0 ? new ScreenVignette { Color = Hex(n.Vignette), Amount = n.Vignette[3], Radius = n.VignetteRadius, Softness = n.VignetteSoftness } : null,
            Fill = Colour(n.Fill),
            Place = p.Place == (uint)ScreenPlace.World ? ScreenPlace.World : ScreenPlace.Screen,
            Distance = p.DistanceFull < 0 ? null : new ScreenDistance
            {
                From = p.DistanceFrom, Full = p.DistanceFull, Sky = p.DistanceSky, Around = p.DistanceAround == (uint)ScreenAround.Camera ? ScreenAround.Camera : ScreenAround.Player,
            },
        };
        static ScreenColor? Colour(float* c) => c[3] > 0 ? new ScreenColor(Hex(c), c[3]) : null;
        static string Hex(float* c) => $"#{Byte(c[0]):x2}{Byte(c[1]):x2}{Byte(c[2]):x2}";
        static int Byte(float v) => (int)MathF.Round(Math.Clamp(v, 0, 1) * 255);
    }

    private static void Colour(float* to, string? text, float amount, (float R, float G, float B) fallback)
    {
        var c = text != null && ScreenColor.TryParse(text, out var rgb) ? rgb : fallback;
        to[0] = c.R;
        to[1] = c.G;
        to[2] = c.B;
        to[3] = amount;
    }
}

internal static class ScreenLog
{
    public static void Info(string text) => Backend.Current.Log(0, LogLevel.Info, "screen: " + text);
    public static void Warn(string text) => Backend.Current.Log(0, LogLevel.Warn, "screen: " + text);
    public static void Debug(string text) => Backend.Current.Log(0, LogLevel.Debug, "screen: " + text);
}
