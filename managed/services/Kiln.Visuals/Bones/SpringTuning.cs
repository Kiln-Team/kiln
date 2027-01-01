// SPDX-License-Identifier: MIT
// How a mod tunes the springs of its bone sets while the game runs (1.1.2): CharacterBones.SetSpringTuning takes it, SpringStrengths
// keeps it. docs/kiln/modding/springs.md.
namespace Kiln;

/// <summary>How a mod changes the springs of a set, or of one bone of it, while the game runs (<see cref="CharacterBones.SetSpringTuning"/>).
/// Each number multiplies what the set has for it: 1, which each is from the start, leaves it as made, 2 doubles it, 0.5 halves it. Say only
/// what you change: <c>new SpringTuning { Damping = 0.5f }</c>. How far a bone may go (<see cref="SpringInfo.MinOffset"/>,
/// <see cref="SpringInfo.MaxOffset"/>, <see cref="SpringInfo.MaxTilt"/>, <see cref="SpringInfo.MaxSquash"/>) always stays as made, and a
/// product past what a set may say itself is brought back to that. Since 1.1.2, not yet seen in a real game.</summary>
public sealed record SpringTuning
{
    /// <summary>How far the bones go, as <see cref="CharacterBones.SetSpringStrength"/>: 0 (not at all) to 4.</summary>
    public float Strength { get; init; } = 1f;
    /// <summary>Springiness: a factor of <see cref="SpringInfo.Stiffness"/>, 0.1 to 10. Above 1 a bone swings faster and less far, below 1
    /// slower and farther.</summary>
    public float Stiffness { get; init; } = 1f;
    /// <summary>Bounce: a factor of <see cref="SpringInfo.Damping"/>, 0.1 to 10. Below 1 a bone swings on for longer, above 1 it settles
    /// sooner.</summary>
    public float Damping { get; init; } = 1f;
    /// <summary>A factor of <see cref="SpringInfo.GravityScale"/>, 0 (none) to 10. It changes nothing on a spring made without gravity.</summary>
    public float GravityScale { get; init; } = 1f;
    /// <summary>A factor of all three numbers of <see cref="SpringInfo.Inertia"/>, 0 to 10: how much of the body's movement a bone takes
    /// up.</summary>
    public float Inertia { get; init; } = 1f;
    /// <summary>A factor of <see cref="SpringInfo.Tilt"/>, 0 (none) to 10. It changes nothing on a spring made without tilt.</summary>
    public float Tilt { get; init; } = 1f;
    /// <summary>A factor of <see cref="SpringInfo.Squash"/>, 0 (none) to 10. It changes nothing on a spring made without squash.</summary>
    public float Squash { get; init; } = 1f;

    /// <summary>As the set was made.</summary>
    internal static readonly SpringTuning Made = new();

    /// <summary>Throws for the first number that is none, or out of its range.</summary>
    internal void Check()
    {
        static void In(float v, float least, float most, string name)
        {
            if (!(v >= least && v <= most)) throw new ArgumentOutOfRangeException(name, v, FormattableString.Invariant($"a number from {least} to {most} (1: as made)"));
        }
        In(Strength, 0, SpringStrengths.Max, nameof(Strength));
        In(Stiffness, 0.1f, 10, nameof(Stiffness));
        In(Damping, 0.1f, 10, nameof(Damping));
        In(GravityScale, 0, 10, nameof(GravityScale));
        In(Inertia, 0, 10, nameof(Inertia));
        In(Tilt, 0, 10, nameof(Tilt));
        In(Squash, 0, 10, nameof(Squash));
    }
}
