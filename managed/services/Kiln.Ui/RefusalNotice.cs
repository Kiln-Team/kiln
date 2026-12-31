// SPDX-License-Identifier: MIT
// A server's refusal on screen. The REJECT arrives about 1.5 s before the game's own login error, whose dialog ("An
// update of the game is available") names no mod. The dialog can outlast the first toast. Renew it on dismissal
// and on returning to the main menu, replacing any copy still on screen.
namespace Kiln;

internal static class RefusalNotice
{
    internal const double InGameSeconds = 20, MenuSeconds = 30;
    private static readonly TimeSpan KeepFor = TimeSpan.FromMinutes(10);
    private static readonly object Lock = new();
    private static volatile Pending? _pending;
    private static int _started;

    internal sealed class Pending(string text, DateTime at)
    {
        private bool _errorSeen, _renewed;
        private ToastItem? _toast = UiEngine.AddToastAt(text, ToastKind.Error, InGameSeconds, HudAnchor.BottomRight, at);

        // The error flag covers every game error, so follow only the first after this rejection. A menu change
        // can come while the error is still open. In that case start the menu timer when the player closes it.
        internal bool Finished(GameScreen screen, UiNative.Popups? popups, bool enteredMenu, DateTime now)
        {
            if (now - at > KeepFor) return true;
            // Screen and tick callbacks follow publication of the same UI frame. A missing/stale snapshot
            // cannot prove dismissal, but must not suppress the original menu fallback.
            if (popups is not { } current || current.Frame != screen.Frame || screen.Frame == 0)
            {
                if (!enteredMenu) return false;
            }
            else if (!_renewed && (current.Flags & UiNative.PopupError) != 0) { _errorSeen = true; return false; }
            if (!enteredMenu && (!_errorSeen || _renewed)) return false;
            _renewed = true;
            var menu = screen.Kind == ScreenKind.MainMenu;
            _toast = UiEngine.AddToastAt(text, ToastKind.Error, menu ? MenuSeconds : InGameSeconds,
                HudAnchor.BottomRight, now, replace: _toast);
            UiEngine.Log(LogLevel.Info, menu ? "refusal shown again at the main menu" : "refusal shown again after the game's error popup");
            return menu;
        }
    }

    /// <summary>Subscribes once, as Kiln (no mod owns the handler, so no mod's unload removes it).</summary>
    public static void Start()
    {
        if (Interlocked.Exchange(ref _started, 1) != 0) return;
        var mod = ModContext.CurrentMod;
        ModContext.CurrentMod = null;
        try
        {
            using var noModFlow = ModAttribution.WithoutModFlow();  // Kiln's own, never a mod's
            Network.Rejected += OnRejected;
        }
        catch (Exception e)
        {
            UiEngine.Log(LogLevel.Warn, $"refusal notice: {e.Message} (a server's refusal shows only in kiln.log)");
        }
        finally
        {
            ModContext.CurrentMod = mod;
        }
    }

    /// <summary>Kiln.Network's client event (main thread).</summary>
    private static void OnRejected(string reason, IReadOnlyList<string> details)
    {
        var advert = Network.ServerAdvert;
        var text = NetRefusal.Notice(advert?.ServerName, reason, details, advert?.Modpack is not null);
        lock (Lock) _pending = new Pending(text, DateTime.UtcNow);
        Ui.Screens.EnsureTickInternal(); // opening or closing a popup alone does not change the screen
        UiEngine.Log(LogLevel.Info, "refusal shown: " + text.Replace("\n  ", " ").Replace('\n', ' '));
    }

    /// <summary>Keep the menu reminder even on builds with no popup read or UI tick.</summary>
    public static void ScreenChanged(GameScreen before, GameScreen now)
    {
        if (now.Kind == ScreenKind.MainMenu && before.Kind != ScreenKind.MainMenu) Tick(now, enteredMenu: true);
    }

    internal static void Tick(GameScreen screen, bool enteredMenu = false)
    {
        if (_pending is null) return;
        var popups = Ui.Screens.TickSubscribed ? UiNative.ReadPopups() : null;
        lock (Lock)
            if (_pending?.Finished(screen, popups, enteredMenu, DateTime.UtcNow) == true) _pending = null;
    }
}
