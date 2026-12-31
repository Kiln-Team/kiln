// SPDX-License-Identifier: MIT
using System.Reflection;
using Kiln;
using Holds = Kiln.PlayerHoldProjection;

// The server intentionally skips lab peers in PlayerHoldProjection.Available. Pass a
// snapshot and its reply between the same two binaries separately from the live test.
internal static class HoldCodec
{
    internal static void Run(string role, string path)
    {
        var expected = new Holds.Snapshot(15, 15, 2, 3, 4, 5);
        var writer = new NetWriter();
        switch (role)
        {
            case "current":
                // Only 1.0 has this method. Start with all eight actions active and
                // let its own server code choose what to send a four-action client.
                var mask = typeof(Holds).GetMethod("MaskForPeer", BindingFlags.Static | BindingFlags.NonPublic)!;
                object[] args = [255u, 15u, false];
                var actions = (uint)mask.Invoke(null, args)!;
                if (actions != expected.Actions || (bool)args[2]) throw new InvalidDataException("wrong hold mask");
                (expected with { Actions = actions }).Encode(writer);
                break;
            case "older":
                expected.Encode(writer);
                break;
            case "respond":
                var read = new NetReader(File.ReadAllBytes(path));
                var snapshot = Holds.Snapshot.Decode(ref read);
                if (snapshot != expected) throw new InvalidDataException("wrong snapshot");
                new Holds.Acknowledgement(snapshot, 6, 7, true).Encode(writer);
                break;
            case "confirm":
                var bytes = File.ReadAllBytes(path);
                if (bytes.Length != 57) throw new InvalidDataException("wrong ack size");
                Array.Resize(ref bytes, 60); // game transport word padding
                var reply = new NetReader(bytes);
                if (Holds.Acknowledgement.Decode(ref reply) != new Holds.Acknowledgement(expected, 6, 7, true))
                    throw new InvalidDataException("wrong ack");
                return;
            default: throw new ArgumentException(role);
        }
        if (role != "respond" && writer.Length != 40) throw new InvalidDataException("wrong snapshot size");
        File.WriteAllBytes(path, writer.ToArray());
    }
}
