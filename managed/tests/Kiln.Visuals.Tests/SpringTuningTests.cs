// SPDX-License-Identifier: MIT
// CharacterBones.SetSpringTuning and its get and clear (1.1.2): what reaches the sink, for a set and for one bone, and when; and sets that follow
// another one's (followSprings).
using Kiln;
using Xunit;

namespace VisualsTests;

[Collection("VisualsRuntime")]
public sealed class SpringTuningTests : IDisposable
{
    private sealed class Sink : ISpringSink
    {
        public readonly List<string> Calls = [];
        public void Strength(uint set, float strength) => Calls.Add(FormattableString.Invariant($"{Name(set)} strength {strength}"));
        public void Tuning(uint set, IReadOnlyList<SpringTuningRow> rows) => Calls.Add($"{Name(set)} {(rows.Count == 0 ? "as made" : string.Join(", ", rows.Select(Said)))}");

        private static string Name(uint set) => set == 0 ? "player" : new[] { "m:tail", "m:ears", "x:tail", "add:on", "add:two" }.FirstOrDefault(n => BoneCatalog.Number(n) == set) ?? $"{set}";
        private static string Said(SpringTuningRow r) => $"{(r.Joint == 0 ? "all" : $"{r.Joint}")}:" + FormattableString.Invariant($"{r.By.Strength}/{r.By.Stiffness}/{r.By.Damping}/{r.By.GravityScale}/{r.By.Inertia}/{r.By.Tilt}/{r.By.Squash}");

        public string[] Take()
        {
            string[] calls = [.. Calls];
            Calls.Clear();
            return calls;
        }
    }

    private readonly FakeBoneHost _host = new();
    private readonly Sink _sink = new();
    private string _mod = "m";

    public SpringTuningTests()
    {
        BoneCatalog.Reset();
        BoneRuntime.Reset(_host);
        SpringStrengths.ResetForTests();
        CharacterBones.CallerOverride = () => _mod;
        BoneSinks.Springs = _sink;
    }

    public void Dispose()
    {
        BoneSinks.Springs = null;
        CharacterBones.CallerOverride = null;
        SpringStrengths.ResetForTests();
        BoneRuntime.Reset();
        BoneCatalog.Reset();
    }

    // a set with a spring on each bone but the last
    private static BoneSetEntry Springy(string mod, string name, params string[] bones) => Follower(mod, name, null, bones);

    private static BoneSetEntry Follower(string mod, string name, string? follow, params string[] bones)
    {
        var springs = bones[..^1].Select(b => new SpringInfo { Bone = b }).ToArray();
        var e = BoneEntries.Set(mod, name, bones) with { Rig = new BoneRigEntry([], [], springs, springs), FollowSprings = follow };
        BoneCatalog.Register(e);
        return e;
    }

    [Fact]
    public void Nothing_said_is_as_made()
    {
        Springy("m", "tail", "a", "b", "end");
        Assert.Equal(new SpringTuning(), CharacterBones.GetSpringTuning("tail"));
        Assert.Equal((1f, 1f, 1f, 1f, 1f, 1f, 1f), CharacterBones.GetSpringTuning("tail", "a") is var t ? (t.Strength, t.Stiffness, t.Damping, t.GravityScale, t.Inertia, t.Tilt, t.Squash) : default);
        Assert.Equal(new SpringTuning(), CharacterBones.GetSpringTuning("nobody:knows"));
        Assert.True(CharacterBones.SetSpringTuning("tail", new SpringTuning()));
        Assert.True(CharacterBones.SetSpringTuning("tail", new SpringTuning(), "a"));
        Assert.Empty(_sink.Take());
    }

    [Fact]
    public void A_set_and_one_bone_of_it_are_tuned_read_and_taken_back()
    {
        Springy("m", "tail", "a", "b", "end");
        Assert.True(CharacterBones.SetSpringTuning("tail", new SpringTuning { Stiffness = 2, Damping = 0.5f }));
        Assert.Equal(["m:tail all:1/2/0.5/1/1/1/1"], _sink.Take());
        Assert.True(CharacterBones.SetSpringTuning("m:tail", new SpringTuning { Strength = 0, Tilt = 3 }, "b"));
        Assert.Equal(["m:tail all:1/2/0.5/1/1/1/1, 103:0/1/1/1/1/3/1"], _sink.Take());
        Assert.Equal(new SpringTuning { Stiffness = 2, Damping = 0.5f }, CharacterBones.GetSpringTuning("m:tail"));
        Assert.Equal(new SpringTuning { Strength = 0, Tilt = 3 }, CharacterBones.GetSpringTuning("tail", "b"));
        Assert.Equal(new SpringTuning(), CharacterBones.GetSpringTuning("tail", "a"));

        // one number of it, and the same again tells nobody anything
        CharacterBones.SetSpringTuning("tail", CharacterBones.GetSpringTuning("tail") with { Damping = 1 });
        Assert.Equal(["m:tail all:1/2/1/1/1/1/1, 103:0/1/1/1/1/3/1"], _sink.Take());
        CharacterBones.SetSpringTuning("tail", CharacterBones.GetSpringTuning("tail"));
        Assert.Empty(_sink.Take());

        CharacterBones.ClearSpringTuning("tail", "b");
        Assert.Equal(["m:tail all:1/2/1/1/1/1/1"], _sink.Take());
        CharacterBones.SetSpringTuning("tail", new SpringTuning { Squash = 2 }, "a");
        _sink.Take();
        CharacterBones.ClearSpringTuning("tail");  // the bones' with it
        Assert.Equal(["m:tail as made"], _sink.Take());
        Assert.Equal((new SpringTuning(), new SpringTuning()), (CharacterBones.GetSpringTuning("tail"), CharacterBones.GetSpringTuning("tail", "a")));
    }

    [Fact]
    public void The_strength_is_the_tunings_strength()
    {
        Springy("m", "tail", "a", "end");
        CharacterBones.SetSpringTuning("tail", new SpringTuning { Damping = 2 });
        _sink.Take();
        Assert.True(CharacterBones.SetSpringStrength("tail", 3));
        Assert.Equal(["m:tail strength 3"], _sink.Take());             // what an older core understands too
        Assert.Equal(new SpringTuning { Strength = 3, Damping = 2 }, CharacterBones.GetSpringTuning("tail"));
        CharacterBones.SetSpringTuning("tail", new SpringTuning { Strength = 0.5f, Damping = 2 });
        Assert.Equal(["m:tail strength 0.5"], _sink.Take());
        Assert.Equal(0.5f, CharacterBones.GetSpringStrength("tail"));
        CharacterBones.SetSpringTuning("tail", new SpringTuning { Damping = 2 });  // the whole of it
        Assert.Equal((1f, "m:tail strength 1"), (CharacterBones.GetSpringStrength("tail"), Assert.Single(_sink.Take())));
    }

    [Fact]
    public void Said_in_OnLoad_it_counts_once_the_set_is_there()
    {
        Assert.False(CharacterBones.SetSpringTuning("tail", new SpringTuning { Strength = 2, Stiffness = 2 }));
        Assert.False(CharacterBones.SetSpringTuning("tail", new SpringTuning { Inertia = 0 }, "b"));
        Assert.False(CharacterBones.SetSpringTuning("tail", new SpringTuning { Inertia = 0 }, "bee"));
        Assert.Equal(new SpringTuning { Inertia = 0 }, CharacterBones.GetSpringTuning("tail", "b"));
        Assert.Equal(["m:tail strength 2", "m:tail all:1/2/1/1/1/1/1"], _sink.Take());
        Springy("m", "tail", "a", "b", "end");
        BoneRuntime.TellFiles();                                       // the next tick does it
        Assert.Equal(["m:tail all:1/2/1/1/1/1/1, 103:1/1/1/1/0/1/1"], _sink.Take());
        Assert.Contains("no spring on a bone \"bee\"", Assert.Single(_host.Logs));
        Assert.Equal(new SpringTuning(), CharacterBones.GetSpringTuning("tail", "bee"));

        // its blocks are made again with another order of bones
        BoneCatalog.Forget("m");
        Springy("m", "tail", "b", "a", "end");
        BoneRuntime.TellFiles();
        Assert.Equal("m:tail all:1/2/1/1/1/1/1, 102:1/1/1/1/0/1/1", _sink.Take()[^1]);
    }

    [Fact]
    public void Only_the_mods_own_sets_and_bones_with_a_spring()
    {
        Springy("m", "tail", "a", "end");
        Springy("x", "tail", "a", "end");
        var t = new SpringTuning { Damping = 2 };
        Assert.False(CharacterBones.SetSpringTuning("x:tail", t));
        Assert.False(CharacterBones.SetSpringTuning("", t));
        Assert.False(CharacterBones.SetSpringTuning("tail", t, "end"));
        Assert.False(CharacterBones.SetSpringTuning("tail", t, "nothing"));
        Assert.False(CharacterBones.SetSpringTuning("tail", t, ""));
        CharacterBones.ClearSpringTuning("x:tail");
        Assert.Empty(_sink.Take());
        Assert.Equal(new SpringTuning(), CharacterBones.GetSpringTuning("tail", "end"));

        // it ends with its mod, and only its own
        CharacterBones.SetSpringTuning("tail", t with { Strength = 2 }, "a");
        CharacterBones.SetSpringStrength("tail", 2);
        _mod = "x";
        CharacterBones.SetSpringTuning("tail", t);
        _sink.Take();
        SpringStrengths.Forget("m");
        Assert.Equal(["m:tail strength 1", "m:tail as made"], _sink.Take());
        Assert.Equal(t, CharacterBones.GetSpringTuning("x:tail"));
        _host.IsClient = false;
        Assert.Throws<InvalidOperationException>(() => CharacterBones.SetSpringTuning("tail", t));
        Assert.Throws<InvalidOperationException>(() => CharacterBones.ClearSpringTuning("tail"));
    }

    [Fact]
    public void A_refused_number_is_named_with_its_range()
    {
        Springy("m", "tail", "a", "end");
        (string Field, SpringTuning Bad)[] refused =
        [
            ("Strength", new() { Strength = 4.1f }), ("Strength", new() { Strength = -0.1f }), ("Strength", new() { Strength = float.NaN }),
            ("Stiffness", new() { Stiffness = 0 }), ("Stiffness", new() { Stiffness = 11 }), ("Damping", new() { Damping = 0.09f }), ("Damping", new() { Damping = float.PositiveInfinity }),
            ("GravityScale", new() { GravityScale = -1 }), ("Inertia", new() { Inertia = 10.1f }), ("Tilt", new() { Tilt = -1 }), ("Squash", new() { Squash = float.NaN }),
        ];
        foreach (var (field, bad) in refused)
        {
            var e = Assert.Throws<ArgumentOutOfRangeException>(() => CharacterBones.SetSpringTuning("tail", bad));
            Assert.Equal(field, e.ParamName);
            Assert.Contains("a number from ", e.Message);
        }
        Assert.Throws<ArgumentNullException>(() => CharacterBones.SetSpringTuning("tail", default!));  // never all zeros
        Assert.Empty(_sink.Take());
        foreach (var fits in new SpringTuning[] { new() { Stiffness = 0.1f, Damping = 10, GravityScale = 0, Inertia = 10 }, new() { Strength = 0, Tilt = 0, Squash = 10 } })
            Assert.True(CharacterBones.SetSpringTuning("tail", fits));
    }

    private static readonly SpringTuning Soft = new() { Stiffness = 0.5f };

    [Fact]
    public void A_set_that_follows_another_takes_over_what_is_said_of_it()
    {
        Springy("m", "tail", "a", "b", "c", "end");
        Follower("add", "on", "m:tail", "x", "b", "c");      // no spring on c
        Assert.Equal("m:tail", CharacterBones.Sets.Single(s => s.Name == "add:on").FollowSprings);
        BoneRuntime.TellFiles();
        Assert.Empty(_sink.Take());

        CharacterBones.SetSpringTuning("tail", Soft with { Strength = 2 });
        Assert.Equal(["m:tail strength 2", "m:tail all:1/0.5/1/1/1/1/1", "add:on strength 2", "add:on all:1/0.5/1/1/1/1/1"], _sink.Take());
        CharacterBones.SetSpringTuning("tail", new SpringTuning { Tilt = 3 }, "b");  // the bone of the same name, at its own joint
        Assert.Equal(["m:tail all:1/0.5/1/1/1/1/1, 103:1/1/1/1/1/3/1", "add:on all:1/0.5/1/1/1/1/1, 103:1/1/1/1/1/3/1"], _sink.Take());
        CharacterBones.SetSpringTuning("tail", new SpringTuning { Tilt = 2 }, "a");  // the other set has no such bone,
        CharacterBones.SetSpringTuning("tail", new SpringTuning { Tilt = 2 }, "c");  // or not on a spring: nothing for it, and nothing wrong
        Assert.DoesNotContain(_sink.Take(), c => c.StartsWith("add:on", StringComparison.Ordinal));
        Assert.Empty(_host.Logs);

        // what counts is what the get says
        Assert.Equal((Soft with { Strength = 2 }, 2f), (CharacterBones.GetSpringTuning("add:on"), CharacterBones.GetSpringStrength("add:on")));
        Assert.Equal((new SpringTuning { Tilt = 3 }, new SpringTuning()), (CharacterBones.GetSpringTuning("add:on", "b"), CharacterBones.GetSpringTuning("add:on", "c")));

        CharacterBones.ClearSpringTuning("tail");
        Assert.Equal(["m:tail strength 1", "m:tail as made", "add:on strength 1", "add:on as made"], _sink.Take());
    }

    [Fact]
    public void Nobody_changes_a_set_that_does_not_ask_for_it()
    {
        Springy("m", "tail", "a", "end");
        Springy("x", "tail", "a", "end");
        CharacterBones.SetSpringTuning("tail", Soft);
        Assert.Equal(["m:tail all:1/0.5/1/1/1/1/1"], _sink.Take());
        Assert.False(CharacterBones.SetSpringTuning("x:tail", Soft));
        Follower("add", "on", "m:tail", "a", "end");
        BoneRuntime.TellFiles();
        Assert.Equal(["add:on all:1/0.5/1/1/1/1/1"], _sink.Take());
        Assert.False(CharacterBones.SetSpringTuning("add:on", Soft));  // also not the mod it follows
    }

    [Fact]
    public void The_followed_mod_may_come_later_go_and_come_back()
    {
        _mod = "add";
        Follower("add", "on", "m:tail", "b", "end");
        Assert.True(CharacterBones.SetSpringTuning("on", new SpringTuning { Damping = 2 }));  // the add-on's own word, for the time it is alone
        BoneRuntime.TellFiles();
        Assert.Equal(["add:on all:1/1/2/1/1/1/1"], _sink.Take());

        _mod = "m";
        CharacterBones.SetSpringTuning("tail", Soft);  // in OnLoad, before its set is there
        Assert.Equal(["m:tail all:1/0.5/1/1/1/1/1"], _sink.Take());
        Springy("m", "tail", "b", "end");
        BoneRuntime.TellFiles();
        Assert.Equal(["add:on all:1/0.5/1/1/1/1/1"], _sink.Take());

        // it unloads: its words first or its sets first, the add-on's own count again
        SpringStrengths.Forget("m");
        BoneCatalog.Forget("m");
        BoneRuntime.TellFiles();
        Assert.Equal(["m:tail as made", "add:on as made", "add:on all:1/1/2/1/1/1/1"], _sink.Take());
        Springy("m", "tail", "b", "end");
        CharacterBones.SetSpringTuning("tail", Soft);
        BoneRuntime.TellFiles();
        Assert.Equal("add:on all:1/0.5/1/1/1/1/1", _sink.Take()[^1]);

        // the add-on goes: nothing of it stays
        SpringStrengths.Forget("add");
        BoneCatalog.Forget("add");
        BoneRuntime.TellFiles();
        Assert.Equal(["add:on as made"], _sink.Take());
        CharacterBones.ClearSpringTuning("tail");
        Assert.Equal(["m:tail as made"], _sink.Take());
        Assert.Empty(_host.Logs);
    }

    [Fact]
    public void Two_sets_follow_the_same_one()
    {
        Follower("add", "on", "m:tail", "a", "end");  // one before the other mod, one after it
        Springy("m", "tail", "a", "b", "end");
        Follower("x", "tail", "m:tail", "b", "a", "end");
        BoneRuntime.TellFiles();
        CharacterBones.SetSpringTuning("tail", Soft, "a");
        string[] Said() => [.. _sink.Take().Order(StringComparer.Ordinal)];
        Assert.Equal(["add:on 102:1/0.5/1/1/1/1/1", "m:tail 102:1/0.5/1/1/1/1/1", "x:tail 103:1/0.5/1/1/1/1/1"], Said());

        BoneCatalog.Forget("add");  // one goes: nothing changes for the other
        BoneRuntime.TellFiles();
        Assert.Equal(["add:on as made"], Said());
        CharacterBones.ClearSpringTuning("tail");
        Assert.Equal(["m:tail as made", "x:tail as made"], Said());
        Assert.Empty(_host.Logs);
    }

    [Fact]
    public void A_set_follows_only_one_that_follows_none()
    {
        Springy("m", "tail", "a", "end");
        Follower("add", "on", "m:tail", "a", "end");
        Follower("add", "two", "add:on", "a", "end");  // a chain
        BoneRuntime.TellFiles();
        CharacterBones.SetSpringTuning("tail", Soft);
        Assert.Equal(["m:tail all:1/0.5/1/1/1/1/1", "add:on all:1/0.5/1/1/1/1/1"], _sink.Take());
        Assert.Contains("add:two follows the springs of add:on, which follows m:tail itself", Assert.Single(_host.Logs));
        Assert.Equal(new SpringTuning(), CharacterBones.GetSpringTuning("add:two"));

        BoneCatalog.Forget("m");
        Follower("m", "tail", "add:two", "a", "end");  // a ring: none of them follows, and each says so once
        BoneRuntime.TellFiles();
        BoneRuntime.TellFiles();
        Assert.Equal(3, _host.Logs.Count);
        Assert.Equal(["add:on as made"], _sink.Take());
    }

    [Fact]
    public void A_sink_that_comes_later_hears_everything()
    {
        BoneSinks.Springs = null;
        Springy("m", "tail", "a", "end");
        CharacterBones.SetSpringTuning("tail", new SpringTuning { Strength = 2, Damping = 2 });
        BoneSinks.Springs = _sink;
        GraphicsTools.ResetForTests();
        SpringStrengths.TellAll();
        Assert.Equal(["player strength 1", "m:tail strength 2", "m:tail all:1/1/2/1/1/1/1"], _sink.Take());
    }
}
