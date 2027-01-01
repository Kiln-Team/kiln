// SPDX-License-Identifier: MIT
// storage.leave-queued: a mod that moves items on every step, and goes on while the player leaves. A bot runs these commands, several in a row
// with commas; after the last one comes DONE, or FAILED and why one could not be done.
//   leavelab setup       a chest of the player's own beside the base's altar; backpack, storage and chest get their items
//   leavelab go          from now on each step queues one item along each way of Ways, until the player has been gone for AfterSteps
//   leavelab go saves    the same, with one world save right after the other, so that the leave comes while one is written
//   leavelab out NAME    logs bot NAME out in the step that saw a world save accepted: that save reads the character, and the leave after it gets none
//   leavelab swing       each step queues one item there or back, so nothing ever runs out; until the player has been gone for AfterSteps, or stop
//   leavelab stop        ends this player's traffic
//   leavelab report NAME what became of the moves of NAME's last traffic                                   REPORT { ways, left, ... }
//   leavelab tally       once the storage is ready: what backpack, storage and chest hold                  TALLY { entity, items }
using System.Diagnostics;
using System.Text.Json.Nodes;
using Kiln;

namespace LeaveLab;

public sealed class LeaveLabMod : Mod
{
    private const string ChestTemplate = "Prop_Decoration_T1_Storage_24";
    private const int Each = 240, AfterSteps = 150;
    private const double LongestS = 40;
    private static readonly BuildOptions InBases = new() { Flags = BuildFlags.InBases };

    private enum Place { Backpack, Storage, Chest }

    // one item per way: a doubled or a lost one says which way it went
    private static readonly (string Item, Place From, Place To)[] Ways =
    [
        ("Material_T1_Wood_Logs", Place.Backpack, Place.Chest), ("Material_T1_Twigs", Place.Storage, Place.Chest),
        ("Material_T1_Metal_Scraps", Place.Chest, Place.Backpack), ("Material_T1_Charcoal", Place.Chest, Place.Storage),
    ];

    private sealed record Moved(string Way, ulong Ran, ItemsStatus Status, int Done);

    private sealed class Traffic
    {
        public required EntityId Player, Holder, Chest;
        public required bool Swing;
        public readonly List<Moved> Results = [];
        public readonly Dictionary<string, int> Queued = [];
        public readonly Dictionary<(Place, string), SlotId> Slots = [];
        public bool Stop, Over;
        public ulong Left;      // the step whose start saw the player leaving, 0: still here
        public ulong Back;      // the step in which the same slot had a player in game again: a move of the backpack is theirs from then on
        public int Standing;    // steps between the two in which the character could still be read
        public bool Saving;     // what the world save did at that step
        public string Reason = "", Why = "";
        public int Round, Waited, Unreadable;
    }

    private PlayerStorage? _storage;
    private readonly Dictionary<string, EntityId> _chests = [];
    private readonly Dictionary<string, Traffic> _traffic = [];
    private ulong _step;
    private int _out;          // the bot to log out once a save was accepted, 0: none
    private long _accepted;
    private bool _busy;

    public override void OnLoad()
    {
        _storage = Items.RegisterPlayerStorage("pouch", 32, StorageFilter.Any);
        Context.Tick.Pre += Step;
        Events.On<PlayerLeftEvent>(Gone);
        Events.On<PlayerJoinedEvent>(Back);
        Commands.Register("leavelab", Run, CommandPermission.Everyone, "setup|go|swing|stop|report|tally", "lab: moves items while a player leaves");
    }

    private void Say(string kind, JsonObject what) => Log.Info($"{kind} {what.ToJsonString()}");

    private static string NameOf(EntityId player) => (Players.Find(player) ?? throw new InvalidOperationException($"no player {player}")).Name;

    private void Run(CommandContext c)
    {
        var player = c.Source.IsPlayer ? c.Source.Player : throw new CommandException("a player's command");
        if (_busy) throw new CommandException("the last command still runs");
        _busy = true;
        var asked = string.Join(' ', c.Args).Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries).ToList();
        _ = Finish(async () =>
        {
            for (var n = 0; n < 600 && Items.All.Count == 0; n++) await Steps(1);
            foreach (var words in asked) await Do(player, words);
        });
    }

    private Task Do(EntityId player, string words) => words switch
    {
        "setup" => Setup(player),
        "go" => Go(player, false, false),
        "go saves" => Go(player, false, true),
        "swing" => Go(player, true, false),
        "stop" => Halt(player),
        "tally" => Tally(player),
        _ when words.StartsWith("report ", StringComparison.Ordinal) => Report(words["report ".Length..]),
        _ when words.StartsWith("out ", StringComparison.Ordinal) => Out(words["out ".Length..]),
        _ => throw new ArgumentException($"leavelab {words}: there is no such command"),
    };

    private async Task Finish(Func<Task> work)
    {
        try
        {
            await work();
            Log.Info("DONE");
        }
        catch (Exception e) { Log.Info($"FAILED {e.GetType().Name}: {e.Message.ReplaceLineEndings(" ")}"); }
        finally { _busy = false; }
    }

    private async Task Steps(int n)
    {
        for (var i = 0; i < n; i++) await Context.Scheduler.NextTick();
    }

    // ---- what there is ----
    private async Task<EntityId> Ready(EntityId player)
    {
        var watch = Stopwatch.StartNew();
        while (watch.Elapsed.TotalSeconds < LongestS)
        {
            for (var n = 0; n < 60 && !_storage!.IsReady(player); n++) await Steps(1);
            if (_storage!.IsReady(player)) return _storage.EntityOf(player);
            await Saves.Request();  // a new character's storage joins from a world save
        }
        throw new InvalidOperationException($"the storage never got ready: {_storage!.Status(player)}");
    }

    private async Task Setup(EntityId player)
    {
        var holder = await Ready(player);
        var at = await Base();
        var guid = (Content.Templates.Get(ChestTemplate) ?? throw new InvalidOperationException($"no template {ChestTemplate}")).Guid;
        var chest = Build.PlaceProp(guid, new WorldPosition(at.X - 2 + 3 * _chests.Count, at.Y, at.Z + 5), null, 0, InBases);
        await Steps(30);
        if (World.Position(chest) is null) throw new InvalidOperationException("the chest was not placed");
        _chests[NameOf(player)] = chest;
        foreach (var (item, from, _) in Ways)
        {
            var most = Items.All.First(i => i.Name == item).MaxStack;
            for (var left = Each; left > 0; left -= most)
            {
                var r = await Items.Give(from == Place.Backpack ? player : from == Place.Storage ? holder : chest, item, Math.Min(left, most));
                if (r.Status != ItemsStatus.Done) throw new InvalidOperationException($"{item} (at most {most}) into the {from}: {r}");
            }
        }
    }

    private async Task Tally(EntityId player)
    {
        var holder = await Ready(player);
        await Steps(30);
        var items = new JsonObject();
        foreach (var (item, _, _) in Ways)
        {
            var id = Items.All.First(i => i.Name == item).Id;
            int At(EntityId e) => (Items.Read(e) ?? throw new InvalidOperationException($"{e} cannot be read")).Slots.Where(s => s.Item == id).Sum(s => s.Count);
            int backpack = At(player), storage = At(holder), chest = At(_chests[NameOf(player)]);
            items[item] = new JsonObject { ["backpack"] = backpack, ["storage"] = storage, ["chest"] = chest, ["all"] = backpack + storage + chest };
        }
        Say("TALLY", new() { ["entity"] = player.Value, ["items"] = items });
    }

    // ---- the traffic ----
    private async Task Go(EntityId player, bool swing, bool saves)
    {
        var name = NameOf(player);
        var t = new Traffic { Player = player, Holder = await Ready(player), Chest = _chests[name], Swing = swing };
        _traffic[name] = t;
        if (saves) (_, _) = (Save(t), Save(t));  // two: the next one waits already while one is written
        await Steps(saves ? 20 : 5);
    }

    private async Task Save(Traffic t)
    {
        try
        {
            while (!t.Over) await Saves.Request();
        }
        catch (Exception e) { Log.Info($"FAILED the saves: {e.Message.ReplaceLineEndings(" ")}"); }
    }

    // In the step's Pre: what is queued here runs in this step's own item program, so a move's step is exact.
    private void Step(in TickInfo tick)
    {
        _step = tick.Step;
        if (_out != 0 && Saves.Status is { } s && s.Accepted != _accepted)
        {
            _accepted = s.Accepted;
            if (s is { State: "saving", LastReason: SaveReason.Request })
            {
                LabBots.Leave(_out);
                _out = 0;
            }
        }
        foreach (var t in _traffic.Values.Where(t => !t.Over))
        {
            try
            {
                if (t.Stop || (t.Left != 0 && _step > t.Left + AfterSteps))
                {
                    t.Over = Answered(t) || ++t.Waited > 300;
                    continue;
                }
                if (t.Left != 0 && t.Back == 0 && Read(t, t.Player) is { Initialized: true }) t.Standing++;
                for (var k = 0; k < (t.Swing ? 2 : Ways.Length); k++)
                {
                    var (item, from, to) = Ways[k];
                    if (t.Swing && t.Round % 2 == 1) (from, to) = (to, from);
                    Queue(t, item, from, to);
                }
                t.Round++;
            }
            catch (Exception e)
            {
                t.Over = true;
                Log.Info($"FAILED the traffic: {e.GetType().Name}: {e.Message.ReplaceLineEndings(" ")}");
            }
        }
    }

    // null: there is no such inventory. A read that throws is counted, and the traffic goes on with what it knows
    private static InventoryContents? Read(Traffic t, EntityId entity)
    {
        try { return Items.Read(entity); }
        catch (NotSupportedException e)
        {
            t.Unreadable++;
            t.Why = e.Message;
            return null;
        }
    }

    private static bool Answered(Traffic t)
    {
        lock (t.Results) return t.Results.Count >= t.Queued.Values.Sum();
    }

    private void Queue(Traffic t, string item, Place from, Place to)
    {
        EntityId Of(Place p) => p == Place.Backpack ? t.Player : p == Place.Storage ? t.Holder : t.Chest;
        var id = Items.All.First(i => i.Name == item).Id;
        // the fullest stack, as it is now; of somebody who left, where it was last: that is what a mod that heard of nothing asks for
        var best = Read(t, Of(from))?.Slots.Where(s => s.Item == id && s.Count > 0).MaxBy(s => s.Count);
        if (best is not null) t.Slots[(from, item)] = best.Slot;
        if (!t.Slots.TryGetValue((from, item), out var slot)) return;
        var way = $"{from} to {to}";
        var step = _step;
        t.Queued[way] = t.Queued.GetValueOrDefault(way) + 1;
        Items.Move(Of(from), slot, Of(to), 1).ContinueWith(r =>
        {
            var m = r.IsCompletedSuccessfully ? new Moved(way, step + (ulong)r.Result.Steps, r.Result.Status, r.Result.Done) : new Moved(way, step, ItemsStatus.Unavailable, -1);
            lock (t.Results) t.Results.Add(m);
        }, TaskContinuationOptions.ExecuteSynchronously);
    }

    private async Task Out(string name)
    {
        _accepted = Saves.Status?.Accepted ?? 0;
        _out = LabBots.All().First(b => b.InGame && b.Name.EndsWith(name, StringComparison.Ordinal)).Id;
        for (var n = 0; n < 600 && _out != 0; n++) await Steps(1);
        if (_out != 0) throw new InvalidOperationException("no world save was accepted");
    }

    private void Gone(PlayerLeftEvent e)
    {
        foreach (var t in _traffic.Values.Where(t => t.Player == e.Player.Entity && t.Left == 0 && !t.Over))
        {
            t.Left = e.Step;
            t.Saving = Saves.Status?.State == "saving";
            t.Reason = $"{Saves.Status?.LastReason}";
        }
    }

    private void Back(PlayerJoinedEvent e)
    {
        foreach (var t in _traffic.Values.Where(t => t.Player == e.Player.Entity && t.Left != 0 && t.Back == 0)) t.Back = e.Step;
    }

    private async Task Halt(EntityId player)
    {
        var t = _traffic[NameOf(player)];
        t.Stop = true;
        for (var n = 0; n < 400 && !t.Over; n++) await Steps(1);
    }

    private async Task Report(string name)
    {
        var t = _traffic.First(x => x.Key.EndsWith(name, StringComparison.Ordinal)).Value;
        for (var n = 0; n < 1200 && !t.Over; n++) await Steps(1);
        if (!t.Over) throw new InvalidOperationException($"the traffic of {name} did not end");
        List<Moved> all;
        lock (t.Results) all = [.. t.Results];
        var ways = new JsonObject();
        foreach (var (way, queued) in t.Queued)
        {
            var mine = all.Where(m => m.Way == way).ToList();
            bool Before(Moved m) => t.Left == 0 || m.Ran < t.Left;
            // the old storage is gone for good; the character's number is the next player's
            bool Theirs(Moved m) => t.Back != 0 && m.Ran >= t.Back && !way.Contains(nameof(Place.Storage), StringComparison.Ordinal);
            JsonObject Count(IEnumerable<Moved> of)
            {
                var o = new JsonObject();
                foreach (var g in of.GroupBy(m => m.Status).OrderBy(g => g.Key)) o[g.Key.ToString()] = g.Count();
                return o;
            }
            ways[way] = new JsonObject
            {
                ["queued"] = queued, ["answered"] = mine.Count, ["before"] = Count(mine.Where(Before)),
                ["last_ten"] = mine.Where(m => Before(m) && m.Ran + 10 >= t.Left).Sum(m => m.Done),
                ["at"] = mine.Where(m => t.Left != 0 && m.Ran == t.Left).Sum(m => m.Done),
                ["after"] = mine.Where(m => t.Left != 0 && m.Ran > t.Left && !Theirs(m)).Sum(m => m.Done),
                ["answers_after"] = Count(mine.Where(m => !Before(m) && m.Ran > t.Left && !Theirs(m))),
                ["back_again"] = Count(mine.Where(Theirs)),
            };
        }
        Say("REPORT", new() { ["player"] = name, ["left"] = t.Left, ["back"] = t.Back, ["standing"] = t.Standing, ["saving"] = t.Saving, ["reason"] = t.Reason, ["unreadable"] = t.Unreadable, ["why"] = t.Why, ["ways"] = ways });
    }

    // ---- a base, as gate-keeper founds one ----
    private async Task<WorldPosition> Base()
    {
        if (!Build.Bases.Any(b => !b.Abandoned))
        {
            static bool IsBase(GameDataEntry t)
            {
                try { return t.GetJson("BaseIdComponent") != null; }
                catch (KeyNotFoundException) { return false; }
            }
            var altar = Content.Templates.Where(t => t.Name.Contains("Altar", StringComparison.OrdinalIgnoreCase) && IsBase(t)).OrderBy(t => t.Name, StringComparer.Ordinal).First();
            var e = Build.PlaceProp(altar.Guid, await Ground(3800, 1434), null, 0, new BuildOptions { Flags = BuildFlags.AllowAltars | BuildFlags.InBases });
            for (var n = 0; n < 600 && !Build.Bases.Any(b => b.Altar == e && !b.Abandoned); n++) await Steps(1);
        }
        var home = Build.Bases.First(b => !b.Abandoned);
        for (var n = 0; n < 600 && World.Position(home.Altar) is null; n++) await Steps(1);
        return World.Position(home.Altar) ?? throw new InvalidOperationException("the base's altar has no position");
    }

    private static async Task<WorldPosition> Ground(double x, double z)
    {
        var box = Build.BoxBetween(new WorldPosition(x, 700, z), new WorldPosition(x, 1100, z));
        var cells = await Build.ReadAsync(box);
        for (var y = box.SizeY - 1; y >= 0; y--)
            if (cells[box.Index(0, y, 0)] is { Fill: > 0, Material: > 0 and < 128 } c)
                return new WorldPosition(x, Build.CornerOf(new CellPos(box.X, box.Y + y, box.Z)).Y + c.Fill / 255.0 * 0.5 + 0.05, z);
        throw new InvalidOperationException($"no ground at {x}, {z}");
    }
}
