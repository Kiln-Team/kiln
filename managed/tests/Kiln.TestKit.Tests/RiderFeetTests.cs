// SPDX-License-Identifier: MIT
using Xunit;

namespace Kiln.TestKit.Tests;

public sealed class RiderFeetTests
{
    // ClientAnimationGraphInput from the 27410447 type table. The 17 bool places lie between uint inputs and int
    // inputs. The state, overlays and equipment inputs must all reach the game unchanged.
    private static readonly RiderFeet.Layout At = new(Size: 592, Bools: 208, Count: 17, Stride: 8, Hash: 0, Value: 4);
    private const string Input = "ClientAnimationGraphInput";
    private const uint Pose = 123, DisableIK = 0x5ada7d89;

    private static byte[] Picture(uint state = Pose)
    {
        var bytes = Enumerable.Repeat((byte)0xa5, At.Size).ToArray();
        Array.Clear(bytes, At.Bools, At.Count * At.Stride);
        BitConverter.GetBytes(state).CopyTo(bytes, 556);
        Flag(bytes, 0, 0xcbfe8470, 1);  // new proportions
        Flag(bytes, 1, 0xd62f6dd5, 0);  // gender
        return bytes;
    }

    private static void Flag(byte[] bytes, int i, uint id, byte value)
    {
        var at = At.Bools + i * At.Stride;
        BitConverter.GetBytes(id).CopyTo(bytes, at);
        bytes[at + At.Value] = value;
    }

    [Fact]
    public void Only_a_seated_player_keeps_the_clips_feet_even_when_the_arms_change_state()
    {
        // The kit has a server world only. Use the real wrap around a program with the client's input on its write list.
        using var kiln = new KilnHarness();
        kiln.Step(1);
        var seen = new Dictionary<EntityId, byte[]>();
        var watching = true;
        kiln.Programs.Add(RiderFeet.Program, new FakeProgramLists { Write = [Input] }, slice =>
        {
            if (!watching) return;  // the harness also steps while it closes
            foreach (var who in slice.Entities) seen[who] = kiln.Entities.GetBytes(who, Input)!;
        });
        var (rider, walker, other) = (kiln.Entities.Create(), kiln.Entities.Create(), kiln.Entities.Create());
        foreach (var who in new[] { rider, walker, other }) kiln.Entities.SetBytes(who, Input, Picture());
        foreach (var who in new[] { rider, walker }) kiln.Entities.SetBytes(who, "BipedFeetIKComponent", new byte[4]);
        SeatStages? stage = null;
        stage = new(RiderFeet.Program, WorldKind.Server, () => wrap => RiderFeet.Add(wrap, stage!, At), "without feet");
        try
        {
            SeatedRiders.Heard(new(rider, new(8000), 0));
            SeatedRiders.Heard(new(other, new(8001), 0));
            kiln.Run(() => stage.Want());
            kiln.Step(3);
            var seated = Picture();
            Flag(seated, 2, DisableIK, 1);
            Assert.Equal(seated, seen[rider]);
            Assert.Equal(Picture(), seen[walker]);  // even playing the same pose
            Assert.Equal(Picture(), seen[other]);   // no biped solver
            Assert.Empty(kiln.Programs.Marks);

            // The game fills the inputs afresh before every picture.
            kiln.Entities.SetBytes(rider, Input, Picture(456));  // the arms change state, the legs stay seated
            kiln.Step(1);
            var aiming = Picture(456);
            Flag(aiming, 2, DisableIK, 1);
            Assert.Equal(aiming, seen[rider]);
            SeatedRiders.Heard(new(rider, new(8000), RiderSeated.Over));
            kiln.Entities.SetBytes(rider, Input, Picture());
            kiln.Step(1);
            Assert.Equal(Picture(), seen[rider]);
        }
        finally { watching = false; SeatedRiders.Clear(); }
    }

    [Fact]
    public void Without_the_games_types_no_foot_stage_is_made() => Assert.Null(RiderFeet.Layout.Read(static _ => null));

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void The_flag_can_already_be_there_or_have_no_room(bool present)
    {
        var input = Picture();
        for (var i = 2; i < At.Count; i++) Flag(input, i, (uint)i, 1);
        if (present) Flag(input, 9, DisableIK, 0);
        var expected = input.ToArray();
        if (present) Flag(expected, 9, DisableIK, 1);
        RiderFeet.Place(input, At);
        Assert.Equal(expected, input);
    }
}
