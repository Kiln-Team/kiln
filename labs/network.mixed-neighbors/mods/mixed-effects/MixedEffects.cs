// SPDX-License-Identifier: MIT
using Kiln;

public sealed class MixedEffects : Mod
{
    private readonly List<PlayerActionHold> holds = [];

    public override void OnLoad()
    {
        ServerUi.Register(new ServerWindow
        {
            Id = "sample", Title = "Mixed releases", Visible = _ => true,
            Page = _ => new ServerPage([]), Submit = _ => ValueTask.FromResult(ServerUiReply.Done())
        });
        Commands.Register("mixedshow", ctx =>
        {
            var who = ctx.Source.Player;
            if (who.IsNone) return;
            Visuals.Set(who, VisualOverride.Hide(VisualSlot.Head));
            Vfx.PlayAt(new VfxId(Guid.Parse("b96f417e-cfd3-4838-8adc-0eb9e631e7f2")), default, radius: -1);
            Sound.Play2D(new SoundId(Guid.Parse("1e5afe26-5ada-419d-bea2-b0e022f0e623")), scene: SoundScene.Ui);
            foreach (var player in Players.All)
            {
                var hint = ServerUi.Hint(player.Entity, "sample", "Mixed releases");
                // Cutting an attack in progress needs 1.0 on the server.
                var hold = player.HoldActionsWith(PlayerActions.Attack,
                    new PlayerActionHoldOptions { InProgress = PlayerActionHoldInProgress.Cut });
                holds.Add(hold);
                Log.Info($"mixed-effects actor={who} target={player.Entity} hint={hint} hold={hold.IsInstalled}");
            }
        }, CommandPermission.Everyone);
    }

    public override void OnUnload()
    {
        foreach (var hold in holds) hold.Dispose();
    }
}
