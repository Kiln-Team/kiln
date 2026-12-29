// SPDX-License-Identifier: MIT
using Kiln;

// Without a renderer the live visuals handler returns early. Exercise the same version's
// decoder directly on each received packet and report the specific override we asked for.
public static class Look
{
    public static void Read(ushort message, ReadOnlySpan<byte> body, int limit)
    {
        List<VisualsNative.OverrideEntry>? entries;
        if (message == VisualsWire.MsgSnapshot)
        {
            if (!VisualsWire.TryDecodeSnapshot(body, limit, out _, out entries))
                throw new InvalidDataException("malformed visuals snapshot");
        }
        else if (message == VisualsWire.MsgDelta)
        {
            if (!VisualsWire.TryDecodeDelta(body, limit, out entries))
                throw new InvalidDataException("malformed visuals delta");
        }
        else return;
        foreach (var entry in entries ?? [])
            if (entry.Slot == (uint)VisualSlot.Head && entry.Mode == VisualsNative.ModeHide)
                Console.WriteLine($"HIDE HEAD {entry.EntityId}");
    }
}
