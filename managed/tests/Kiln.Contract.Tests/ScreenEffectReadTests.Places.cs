// SPDX-License-Identifier: MIT
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using Xunit;

namespace Kiln.Contract.Tests;

/// <summary>A screen effect's place and distance (since 1.1.1): what kiln.screen gets for them, what reads them back, the JSON, what is refused, and
/// the relay, where a client from before must not get an effect on the world as one over its HUD.</summary>
public sealed unsafe partial class ScreenEffectReadTests
{
    private static ScreenNative.PlacedEffect _played;
    private static int _plays;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int FakeEffectOf(uint h, ScreenNative.PlacedEffect* e)
    {
        if (e->V1.Size != 120 || !Live.TryGetValue(h, out var strength)) return NotFound;
        *e = _played;
        e->V1.Strength = strength;
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int FakeWorldStatus(ScreenNative.Status* s)
    {
        s->Enabled = (byte)(_screenOff ? 0 : 1);
        if (s->Size < sizeof(ScreenNative.WorldStatus)) return 0;
        var w = (ScreenNative.WorldStatus*)s;
        w->Available = (byte)(_worldWhy.Length == 0 ? 1 : 0);
        w->Playing = 2;
        w->Frames = 77;
        w->Width = 2560;
        w->Height = 1440;
        w->GpuMs = 0.25f;
        Encoding.UTF8.GetBytes(_worldWhy).CopyTo(new Span<byte>(w->WorldReason, 160));
        return 0;
    }

    private static string _worldWhy = "";
    private static bool _screenOff;  // the pass over everything failed

    /// <summary>kiln.screen since 1.1.1, as a fake whose header is <paramref name="size"/> bytes (88: with effect_of).</summary>
    private void PlacesScreen(uint size = 88)
    {
        _worldWhy = "";
        _screenOff = false;
        var t = Alloc<ScreenNative.PlacesTable>();
        t->V1.V1.Header = new ServiceHeader { Size = size, Version = 1 };
        t->V1.V1.GetStatus = &FakeWorldStatus;
        t->V1.V1.Play = &FakePlay;
        t->V1.V1.Stop = &FakeStop;
        t->V1.V1.SetStrength = &FakeSetStrength;
        t->V1.EffectInfo = &FakeInfo;
        t->EffectOf = &FakeEffectOf;
        Swap(typeof(ScreenNative), "_table", Box((ScreenNative.Table*)t));
    }

    private static (uint Place, float From, float Full, float Sky, uint Around) Distance(ScreenEffect e)
    {
        var n = ScreenNative.Placed(e);
        return (n.Place, n.DistanceFrom, n.DistanceFull, n.DistanceSky, n.DistanceAround);
    }

    [Fact]
    public void Place_and_distance_are_appended_as_the_header_has_them()
    {
        Assert.Equal((120, 384, 88), (sizeof(ScreenNative.PlacedEffect), sizeof(ScreenNative.WorldStatus), sizeof(ScreenNative.PlacesTable)));
        Assert.Equal(100, (int)Marshal.OffsetOf<ScreenNative.PlacedEffect>(nameof(ScreenNative.PlacedEffect.Place)));
        Assert.Equal(192, (int)Marshal.OffsetOf<ScreenNative.WorldStatus>(nameof(ScreenNative.WorldStatus.Available)));
        Assert.Equal(200, (int)Marshal.OffsetOf<ScreenNative.WorldStatus>(nameof(ScreenNative.WorldStatus.Frames)));
        Assert.Equal(224, (int)Marshal.OffsetOf<ScreenNative.WorldStatus>(nameof(ScreenNative.WorldStatus.WorldReason)));
        Assert.Equal(80, (int)Marshal.OffsetOf<ScreenNative.PlacesTable>(nameof(ScreenNative.PlacesTable.EffectOf)));
    }

    [Fact]
    public void What_is_left_out_of_a_distance_is_filled_in()
    {
        Assert.Equal((0u, 0f, -1f, 1f, 0u), Distance(new ScreenEffect { Exposure = 1 }));                                     // as every effect before 1.1.1
        Assert.Equal((1u, 0f, -1f, 1f, 0u), Distance(new ScreenEffect { Place = ScreenPlace.World }));
        Assert.Equal((1u, 20f, 40f, 1f, 0u), Distance(new ScreenEffect { Distance = 20 }));                                   // the world by itself
        Assert.Equal((1u, 0f, 30f, 1f, 0u), Distance(new ScreenEffect { Distance = new ScreenDistance { Full = 30 } }));
        Assert.Equal((1u, 8f, 4f, 0f, 1u), Distance(new ScreenEffect { Distance = new ScreenDistance { From = 8, Full = 4, Around = ScreenAround.Camera } }));  // near: not the sky
        Assert.Equal((1u, 8f, 4f, 0.5f, 0u), Distance(new ScreenEffect { Distance = new ScreenDistance { From = 8, Full = 4, Sky = 0.5f } }));
        Assert.Equal((1u, 6000f, 10000f, 1f, 0u), Distance(new ScreenEffect { Distance = 6000 }));
    }

    [Fact]
    public void What_cannot_be_is_named_by_its_field()
    {
        static string[] Fields(ScreenEffect e) => [.. e.Problems().Select(p => p.Field)];
        Assert.Empty(Fields(new ScreenEffect { Distance = 20 }));
        Assert.Empty(Fields(new ScreenEffect { Place = ScreenPlace.World, Distance = new ScreenDistance { From = 0, Full = 12, Sky = 0 } }));
        Assert.Equal(["distance"], Fields(new ScreenEffect { Place = ScreenPlace.Screen, Distance = 20 }));
        Assert.Equal(["distance.full"], Fields(new ScreenEffect { Distance = 0 }));
        Assert.Equal(["distance.full"], Fields(new ScreenEffect { Distance = new ScreenDistance { Sky = 0 } }));
        Assert.Equal(["distance.from", "distance.full", "distance.sky"], Fields(new ScreenEffect { Distance = new ScreenDistance { From = -1, Full = 10001, Sky = 2 } }));
        Assert.Equal(["distance.from", "distance.full"], Fields(new ScreenEffect { Distance = float.NaN }));
        Assert.Equal(["place", "distance.around"], Fields(new ScreenEffect { Place = (ScreenPlace)7, Distance = new ScreenDistance { From = 5, Around = (ScreenAround)7 } }));
        Assert.Contains("distance", Assert.Throws<ArgumentException>(() => ScreenEffects.Play(new ScreenEffect { Place = ScreenPlace.Screen, Distance = 20 })).Message);
    }

    [Fact]
    public void Json_takes_the_short_form_and_the_object_and_writes_what_it_reads()
    {
        var o = new JsonSerializerOptions { PropertyNamingPolicy = JsonNamingPolicy.CamelCase };
        ScreenEffect Read(string json) => JsonSerializer.Deserialize<ScreenEffect>(json, o)!;
        Assert.Equal(new ScreenEffect { Distance = 20 }, Read("""{ "distance": 20 }"""));
        var full = new ScreenEffect { Place = ScreenPlace.World, Distance = new ScreenDistance { From = 10, Full = 60, Sky = 0.5f, Around = ScreenAround.Camera } };
        Assert.Equal(full, Read("""{ "place": "world", "distance": { "from": 10, "full": 60, "sky": 0.5, "around": "camera" } }"""));
        Assert.Equal(full, Read(JsonSerializer.Serialize(full, o)));
        Assert.Contains("\"place\":\"world\"", JsonSerializer.Serialize(full, o));
        foreach (var wrong in new[] { """{ "place": "hud" }""", """{ "place": 1 }""", """{ "distance": "far" }""", """{ "distance": { "form": 3 } }""", """{ "distance": { "from": "10" } }""", """{ "distance": { "around": "sun" } }""", """{ "distance": { "around": 1 } }""" })
            Assert.Throws<JsonException>(() => Read(wrong));
    }

    [Fact]
    public void A_client_plays_it_on_the_world_and_reads_the_whole_effect_back()
    {
        ClientIn(ClientState.Remote);
        PlacesScreen();
        Assert.True(ScreenEffects.WorldAvailable);
        var h = ScreenEffects.Play(new ScreenEffect { Fill = new ScreenColor("#a8bccb", 0.75f), FadeIn = 2, Distance = 20 });
        Assert.Equal(120u, _played.V1.Size);
        Assert.Equal((1u, 20f, 40f), (_played.Place, _played.DistanceFrom, _played.DistanceFull));
        ScreenEffects.SetStrength(h, 0.5f);
        var got = ScreenEffects.EffectOf(h)!;
        Assert.Equal((ScreenPlace?)ScreenPlace.World, got.Place);
        Assert.Equal(new ScreenDistance { From = 20, Full = 40, Sky = 1, Around = ScreenAround.Player }, got.Distance);
        Assert.Equal(new ScreenColor("#a8bccb", 0.75f), got.Fill);
        Assert.Equal((0.5f, 2f, 1f), (got.Strength, got.FadeIn, got.Contrast));
        Assert.Null(got.Seconds);  // until stopped
        Assert.Null(got.Tint);
        Assert.Null(got.Vignette);
        Assert.Empty(got.Problems());
        // over everything, as before
        h = ScreenEffects.Play(new ScreenEffect { Seconds = 3, Vignette = 0.5f });
        got = ScreenEffects.EffectOf(h)!;
        Assert.Equal((ScreenPlace?)ScreenPlace.Screen, got.Place);
        Assert.Null(got.Distance);
        Assert.Equal((3f, 0.5f, "#000000"), (got.Seconds, got.Vignette!.Amount, got.Vignette.Color));
        ScreenEffects.Stop(h);
        Assert.Null(ScreenEffects.EffectOf(h));
        Assert.Null(ScreenEffects.EffectOf(ScreenHandle.None));
        var w = ScreenEffects.Status().World;
        Assert.Equal(new ScreenWorldStatus(true, 2, 77, 2560, 1440, 0.25, ""), w);
        _worldWhy = "not on this game version";
        Assert.False(ScreenEffects.WorldAvailable);
        Assert.Equal((false, "not on this game version"), (ScreenEffects.Status().World.Available, ScreenEffects.Status().World.Reason));
    }

    [Fact]
    public void An_older_kiln_screen_never_gets_one_for_the_world()
    {
        ClientIn(ClientState.Remote);
        PlacesScreen(size: 80);
        Assert.False(ScreenEffects.WorldAvailable);
        Assert.True(ScreenEffects.Play(new ScreenEffect { Distance = 20 }).IsNone);
        Assert.Equal(0, _plays);  // it would have covered the HUD
        var h = ScreenEffects.Play(new ScreenEffect { Exposure = 1 });
        Assert.Equal(1, _plays);
        Assert.Null(ScreenEffects.EffectOf(h));
        Assert.False(ScreenEffects.Status().World.Available);
        Assert.NotEqual("", ScreenEffects.Status().World.Reason);
    }

    [Fact]
    public void The_two_places_fail_on_their_own()
    {
        ClientIn(ClientState.Remote);
        PlacesScreen();
        _screenOff = true;
        Assert.False(ScreenEffects.Available);
        Assert.True(ScreenEffects.WorldAvailable);
        Assert.True(ScreenEffects.Status() is { Available: false, Enabled: false, World.Available: true });
        Assert.True(ScreenEffects.Play(new ScreenEffect { Exposure = 1 }).IsNone);
        Assert.Equal(0, _plays);
        Assert.False(ScreenEffects.Play(new ScreenEffect { Distance = 20 }).IsNone);
        Assert.Equal((1, 1u), (_plays, _played.Place));
        // and what a server sends
        var ch = ScreenRelay.Register(new NetChannel("kiln:test-screen", "1", false, null, 65536));
        var ctx = new NetContext(ch, new NetPeer(5), NetDirection.ToClient);
        var fields = ScreenRelay.Fields(ScreenNative.From(new ScreenEffect { Exposure = 2 }));
        ch.ById[1].Handler!(new ScreenRelay.PlayMsg(7, fields), ctx);
        Assert.Equal(1, _plays);
        ch.ById[4].Handler!(new ScreenRelay.PlayPlacedMsg(8, fields, 1, 0, -1, 1, 0), ctx);
        Assert.Equal((2, 2f), (_plays, _played.V1.Exposure));
        _screenOff = false;
        ch.ById[4].Handler!(new ScreenRelay.PlayPlacedMsg(9, fields, 2, 0, -1, 1, 0), ctx);
        Assert.Equal(2, _plays);  // a place of a later Kiln's: kiln.screen would draw it over everything
    }

    [Fact]
    public void A_server_reads_back_what_it_sent_with_the_last_strength()
    {
        ClientIn(null);
        NoScreen();
        var h = ScreenEffects.Play(new ScreenEffect { Saturation = 0.2f, Seconds = 5, Distance = new ScreenDistance { From = 10, Full = 5 } });
        ScreenEffects.SetStrength(h, 0.25f);
        var got = ScreenEffects.EffectOf(h)!;
        Assert.Equal((0.2f, 0.25f, 5f), (got.Saturation, got.Strength, got.Seconds));
        Assert.Equal(new ScreenDistance { From = 10, Full = 5, Sky = 0, Around = ScreenAround.Player }, got.Distance);
        ScreenEffects.Stop(h);
        Assert.Null(ScreenEffects.EffectOf(h));
    }

    [Fact]
    public void The_relay_sends_a_place_in_a_message_an_older_client_does_not_know()
    {
        ClientIn(ClientState.Remote);
        PlacesScreen();
        var ch = ScreenRelay.Register(new NetChannel("kiln:test-screen", "1", false, null, 65536));
        var ctx = new NetContext(ch, new NetPeer(5), NetDirection.ToClient);
        Assert.Equal([1, 2, 3, 4], ch.ById.Keys.Select(k => (int)k).Order());
        // over everything: the message every Kiln since 0.2 reads, a token and 24 numbers
        var fields = ScreenRelay.Fields(ScreenNative.From(new ScreenEffect { Exposure = 1, Order = -3 }));
        var old = ch.Encode(new ScreenRelay.PlayMsg(7, fields));
        Assert.Equal((1, 4 + 24 * 4), (old.Message, old.Body.Length));
        ch.ById[1].Handler!(ch.ById[1].Decode(old.Body), ctx);
        Assert.Equal((1, 0u, 1f, -3), (_plays, _played.Place, _played.V1.Exposure, _played.V1.Order));
        // on the world: message 4, unknown to a Kiln before 1.1.1, which drops it
        var n = ScreenNative.Placed(new ScreenEffect { Exposure = 2, Distance = new ScreenDistance { From = 20, Full = 50, Sky = 0.5f, Around = ScreenAround.Camera } });
        var placed = ch.Encode(new ScreenRelay.PlayPlacedMsg(8, ScreenRelay.Fields(n.V1), n.Place, n.DistanceFrom, n.DistanceFull, n.DistanceSky, n.DistanceAround));
        Assert.Equal((4, 4 + 24 * 4 + 5 * 4), (placed.Message, placed.Body.Length));
        ch.ById[4].Handler!(ch.ById[4].Decode(placed.Body), ctx);
        Assert.Equal((2, 2f), (_plays, _played.V1.Exposure));
        Assert.Equal((1u, 20f, 50f, 0.5f, 1u), (_played.Place, _played.DistanceFrom, _played.DistanceFull, _played.DistanceSky, _played.DistanceAround));
        Assert.Equal(120u, _played.V1.Size);
    }
}
