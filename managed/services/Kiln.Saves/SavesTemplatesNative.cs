// SPDX-License-Identifier: MIT
// Mirror of kiln.internal.saves.templates v1 (native/services/saves/saves_templates_internal.h; Kiln-internal, checked with
// layout_size), which kiln.saves hands Kiln.Saves (kiln_saves.h gate_table): how many different templates a written save held.
using System.Runtime.InteropServices;

namespace Kiln;

internal static unsafe class SavesTemplatesNative
{
    public const string Name = "kiln.internal.saves.templates";
    public const uint Version = 1;

    [StructLayout(LayoutKind.Sequential)]
    internal struct Api
    {
        public ServiceHeader Header;
        public uint LayoutSize, Reserved;
        public delegate* unmanaged[Cdecl]<ulong, uint*, int> Needed;
    }

    /// <summary>How many different templates the world write of this save held: 0 when the game's own room was enough. Null: not known
    /// (an older kiln.saves, or not one of the last saves).</summary>
    public static uint? Needed(ulong saveSeq)
    {
        if (SavesNative.T == null) return null;
        var a = (Api*)SavesNative.GateTable(Name, Version);
        if (a == null || a->LayoutSize < (uint)sizeof(Api) || a->Header.Size < (uint)sizeof(Api) || a->Needed == null) return null;
        uint count = 0;
        return a->Needed(saveSeq, &count) != 0 ? count : null;
    }
}
