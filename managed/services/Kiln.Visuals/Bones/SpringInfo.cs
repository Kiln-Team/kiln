// SPDX-License-Identifier: MIT
// What a bone set of a loaded mod says of the bones that follow the body, can be adjusted or swing on a spring (0.2.0-dev.33.46):
// BoneSetInfo gives it back, Kiln.Blocks fills it (BoneRig.cs).
using System.Diagnostics.CodeAnalysis;
using System.Numerics;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace Kiln;

/// <summary>How much of the body's movement a spring takes up, by the kind of movement: 1 as it is, 0 none of it, 2 twice as much. In
/// <c>blocks/*.json</c> one number for all three, or an object with <c>linear</c>, <c>vertical</c> and <c>angular</c>. What is left out is 1,
/// there and in C#: <c>new SpringInertia { Angular = 0.6 }</c> is 1, 1, 0.6. Only <c>default(SpringInertia)</c> is 0, 0, 0: a spring with it
/// does not notice that the body moves. Since 0.2.0-dev.33.46 (mod API 0.2.86). Not yet seen in a real game.</summary>
/// <param name="Linear">Starting, stopping and changing direction on level ground, 0 to 10.</param>
/// <param name="Vertical">Up and down: a jump, a landing, a step, 0 to 10.</param>
/// <param name="Angular">Turning of the bone it hangs on: a turn of the body, a shake of the head, 0 to 10.</param>
[Experimental(LookApi.Id, UrlFormat = LookApi.Url)]
[JsonConverter(typeof(SpringInertiaConverter))]
public readonly record struct SpringInertia(double Linear = 1, double Vertical = 1, double Angular = 1)
{
    /// <summary>1 for every kind of movement: the body's as it is.</summary>
    public SpringInertia() : this(1, 1, 1) { }

    /// <summary>The same for every kind of movement.</summary>
    /// <param name="all">Linear, vertical and angular, 0 to 10.</param>
    public SpringInertia(double all) : this(all, all, all) { }

    /// <summary>One number stands for all three.</summary>
    public static implicit operator SpringInertia(double all) => new(all);
}

internal sealed class SpringInertiaConverter : JsonConverter<SpringInertia>
{
    private const string Takes = "takes one number, or an object with linear, vertical and angular";

    public override SpringInertia Read(ref Utf8JsonReader r, Type t, JsonSerializerOptions o)
    {
        if (r.TokenType == JsonTokenType.Number) return new SpringInertia(r.GetDouble());
        if (r.TokenType != JsonTokenType.StartObject) throw new JsonException(Takes);
        var made = new SpringInertia();
        while (r.Read() && r.TokenType != JsonTokenType.EndObject)
        {
            var name = r.GetString();
            if (!r.Read() || r.TokenType != JsonTokenType.Number) throw new JsonException(Takes);
            var v = r.GetDouble();
            made = name switch
            {
                "linear" => made with { Linear = v },
                "vertical" => made with { Vertical = v },
                "angular" => made with { Angular = v },
                _ => throw new JsonException($"\"{name}\" is not known: {Takes}"),
            };
        }
        return made;
    }

    public override void Write(Utf8JsonWriter w, SpringInertia v, JsonSerializerOptions o)
    {
        if (v.Linear == v.Vertical && v.Vertical == v.Angular)
        {
            w.WriteNumberValue(v.Linear);
            return;
        }
        w.WriteStartObject();
        w.WriteNumber("linear", v.Linear);
        w.WriteNumber("vertical", v.Vertical);
        w.WriteNumber("angular", v.Angular);
        w.WriteEndObject();
    }
}

/// <summary>A spring on a bone of a loaded mod's set (<see cref="BoneSetInfo.Springs"/>), with every number as the set has it: what the mod
/// left out has its default here. Since 0.2.0-dev.33.46 (mod API 0.2.86). Not yet seen in a real game.</summary>
[Experimental(LookApi.Id, UrlFormat = LookApi.Url)]
public sealed record SpringInfo
{
    internal SpringInfo() { }

    /// <summary>The bone it moves, as the glTF file has it.</summary>
    public string Bone { get; internal init; } = "";
    /// <summary>How stiff it is, in radians a second: a bone that is let go swings about <c>Stiffness / 6.28</c> times a second.</summary>
    public double Stiffness { get; internal init; }
    /// <summary>How soon it settles: below 1 it swings past its place, at 1 and above it does not.</summary>
    public double Damping { get; internal init; }
    /// <summary>How much of the body's movement it takes up.</summary>
    public SpringInertia Inertia { get; internal init; }
    /// <summary>How much of the game's gravity pulls at it when the body leans; 0 none, below 0 it lifts.</summary>
    public double GravityScale { get; internal init; }
    /// <summary>How much of the wind moves it.</summary>
    public double Wind { get; internal init; }
    /// <summary>How much the air holds it back, per second.</summary>
    public double Drag { get; internal init; }
    /// <summary>Degrees it turns the bone per centimetre (0.01 m) it is off its place: 2 turns it by 2 degrees at 1 cm.</summary>
    public double Tilt { get; internal init; }
    /// <summary>The most it turns the bone, in degrees.</summary>
    public double MaxTilt { get; internal init; }
    /// <summary>Share of its size it stretches the bone per centimetre (0.01 m) it is above its place, and squashes it per centimetre below: 0.1
    /// makes it a tenth longer at 1 cm.</summary>
    public double Squash { get; internal init; }
    /// <summary>The most it stretches or squashes the bone, as a share of its size.</summary>
    public double MaxSquash { get; internal init; }
    /// <summary>How far it takes the bone to the character's right (x), down (y) and back (z), in metres, each 0 or below.</summary>
    public Vector3 MinOffset { get; internal init; }
    /// <summary>How far it takes the bone to the character's left (x), up (y) and forward (z), in metres, each 0 or above.</summary>
    public Vector3 MaxOffset { get; internal init; }
    /// <summary>Whether its way and its limits grow with the size the character's look gives the bone.</summary>
    public bool ScaleWithBoneSize { get; internal init; }
}

/// <summary>What a registered bone set says of single bones beside its strands and swinging lines.</summary>
/// <param name="Following">The own bones that follow the body's proportions.</param>
/// <param name="Adjustable">The own bones a character's look may adjust.</param>
/// <param name="Springs">The springs of its bones.</param>
/// <param name="FemaleSprings">Those of a female body: the same ones where the set gives it none of its own.</param>
internal sealed record BoneRigEntry(IReadOnlyList<string> Following, IReadOnlyList<string> Adjustable, IReadOnlyList<SpringInfo> Springs,
    IReadOnlyList<SpringInfo> FemaleSprings);
