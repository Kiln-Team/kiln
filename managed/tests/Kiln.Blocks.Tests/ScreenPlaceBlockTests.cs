// SPDX-License-Identifier: MIT
using System.Text.Json;
using Xunit;

namespace Kiln.BlockTests;

/// <summary>A ScreenEffectBlock's place and distance (since 1.1.1), in C# and in blocks/*.json.</summary>
public sealed class ScreenPlaceBlockTests
{
    [Fact]
    public void The_two_forms_say_the_same()
    {
        var code = new ScreenEffectBlock { Fill = new ScreenColor("#a8bccb", 0.7f), Distance = new ScreenDistance { From = 10, Full = 60, Around = ScreenAround.Camera } };
        var data = BlockJson.Parse<ScreenEffectBlock>("""{ "fill": { "color": "#a8bccb", "amount": 0.7 }, "distance": { "from": 10, "full": 60, "around": "camera" } }""");
        Assert.Equal(code, data);
        Assert.Equal("""{"from":10,"full":60,"sky":1,"around":"camera"}""", ScreenBlocks.Describe(data)["distance"]!.ToJsonString());
        Assert.Equal("world", (string?)ScreenBlocks.Describe(data)["place"]);
        Assert.Equal("""{"from":20,"full":40,"sky":1,"around":"player"}""", ScreenBlocks.Describe(BlockJson.Parse<ScreenEffectBlock>("""{ "distance": 20 }"""))["distance"]!.ToJsonString());
        Assert.Equal("""{"from":8,"full":4,"sky":0,"around":"player"}""", ScreenBlocks.Describe(BlockJson.Parse<ScreenEffectBlock>("""{ "distance": { "from": 8, "full": 4 } }"""))["distance"]!.ToJsonString());
        Assert.Equal("world", (string?)ScreenBlocks.Describe(BlockJson.Parse<ScreenEffectBlock>("""{ "place": "world" }"""))["place"]);
        Assert.ThrowsAny<JsonException>(() => BlockJson.Parse<ScreenEffectBlock>("""{ "distance": { "near": 3 } }"""));
    }

    [Fact]
    public void An_effect_over_everything_is_described_as_before()
    {
        var plain = ScreenBlocks.Describe(new ScreenEffectBlock { Exposure = 1 });
        Assert.False(plain.ContainsKey("place") || plain.ContainsKey("distance"));
        Assert.Equal(plain.ToJsonString(), ScreenBlocks.Describe(new ScreenEffectBlock { Exposure = 1, Place = ScreenPlace.Screen }).ToJsonString());
    }
}
