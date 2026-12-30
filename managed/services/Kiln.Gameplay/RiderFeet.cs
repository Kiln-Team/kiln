// SPDX-License-Identifier: MIT
// The player's foot solver can lower the hips to reach the ground, even during a whole-body pose. While seated, let
// the clip place the feet. As with RiderSplash, this is only for the picture on this screen (docs/re/mounts.md).
using System.Runtime.InteropServices;

namespace Kiln;

internal static class RiderFeet
{
    internal const string Program = "client_update_animation_graph_2";
    private const string Input = "ClientAnimationGraphInput";
    // The player graph's bool parameter read only by BipedFeetIKSolver.disableIK, alongside the list of states
    // including DodgeRoll_FullBody. Leave the state itself and the inputs to the arm and weapon layers alone.
    private const uint DisableIK = 0x5ada7d89;

    private static readonly SeatStages Stages = new(Program, WorldKind.Client, Ready,
        "the ground may pull a seated player's feet down");

    internal static void Want(EntityId rider) => Stages.Want(meets: SeatedRiders.Own(rider));

    internal sealed record Layout(int Size, int Bools, int Count, int Stride, int Hash, int Value)
    {
        internal static Layout? Read(Func<string, GameType?> find)
        {
            if (find("keen::ecs::" + Input) is not { Kind: GameTypeKind.Struct } component ||
                component.Field("animationInputs") is not { } inputs ||
                inputs.Type.Resolved.Field("boolInputs") is not { } flags ||
                flags.Type.Resolved is not { Kind: GameTypeKind.StaticArray, ArrayLength: > 0, Inner: { } item } array ||
                item.Field("hash") is not { Type.Size: sizeof(uint) } hash ||
                item.Field("value") is not { Type.Kind: GameTypeKind.Bool, Type.Size: sizeof(byte) } value ||
                inputs.Offset + flags.Offset + array.Size > component.Size ||
                hash.Offset + sizeof(uint) > item.Size || value.Offset >= item.Size) return null;
            return new(component.Size, inputs.Offset + flags.Offset, array.ArrayLength, item.Size, hash.Offset, value.Offset);
        }
    }

    // The game fills this input anew for every picture. Set the existing flag or use the first free place. A full
    // list without the flag stays the game's.
    internal static void Place(Span<byte> input, Layout at)
    {
        for (var i = 0; i < at.Count; i++)
        {
            var slot = input.Slice(at.Bools + i * at.Stride, at.Stride);
            var id = MemoryMarshal.Read<uint>(slot[at.Hash..]);
            if (id != 0 && id != DisableIK) continue;
            if (id == 0) MemoryMarshal.Write(slot[at.Hash..], DisableIK);
            slot[at.Value] = 1;
            return;
        }
    }

    private static Action<ProgramWrap>? Ready()
    {
        if (!GameTypes.Available || Layout.Read(GameTypes.Find) is not { } at) return null;
        return wrap => Add(wrap, Stages, at);
    }

    internal static void Add(ProgramWrap wrap, SeatStages stages, Layout at)
    {
        // The graph program also visits every animated prop and creature. Walk only slices with a biped solver.
        // The seat message covers point seats too (no EntityAttachment on the client). The state id can change
        // during a weapon overlay while the same seated clip keeps playing underneath it.
        wrap.WhenArchetype(["BipedFeetIKComponent"]).BeforeEach((ref EntityView e) =>
        {
            if (!SeatedRiders.Sits(e.Entity, out _)) return;
            stages.Met();
            Place(e.WriteBytesUnmarked(Input, at.Size), at);
        });
    }
}
