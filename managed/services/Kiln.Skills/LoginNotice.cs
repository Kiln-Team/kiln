// SPDX-License-Identifier: MIT
// Kiln.Skills: a player whose skill tree cost more than their skill points at a join gave levels back (the login guard,
// native/services/skills/trim_afford.h) and is told how many, once they are in the world.
using System.Runtime.InteropServices;

namespace Kiln;

internal static unsafe class LoginNotice
{
    // Mirror of native/services/skills/kiln_skills_internal.h (kiln.internal.skills v1), Kiln-internal.
    internal const string Service = "kiln.internal.skills";

    [StructLayout(LayoutKind.Sequential)]
    internal struct Trim
    {
        public uint Entity, Levels;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Api
    {
        public ServiceHeader Header;
        public uint LayoutSize, Reserved;
        public delegate* unmanaged[Cdecl]<Trim*, uint, uint> TakeTrims;
    }

    private const int MaxTries = 60;  // about 100 s: a slow join; then the player has left
    private static readonly List<(EntityId Player, int Levels, int Tries)> Waiting = [];

    /// <summary>From the skills service tick, every 50 steps.</summary>
    internal static void Tick()
    {
        foreach (var (player, levels) in Take()) Waiting.Add((player, levels, 0));
        for (var i = Waiting.Count - 1; i >= 0; --i)
        {
            var (player, levels, tries) = Waiting[i];
            if (tries >= MaxTries || Tell(player, levels)) Waiting.RemoveAt(i);
            else Waiting[i] = (player, levels, tries + 1);
        }
    }

    /// <summary>The players whose trees gave levels back since the last call, and how many levels.</summary>
    internal static List<(EntityId Player, int Levels)> Take()
    {
        var list = new List<(EntityId, int)>();
        var t = Services.Get<Api>(Service, 1);
        if (t == null || t->LayoutSize != (uint)sizeof(Api) || t->TakeTrims == null) return list;
        var buf = stackalloc Trim[16];
        uint n;
        do
        {
            n = t->TakeTrims(buf, 16);
            for (var i = 0; i < n; ++i) list.Add((new EntityId(buf[i].Entity), (int)buf[i].Levels));
        } while (n == 16);
        return list;
    }

    internal static string Words(int levels) => KilnText.Plural("talents.trimmed", levels);

    // False: not in the world yet, so asked again.
    private static bool Tell(EntityId player, int levels)
    {
        try
        {
            if (!Players.IsPlayer(player)) return false;
            if (Kiln.Client.Available && Kiln.Client.IsHosting && TalentNet.IsHostEntity(player))
            {
                Hud.Toast(Words(levels), ToastKind.Warning, 10);
                return true;
            }
            return Chat.Available && Chat.Tell(player, Words(levels));  // in the server's language
        }
        catch (Exception ex)
        {
            SkillsInternals.Warn($"skill levels given back at a join: player {player} is not told: {ex.Message}");
            return true;
        }
    }
}
