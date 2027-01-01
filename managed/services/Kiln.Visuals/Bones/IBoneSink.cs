// SPDX-License-Identifier: MIT
// What the bones of a character are to do on this PC, handed to native: one sink for the bones of mods' own sets
// (OwnBonesNative, own_pose.cpp), one for the player's own bones (PlayerBonesNative, bone_layer.cpp). Whole lists each time.
using System.Numerics;

namespace Kiln;

internal interface IBoneSink
{
    /// <summary>The bone sets of the loaded mods, after a commit of blocks: replaces the last list.</summary>
    void Sets(IReadOnlyList<BoneSetFile> sets);

    /// <summary>The clips of the loaded mods, after a commit of blocks: replaces the last list.</summary>
    void Clips(IReadOnlyList<BoneClipFile> clips);

    /// <summary>The clips one character plays now (empty: none). Client.</summary>
    void Playing(uint entity, IReadOnlyList<BoneClipRow> rows);

    /// <summary>The bones mods turn by code on one character (empty: none). Client.</summary>
    void Turns(uint entity, IReadOnlyList<BoneTurnRow> rows);

    /// <summary>Where a bone was drawn last. False: it isn't drawn.</summary>
    bool Drawn(uint entity, uint set, uint joint, out BoneDrawnRow bone);
}

/// <summary>A cooked bone set (.kbones). <paramref name="Set"/>: the FNV-1a 32 number of "mod:set" (UTF-8), never 0.</summary>
internal readonly record struct BoneSetFile(uint Set, string Path);

/// <summary>A cooked clip. <paramref name="Clip"/>: the FNV-1a 32 number of "mod:clip" (UTF-8). <paramref name="Set"/>: its bone
/// set's number, 0 when it moves the player's bones only.</summary>
internal readonly record struct BoneClipFile(uint Clip, uint Set, string Path);

/// <summary>A clip one character plays. <paramref name="Place"/>: 0 to 1, where it is held (NaN: it runs). <paramref name="EndMs"/>:
/// when it began to end (0: it plays). Times are the PC's own running milliseconds.</summary>
internal readonly record struct BoneClipRow(uint Clip, int Order, float Weight, float Speed, float Place, float FadeIn, float FadeOut,
    long StartMs, long EndMs);

/// <summary>A bone turned by code. <paramref name="Set"/>: 0 for the player's bones. <paramref name="Flags"/>: 1 turn, 2 place, 4 size,
/// 8 replaces the game's instead of adding to it.</summary>
internal readonly record struct BoneTurnRow(uint Set, ushort Joint, ushort Flags, int Order, float Weight, Quaternion Turn, Vector3 Offset,
    Vector3 Scale);

/// <summary>A bone as it was drawn: in the world, and relative to its parent.</summary>
internal readonly record struct BoneDrawnRow(WorldPosition Position, Quaternion Rotation, Vector3 LocalPosition, Quaternion LocalRotation,
    Vector3 LocalScale);

/// <summary>Draws the length and thickness of the player's bones (PlayerBonesNative, bone_layer.cpp). Client.</summary>
internal interface IProportionSink
{
    /// <summary>Every bone of one character that isn't the game's size (empty: all are).</summary>
    void Proportions(uint entity, IReadOnlyList<BoneSizeRow> rows);
}

/// <summary>Draws what characters' looks change about the bones of mods' sets (OwnBonesNative, own_pose.cpp). Client.</summary>
internal interface IOwnShapeSink
{
    /// <summary>Every own bone of one character that its look adjusts (empty: all are as their mods made them), by set number and
    /// joint. A row of a set that isn't here is left out, and comes again when the catalogue changes.</summary>
    void Shapes(uint entity, IReadOnlyList<OwnBoneRow> rows);
}

/// <summary>Takes how strongly bones spring (OwnBonesNative). Client.</summary>
internal interface ISpringSink
{
    /// <summary>The strength of one set's springs, or with set 0 the player's own setting for all of them.</summary>
    void Strength(uint set, float strength);

    /// <summary>What one set's springs are multiplied by, on top of that strength (empty: nothing).</summary>
    void Tuning(uint set, IReadOnlyList<SpringTuningRow> rows);
}

/// <summary>What the springs of one set are multiplied by. <paramref name="Joint"/>: one bone's, or 0 for the whole set; a bone gets
/// both.</summary>
internal readonly record struct SpringTuningRow(ushort Joint, SpringTuning By);

/// <summary>One bone's factors of the game's length and thickness.</summary>
internal readonly record struct BoneSizeRow(ushort Joint, float Length, float Thickness);

/// <summary>Where the two sides meet: each native side sets its own when kiln.visuals starts. Until then nothing is drawn.</summary>
internal static class BoneSinks
{
    public static IBoneSink? Own { get; set; }
    public static IBoneSink? Player { get; set; }
    public static IProportionSink? Proportions { get; set; }
    public static IOwnShapeSink? Shapes { get; set; }
    public static ISpringSink? Springs { get; set; }
}
