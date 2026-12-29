// SPDX-License-Identifier: MIT
using System.Runtime.InteropServices;

namespace Kiln;

/// <summary>The generic foot solver on this game client's creatures. Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
public static partial class CreatureFeet
{
    /// <summary>The world Y in metres the look ahead gave this foot before the game's plane blend, as of the last
    /// completed client step. Null without a raised target, including a planted foot, an off state or an unavailable
    /// solver. Leg zero is the first chain in <see cref="FeetBlock.Legs"/>. Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
    [ClientOnly, AnyThread, RequiresCapability("creatures.foot_lead")]
    public static float? TargetHeight(EntityId creature, int leg) => FootLeadRuntime.TargetHeight(creature, leg);
}

// The graph already names its solver, its joints and where each stands. The lead itself stays out of the cook.
internal static unsafe class FootLeadRuntime
{
    [StructLayout(LayoutKind.Sequential)]
    internal struct Leg
    {
        internal float Seconds, Rest;
    }

    internal sealed record Setup(uint Solver, Leg[] Legs, bool FromBody, uint[] Off);

    internal static void Check(BlockContext ctx, FeetBlock feet, string path)
    {
        void Seconds(double value, string field)
        {
            if (!double.IsFinite(value) || value is < 0 or > 0.6)
                throw new BlockError(ctx.Block, $"{path}.{field}", "expected a lead of 0 to 0.6 seconds");
        }
        Seconds(feet.LeadSeconds, "leadSeconds");
        if (feet.LeadSecondsByFoot == null) return;
        foreach (var (name, value) in feet.LeadSecondsByFoot)
        {
            if (string.IsNullOrWhiteSpace(name) || feet.Legs == null || !feet.Legs.Any(chain => chain is { Count: > 0 } && chain[^1] == name))
                throw new BlockError(ctx.Block, $"{path}.leadSecondsByFoot[{name}]", "use the last joint of a chain in legs");
            Seconds(value, $"leadSecondsByFoot[{name}]");
        }
    }

    internal static Setup? Prepare(BlockContext ctx, FeetBlock feet, NpcCompiler.Graph graph)
    {
        if (feet.Mode == "planned" || graph.Feet is not { } solved || (feet.LeadSeconds == 0 && feet.LeadSecondsByFoot?.Values.Any(x => x > 0) != true))
            return null;
        Setup? Missing(string reason)
        {
            ctx.Warn("animation.feet", $"Foot lead is off for {graph.Name}. {reason} Cook the mod again with the matching feet.");
            return null;
        }
        if (feet.Legs == null || feet.Legs.Count != solved.Count)
            return Missing("The number of legs differs from the cooked solver.");
        var legs = new Leg[solved.Count];
        for (var i = 0; i < legs.Length; ++i)
        {
            if (feet.Legs[i] is not { Count: > 0 } chain) return Missing($"Leg {i} has no foot joint.");
            var name = chain[^1];
            var seconds = feet.LeadSecondsByFoot?.GetValueOrDefault(name, feet.LeadSeconds) ?? feet.LeadSeconds;
            if (seconds == 0) continue;
            if (graph.Joints is not { } joints || graph.JointRest is not { } rest)
                return Missing("The cooked graph needs joints and jointRest.");
            var at = 0;
            while (at < joints.Count && joints[at] != name) ++at;
            if (at == joints.Count || at >= rest.Count) return Missing($"The cooked graph has no rest position for {name}.");
            legs[i] = new Leg { Seconds = (float)seconds, Rest = rest[at].Pos.Y };
        }
        if (!legs.Any(x => x.Seconds > 0)) return null;
        var off = new List<uint>();
        foreach (var state in feet.Off ?? [])
        {
            if (string.IsNullOrWhiteSpace(state)) return Missing("An off state name is empty.");
            // Same lookup as anicook.blocks._feet / anicook.feet.off_values, including engine names ("fall") and "stagger".
            if (!graph.States.TryGetValue(state, out var row) &&
                !(string.Equals(state, "stagger", StringComparison.OrdinalIgnoreCase) && graph.States.TryGetValue("Stagger", out row)))
            {
                row = graph.States.Values.FirstOrDefault(x => string.Equals(x.Engine, state, StringComparison.OrdinalIgnoreCase));
                if (row.Engine == null) return Missing($"The cooked graph has no state named {state}.");
            }
            if (!off.Contains(row.Hash)) off.Add(row.Hash);
        }
        return new Setup(solved.Solver, legs, feet.LeadFromBody, off.ToArray());
    }

    // kiln.internal.foot_lead in native/services/creatures/foot_lead.cpp. The native side copies both arrays.
    [StructLayout(LayoutKind.Sequential)]
    internal struct Table
    {
        internal uint Size, Version;
        internal delegate* unmanaged[Cdecl]<ulong, Guid*, uint, Leg*, uint, uint, uint*, uint, int> Set;
        internal delegate* unmanaged[Cdecl]<ulong, Guid*, uint, Leg*, uint*, int> Get;
        internal delegate* unmanaged[Cdecl]<uint, uint, float*, int> Target;
        internal delegate* unmanaged[Cdecl]<ulong, void> Forget;
    }

    [ThreadStatic] internal static nint? TableForTests;
    private static int _warned;
    private static Table* Native
    {
        get
        {
            var t = (Table*)(TableForTests ?? BlocksBridge.ServiceTable("kiln.internal.foot_lead", 1));
            return t != null && t->Size >= sizeof(Table) && t->Version == 1 &&
                t->Set != null && t->Get != null && t->Target != null && t->Forget != null ? t : null;
        }
    }

    internal static void Add(ModBlocks mod, Guid template, Setup setup)
    {
        if (!NpcServerSide.IsClient() || mod.Owner == 0) return;
        var table = Native;
        if (table == null)
        {
            if (Interlocked.Exchange(ref _warned, 1) == 0)
                BlocksBridge.Log(LogLevel.Warn, "Foot lead is off. This client lacks kiln.creatures' foot lead table.");
            return;
        }
        fixed (Leg* legs = setup.Legs)
        fixed (uint* off = setup.Off)
        {
            if (table->Set(mod.Owner, &template, setup.Solver, legs, (uint)setup.Legs.Length, setup.FromBody ? 1u : 0u,
                    off, (uint)setup.Off.Length) == 0)
                mod.HasFootLead = true;
        }
    }

    internal static void Forget(ModBlocks mod)
    {
        if (!mod.HasFootLead) return;
        mod.HasFootLead = false;
        var table = Native;
        if (table == null) return;
        if (mod.Owner != 0) table->Forget(mod.Owner);
        if (mod.DataOwner is > 0 and var dataOwner && dataOwner != mod.Owner) table->Forget(dataOwner);
    }

    internal static float? TargetHeight(EntityId creature, int leg)
    {
        if (creature.IsNone || leg is < 0 or >= 255 || !NpcServerSide.IsClient()) return null;
        var t = Native;
        float y;
        return t != null && t->Target(creature.Value, (uint)leg, &y) == 0 && float.IsFinite(y) ? y : null;
    }
}
