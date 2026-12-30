// SPDX-License-Identifier: MIT
// The game's own Esc-menu "Hide HUD" toggle (0.2.0-dev.33.43):
//  - native table layout (TableHudHidden 1152 bytes, offset 1144), older table / null slot fallback;
//  - RenderFrameEvent.HudHidden, PlayHudShown, PlayHud, World, Draw, WorldOverMenus;
//  - single native Hide HUD read per overlay frame;
//  - Hud.Show lines (including PlayHudOnly == false, e.g. kiln.creative), providers skipped without faulting;
//  - Hud.Panel (managed & native, PlayHudOnly == false), shown during Hud.BeginArrangement;
//  - non-interactive UiWindow hides without closing; interactive UiWindow and UiScreen stay drawn;
//  - Ui.Frame logic runs while its drawing and input claims stay out;
//  - toasts (everyday & dismissible, fallback & game look): hidden during play, timers run on so expired
//    toasts do not pile up on restore, shown as today when a game menu / chat / Kiln menu / interactive window
//    or screen is open;
//  - EMF canvases and Ui.GameHints follow Hide HUD;
//  - hidden while a game menu is open, symbol missing, and world change (Play -> Load -> PreGame -> Play).
#pragma warning disable KILNX033
using System.Numerics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using GameHudPartsTestSuite;
using Kiln;
using Kiln.FakeUi;
using WorldOverMenusTestSuite;
using Xunit;

namespace HideHudTestSuite;

[Collection(UiSerial.Name)]
public sealed unsafe class HideHudTests : IDisposable
{
    private static readonly DateTime T0 = new(2026, 12, 29, 12, 0, 0, DateTimeKind.Utc);

    private readonly IKilnBackend _previousBackend = Backend.Current;
    private readonly bool _previousHudReady = UiEngine.HudReady;
    private readonly UiNative.Frame _previousFrame = UiEngine.DrawContext.Frame;
    private readonly string _previousConfig = KilnPaths.Config;
    private readonly string _dir = Directory.CreateTempSubdirectory("kiln-hide-hud-").FullName;
    private readonly List<ModContext> _mods = [];
    private static ulong _frameNo = 9_000_000;
    private static GameUiState _uiState = GameUiState.Play;
    private static HudScreen _hudScreen = HudScreen.InGame;
    private static bool _screenAvailable = true;
    private static bool _nativeHudHidden;
    private static int _hudHiddenReads;
    private static int _drawRectCalls;
    private static readonly List<string> _drawnTexts = [];
    private static readonly List<string> _begunWindows = [];

    private sealed class CombinedBackend(UiNative.Table* uiTable) : IKilnBackend
    {
        public string Version => "test";
        public bool IsTickThread => true;
        public bool HasFeature(string name) => FakeUiTable.Features.Contains(name);
        public void Log(ulong owner, LogLevel level, string text) { }
        public nint Service(string name, uint minVersion)
        {
            if (name == "kiln.ui" && uiTable != null) return (nint)uiTable;
            if (name == "kiln.render" && CountingRender.Table != null) return (nint)CountingRender.Table;
            if (name == "kiln.types") return FakeHudTypes.Default.Pointer;
            return FakeUiTable.Other.TryGetValue(name, out var p) ? p : 0;
        }
    }

    public HideHudTests()
    {
        RenderDispatch.SetStartedForTests(0);
        KilnPaths.Config = _dir;
        HudLayouts.ResetForTests();
        HudLayouts.Debounce = TimeSpan.FromHours(1);
        HudLayouts.Load();
        FakeUiTable.Install();
        CountingRender.Install();
        CountingRender.Table->GetCamera = &GetCamera;
        CountingRender.Table->AcquireFrames = &NoAcquireFrames;
        CountingRender.Table->Release = &NoRelease;
        ref var t = ref FakeUiTable.Table->Base.Base.Base;
        t.GetScreen = &GetScreen;
        t.Begin = &BeginWindow;
        t.DrawText = &OnDrawText;
        t.DrawRect = &OnDrawRect;
        t.TextSize = &OnTextSize;
        Backend.Current = new CombinedBackend((UiNative.Table*)FakeUiTable.Table);
        UiNative.ResetForTests();
        RenderNative.ResetForTests();
        UiEngine.ClearToasts();
        UiEngine.HudReady = true;
        _uiState = GameUiState.Play;
        _hudScreen = HudScreen.InGame;
        _screenAvailable = true;
        _nativeHudHidden = false;
        _hudHiddenReads = 0;
        _drawRectCalls = 0;
        _drawnTexts.Clear();
        _begunWindows.Clear();
        UiNative.HudHiddenOverride = () =>
        {
            _hudHiddenReads++;
            return _nativeHudHidden;
        };
    }

    public void Dispose()
    {
        UiHudNativePanels.HiddenFrame = null;
        HostAccess.Current = null;
        foreach (var m in _mods) m.Retire();
        UiEngine.ClearToasts();
        GameHintsRuntime.ResetForTests();
        GameHudPlayHide.ResetForTests();
        GameHudParts.ResetForTests();
        FakeGameHud.Free();
        GameHudNative.ResetForTests();
        HudLayouts.ResetForTests();
        KilnPaths.Config = _previousConfig == Path.Combine(KilnPaths.Root, "config") ? null! : _previousConfig;
        UiEngine.DrawContext.Frame = _previousFrame;
        UiEngine.HudReady = _previousHudReady;
        // Not the value found: before the process's first subscription it is 0, and RenderFrameEvent's static constructor
        // starts the dispatcher only once, so putting 0 back would leave every later test without render frames.
        RenderDispatch.SetStartedForTests(1);
        Backend.Current = _previousBackend;
        UiNative.ResetForTests();
        RenderNative.ResetForTests();
        CountingRender.Free();
        FakeUiTable.Free();
        Capabilities.Reset();
        Directory.Delete(_dir, true);
    }

    private ModContext Mod(string id, ulong owner)
    {
        var mod = HostAccess.CreateContext(new ModInfo(id, id, "1.0.0", _dir), owner, _dir);
        _mods.Add(mod);
        HostAccess.Current = mod;
        return mod;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int GetScreen(UiNative.Screen* s)
    {
        if (!_screenAvailable) return 1;
        *s = default;
        s->Size = (uint)sizeof(UiNative.Screen);
        s->Available = 1;
        s->UiState = (byte)_uiState;
        s->HudScreen = (byte)_hudScreen;
        s->Frame = _frameNo;
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static byte BeginWindow(NativeStr title, byte* open, uint flags)
    {
        _begunWindows.Add(title.ToString());
        return 1;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static void OnDrawText(float x, float y, uint rgba, float size, NativeStr text) =>
        _drawnTexts.Add(text.ToString());

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static void OnDrawRect(float x0, float y0, float x1, float y1, uint rgba, float rounding, int filled) =>
        _drawRectCalls++;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static void OnTextSize(NativeStr text, float size, float* w, float* h)
    {
        *w = 8f * (float)text.Len;
        *h = 16f;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static byte NativeHudHiddenFn() => _nativeHudHidden ? (byte)1 : (byte)0;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int GetCamera(RenderNative.Camera* c)
    {
        if (c != null) *c = new RenderNative.Camera { Size = (uint)sizeof(RenderNative.Camera) };
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int NoAcquireFrames(ulong owner, ulong* handle)
    {
        if (handle != null) *handle = 0;
        return 1;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int NoRelease(ulong handle) => 0;

    private static UiNative.Frame MakeFrame(bool menuOpen = false, bool capturing = false) => new()
    {
        Size = (uint)sizeof(UiNative.Frame),
        Number = ++_frameNo,
        DeltaSeconds = 1f / 60f,
        Width = 1920,
        Height = 1080,
        DpiScale = 1,
        MenuOpen = (byte)(menuOpen ? 1 : 0),
        Capturing = (byte)(capturing ? 1 : 0),
    };

    private static void StepOverlayFrame(GameUiState state, HudScreen hud, bool hidden, bool menuOpen = false, bool capturing = false)
    {
        _screenAvailable = true;
        _uiState = state;
        _hudScreen = hud;
        _nativeHudHidden = hidden;
        _drawnTexts.Clear();
        _begunWindows.Clear();
        _drawRectCalls = 0;
        FakeUiTable.Texts.Clear();
        CountingRender.Clear();
        UiEngine.Frame(MakeFrame(menuOpen, capturing));
    }

    private static GameScreen ScreenOf(GameUiState state, HudScreen hud) =>
        new(state, hud, GameScreen.KindOf(state, hud, 0), 0, null, 0, 1);

    private static RenderFrameEvent MakeRenderEvent(GameScreen screen, bool hudHidden) => new()
    {
        Width = 1920,
        Height = 1080,
        Scale = 1,
        Camera = new RenderCamera(new WorldPosition(0, 0, 0), Quaternion.Identity, MathF.PI / 3),
        ScreenSnapshot = screen,
        HudHidden = hudHidden,
    };

    [Fact]
    public void TableHudHidden_layout_matches_native_and_older_table_falls_back_to_false()
    {
        Assert.Equal(1144, sizeof(UiNative.TableModKeys));
        Assert.Equal(1152, sizeof(UiNative.TableHudHidden));
        Assert.Equal(1144, (int)Marshal.OffsetOf<UiNative.TableHudHidden>(nameof(UiNative.TableHudHidden.HudHiddenFn)));

        UiNative.HudHiddenOverride = null;
        var big = (UiNative.TableHudHidden*)NativeMemory.AllocZeroed((nuint)sizeof(UiNative.TableHudHidden));
        try
        {
            Buffer.MemoryCopy(FakeUiTable.Table, big, sizeof(UiNative.TableHudHidden), sizeof(UiNative.Table4));
            var hdr = &((UiNative.Table*)big)->Header;
            hdr->Size = (uint)sizeof(UiNative.TableHudHidden);
            big->HudHiddenFn = &NativeHudHiddenFn;

            Backend.Current = new CombinedBackend((UiNative.Table*)big);
            UiNative.ForgetTables();

            _nativeHudHidden = false;
            Assert.False(UiNative.HudHidden());
            _nativeHudHidden = true;
            Assert.True(UiNative.HudHidden());

            // Null slot returns false cleanly.
            big->HudHiddenFn = null;
            Assert.False(UiNative.HudHidden());

            // Older table smaller than TableHudHidden returns false without reading past Header.Size.
            big->HudHiddenFn = &NativeHudHiddenFn;
            hdr->Size = (uint)sizeof(UiNative.TableModKeys);
            Assert.False(UiNative.HudHidden());
        }
        finally
        {
            Backend.Current = new CombinedBackend((UiNative.Table*)FakeUiTable.Table);
            UiNative.ForgetTables();
            NativeMemory.Free(big);
        }
    }

    [Fact]
    public void RenderFrameEvent_hides_PlayHud_and_World_but_keeps_Draw_and_WorldOverMenus_and_restores_cleanly()
    {
        var shown = MakeRenderEvent(ScreenOf(GameUiState.Play, HudScreen.InGame), hudHidden: false);
        Assert.False(shown.HudHidden);
        Assert.True(shown.PlayHudShown);

        var hidden = MakeRenderEvent(ScreenOf(GameUiState.Play, HudScreen.InGame), hudHidden: true);
        Assert.True(hidden.HudHidden);
        Assert.False(hidden.PlayHudShown);

        // PlayHud and World submit 0 primitives while hidden, measurements and projections keep working.
        CountingRender.Clear();
        hidden.Draw.Begin();
        try
        {
            hidden.PlayHud.Line(0, 0, 10, 10, Color.Red);
            hidden.PlayHud.Text(5, 5, "mount");
            Assert.True(hidden.World.Marker(new WorldPosition(0, 0, 10), Color.Orange));
            Assert.True(hidden.World.Label(new WorldPosition(0, 0, 10), "Home"));
            hidden.World.Line(new WorldPosition(-1, 0, 10), new WorldPosition(1, 0, 10), Color.Green);
            Assert.Equal(0, CountingRender.All);
            Assert.True(hidden.PlayHud.MeasureText("mount").Width > 0);

            // Draw and WorldOverMenus still submit primitives (e.g. photo mode controls).
            hidden.Draw.Text(10, 10, "Photo Mode");
            Assert.True(hidden.WorldOverMenus.Marker(new WorldPosition(0, 0, 10), Color.White));
            Assert.True(CountingRender.All > 0);
        }
        finally
        {
            hidden.Draw.End();
        }

        // Restoring HudHidden = false immediately restores PlayHud and World with no faults.
        CountingRender.Clear();
        shown.Draw.Begin();
        try
        {
            shown.PlayHud.Text(5, 5, "mount");
            Assert.True(shown.World.Marker(new WorldPosition(0, 0, 10), Color.Orange));
            Assert.True(CountingRender.All >= 2);
        }
        finally
        {
            shown.Draw.End();
        }
    }

    [Fact]
    public void RenderDispatch_reads_HudHidden_once_per_frame_and_tracks_world_changes_and_menus()
    {
        // Mark started BEFORE Events.On<RenderFrameEvent> so its static ctor does not spawn the background timer.
        RenderDispatch.SetStartedForTests(1);
        Mod("render-mod", 50001);
        var seen = new List<(bool HudHidden, bool PlayHudShown, ScreenKind Kind)>();
        using var sub = Events.On<RenderFrameEvent>(e => seen.Add((e.HudHidden, e.PlayHudShown, e.Screen.Kind)));

        _hudHiddenReads = 0;
        StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: true);
        Assert.Equal(1, _hudHiddenReads);  // hot path: at most one read per frame
        Assert.Single(seen);
        Assert.Equal((true, false, ScreenKind.InGame), seen[0]);

        // Hidden while Esc menu is open: HudHidden stays true, PlayHudShown false, Kind PauseMenu.
        seen.Clear();
        StepOverlayFrame(GameUiState.Play, HudScreen.SystemMenu, hidden: true);
        Assert.Equal((true, false, ScreenKind.PauseMenu), Assert.Single(seen));

        // World change: Play -> Load -> PreGame -> Load -> Play (persisted flag stays true, then cleared).
        seen.Clear();
        StepOverlayFrame(GameUiState.Load, HudScreen.Invalid, hidden: true);
        Assert.Equal((false, false, ScreenKind.Loading), Assert.Single(seen));

        seen.Clear();
        StepOverlayFrame(GameUiState.PreGame, HudScreen.Invalid, hidden: true);
        Assert.Equal((false, false, ScreenKind.MainMenu), Assert.Single(seen));

        seen.Clear();
        StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: true);
        Assert.Equal((true, false, ScreenKind.InGame), Assert.Single(seen));

        seen.Clear();
        StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: false);
        Assert.Equal((false, true, ScreenKind.InGame), Assert.Single(seen));
    }

    [Fact]
    public void Hud_lines_including_creative_hide_in_play_stay_on_menus_and_restore_cleanly()
    {
        Mod("creative-like", 50002);
        var providerCalls = 0;
        using var creative = Hud.Show("kiln.creative", "Creative", HudAnchor.TopRight, Color.Yellow);  // PlayHudOnly == false
        using var status = Hud.Show("mod.status", () => { providerCalls++; return "War Horse"; }, HudAnchor.TopLeft);
        status.PlayHudOnly = true;

        // Visible in normal play.
        StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: false);
        Assert.Contains("Creative", _drawnTexts);
        Assert.Contains("War Horse", _drawnTexts);
        Assert.Equal(1, providerCalls);

        // Hidden in play: ALL Hud.Show lines (even PlayHudOnly == false like Creative) hide and providers are not called.
        StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: true);
        Assert.DoesNotContain("Creative", _drawnTexts);
        Assert.DoesNotContain("War Horse", _drawnTexts);
        Assert.Equal(1, providerCalls);

        // Hidden while a game menu is open: non-PlayHudOnly lines (Creative) show as today; PlayHudOnly stays hidden.
        StepOverlayFrame(GameUiState.Play, HudScreen.SystemMenu, hidden: true);
        Assert.Contains("Creative", _drawnTexts);
        Assert.DoesNotContain("War Horse", _drawnTexts);
        Assert.Equal(1, providerCalls);

        // Shown again in play: both lines return intact with no state lost.
        StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: false);
        Assert.Contains("Creative", _drawnTexts);
        Assert.Contains("War Horse", _drawnTexts);
        Assert.Equal(2, providerCalls);
    }

    [Fact]
    public void Hud_panels_managed_and_native_hide_in_play_show_in_arrangement_and_menus_and_restore()
    {
        var mod = Mod("panel-mod", 50003);
        using var alwaysPanel = Hud.Panel("mount", new HudPanelOptions { Width = 200, Height = 80, PlayHudOnly = false });
        using var playOnlyPanel = Hud.Panel("stamina", new HudPanelOptions { Width = 120, Height = 24, PlayHudOnly = true });
        var nativePanel = HudPanels.RegisterNative(777, "native:rider", "Rider", "hud",
            new HudPanelOptions { Width = 180, Height = 60, PlayHudOnly = false });
        try
        {
            StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: false);
            Assert.True(alwaysPanel.IsVisible);
            Assert.True(playOnlyPanel.IsVisible);
            Assert.True(HudPanels.TryReadNative(nativePanel, out _, out _, out var nv, out _, out _) && nv);

            // Hide HUD in play: ALL panels (even PlayHudOnly == false, managed and native) hide.
            StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: true);
            Assert.False(alwaysPanel.IsVisible);
            Assert.False(playOnlyPanel.IsVisible);
            Assert.True(HudPanels.TryReadNative(nativePanel, out _, out _, out nv, out _, out _) && !nv);

            // Hidden while a game menu is open: PlayHudOnly == false panel behaves as today (visible); PlayHudOnly stays false.
            StepOverlayFrame(GameUiState.Play, HudScreen.Map, hidden: true);
            Assert.True(alwaysPanel.IsVisible);
            Assert.False(playOnlyPanel.IsVisible);
            Assert.True(HudPanels.TryReadNative(nativePanel, out _, out _, out nv, out _, out _) && nv);

            // HUD arrangement open while Hide HUD is on: panels remain visible for arranging.
            HostAccess.Current = mod;
            using (var arrange = Hud.BeginArrangement())
            {
                Assert.NotNull(arrange);
                StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: true);
                Assert.True(alwaysPanel.IsVisible);
                Assert.True(playOnlyPanel.IsVisible);
            }

            // Shown again in play: all panels come back cleanly.
            StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: false);
            Assert.True(alwaysPanel.IsVisible);
            Assert.True(playOnlyPanel.IsVisible);
            Assert.True(HudPanels.TryReadNative(nativePanel, out _, out _, out nv, out _, out _) && nv);
        }
        finally
        {
            nativePanel.Dispose();
        }
    }

    [Fact]
    public void Passive_window_and_frame_drawing_hide_while_frame_logic_windows_and_screens_keep_working()
    {
        Mod("window-mod", 50004);
        var hudWindowDraws = 0;
        var interactiveDraws = 0;
        var screenDraws = 0;
        var uiFrameDraws = 0;
        using var passiveWin = Ui.Window("Mount Panel", _ => hudWindowDraws++,
            new UiWindowOptions { Interactive = false, StartOpen = true });
        using var activeWin = Ui.Window("Mod Settings", _ => interactiveDraws++,
            new UiWindowOptions { Interactive = true, StartOpen = true });
        using var screen = Ui.Screen("My Screen", _ => screenDraws++);
        screen.Open();
        Action<UiDraw> onUiFrame = ui =>
        {
            uiFrameDraws++;
            ui.DrawText(0, 0, "mount");
            ui.DrawText(UiLayer.Foreground, 0, 0, "hint", Color.White);
        };
        Ui.Frame += onUiFrame;
        try
        {
            StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: false);
            Assert.Equal(1, hudWindowDraws);
            Assert.Equal(1, interactiveDraws);
            Assert.Equal(1, screenDraws);
            Assert.Equal(1, uiFrameDraws);

            Assert.Contains("mount", _drawnTexts);
            Assert.Contains("hint", FakeUiTable.Texts);
            StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: true);
            Assert.True(passiveWin.Open);
            Assert.Equal(1, hudWindowDraws);
            Assert.Equal(2, interactiveDraws);
            Assert.Equal(2, screenDraws);
            Assert.Equal(2, uiFrameDraws);
            Assert.DoesNotContain("mount", _drawnTexts);
            Assert.DoesNotContain("hint", FakeUiTable.Texts);

            // Hidden while a game menu is open: non-interactive window & Ui.Frame draw as today.
            StepOverlayFrame(GameUiState.Play, HudScreen.SystemMenu, hidden: true);
            Assert.Equal(2, hudWindowDraws);
            Assert.Equal(3, interactiveDraws);
            Assert.Equal(3, screenDraws);
            Assert.Equal(3, uiFrameDraws);
            Assert.Contains("mount", _drawnTexts);

            // Shown again in play: passive window and Ui.Frame come back cleanly.
            StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: false);
            Assert.Equal(3, hudWindowDraws);
            Assert.Equal(4, interactiveDraws);
            Assert.Equal(4, screenDraws);
            Assert.Equal(4, uiFrameDraws);
            Assert.Contains("mount", _drawnTexts);
            Assert.Contains("hint", FakeUiTable.Texts);
        }
        finally
        {
            Ui.Frame -= onUiFrame;
        }
    }

    private static readonly List<byte> FrameScopes = [];
    private static uint _keyFlags;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static void Scope(byte begin) => FrameScopes.Add(begin);

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static byte ReadKey(uint key, uint flags)
    {
        if (key != (uint)UiKey.Enter) return 0;
        _keyFlags = flags;
        return 1;
    }

    [Fact]
    public void Overlay_hold_keeps_both_frame_handlers_running_but_hides_even_raw_draws_until_released()
    {
        GameHudPlayHide.ResetForTests();
        GameHudPlayHide.SubscribeTick = static () => { };
        FakeGameHud.Install(withParts: true, withPlayHide: true);
        Capabilities.Reset();
        RenderDispatch.SetStartedForTests(1);
        Mod("movie", 50102);
        using var panel = Hud.Panel("controls", new HudPanelOptions { Width = 80, Height = 24 });
        UiHudNativePanels.HiddenFrame = &Scope;
        FrameScopes.Clear();
        var seen = new List<(bool Toggle, bool Shown, bool Measured)>();
        using var sub = Events.On<RenderFrameEvent>(e =>
        {
            seen.Add((e.HudHidden, e.PlayHudShown, e.Draw.MeasureText("key").Width > 0));
            e.Draw.Line(0, 0, 2, 2, Color.White);
            e.PlayHud.Line(0, 0, 2, 2, Color.White);
            e.WorldOverMenus.Marker(new WorldPosition(0, 0, 10), Color.White);
        });
        var frames = 0;
        void Handler(UiDraw ui) { ++frames; ui.DrawText(0, 0, "prompt"); }
        Ui.Frame += Handler;
        try
        {
            using (Ui.GameHud.HidePlayDisplay(new() { HideKilnOverlay = true }))
            {
                for (var i = 0; i < 2; ++i)
                {
                    StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: false);
                    Assert.False(panel.IsVisible);
                    Assert.Equal(i + 1, frames);
                    Assert.Equal(0, CountingRender.All);
                    Assert.DoesNotContain("prompt", _drawnTexts);
                }
            }
            StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: false);
            Assert.Equal(3, frames);
            Assert.Equal(new byte[] { 1, 0, 1, 0 }, FrameScopes);
            Assert.Equal([(false, false, true), (false, false, true), (false, true, true)], seen);
            Assert.True(panel.IsVisible);
            Assert.True(CountingRender.All >= 2);
            Assert.Contains("prompt", _drawnTexts);
        }
        finally { Ui.Frame -= Handler; }
    }

    [Fact]
    public void Hidden_frame_keeps_key_logic_and_layout_and_can_open_a_window_and_screen()
    {
        Mod("mount", 50101);
        var windowDraws = 0;
        var screenDraws = 0;
        using var window = Ui.Window("Mount", ui => { ++windowDraws; ui.DrawText(0, 0, "window"); },
            new UiWindowOptions { StartOpen = false });
        using var screen = Ui.Screen("Stable", ui => { ++screenDraws; ui.DrawText(0, 0, "stable"); });
        FrameScopes.Clear();
        var host = new UiHudNativePanels.FrameHost { HiddenFrame = &Scope };
        host.Base.Header = new() { Version = 1, Size = (uint)sizeof(UiHudNativePanels.Host) };
        FakeUiTable.Other["kiln.internal.ui.hudpanels"] = (nint)(&host);
        UiHudNativePanels.Start();
        Assert.True(UiHudNativePanels.HiddenFrame == null);
        host.Base.Header.Size = (uint)sizeof(UiHudNativePanels.FrameHost);
        UiHudNativePanels.Start();
        FakeUiTable.Other.Remove("kiln.internal.ui.hudpanels");
        FakeUiTable.Table->Base.KeyPressed = &ReadKey;
        var keys = 0;
        var sizes = new List<(float, float, float)>();
        void Handler(UiDraw ui)
        {
            if (ui.KeyPressed(UiKey.Enter, repeat: true, claim: true)) ++keys;
            sizes.Add((ui.Width, ui.Cursor.AvailWidth, ui.MeasureText("key").Width));
            ui.DrawRect(0, 0, 8, 8, Color.White);
            if (keys == 1) { window.Open = true; screen.Open(); }
            ui.PushStyleRaw(UiStyle.Player);  // even a throw must restore the look and hidden scope
            if (keys == 2) throw new InvalidOperationException("test draw fault");
        }
        Ui.Frame += Handler;
        try
        {
            for (var i = 0; i < 3; ++i)
            {
                StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: true);
                Assert.Equal(i + 1, keys);
                Assert.Equal(1u, _keyFlags);  // repeat, no claim
                Assert.False(UiEngine.DrawContext.HiddenFrame);
                Assert.Equal(0, UiEngine.DrawContext.LookDepth);
            }
            Assert.Equal(2, windowDraws);
            Assert.Equal(2, screenDraws);
            Assert.Contains("window", _drawnTexts);
            Assert.Contains("stable", _drawnTexts);
            Assert.Equal(new byte[] { 1, 0, 1, 0, 1, 0 }, FrameScopes);
            window.Open = false;
            screen.Close();
            StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: true);
            Assert.Equal(0, _drawRectCalls);
            StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: false);
            Assert.Equal(1, _drawRectCalls);
            Assert.Equal(5, keys);
            Assert.Equal(3u, _keyFlags);
            Assert.All(sizes, size => Assert.Equal((1920f, 600f, 24f), size));
        }
        finally { Ui.Frame -= Handler; }
    }

    [Fact]
    public void Toasts_hide_during_play_expire_on_time_without_piling_up_and_show_with_menus_or_windows()
    {
        var ui = UiEngine.DrawContext;
        ui.Frame = MakeFrame();

        // 1. Everyday and dismissible toasts raised while HUD is hidden in play are NOT drawn,
        //    and timed toasts expire while hidden so they never pop out when HUD comes back.
        UiEngine.AddToastAt("Auto Loot: inventory full", ToastKind.Warning, 3.0, HudAnchor.BottomLeft, T0);
        UiEngine.AddToastAt("Longer notice", ToastKind.Info, 10.0, HudAnchor.BottomRight, T0);
        UiEngine.AddToastAt("Mods did not start", ToastKind.Warning, 12.0, HudAnchor.BottomRight, T0, dismiss: true);

        _drawnTexts.Clear();
        UiEngine.DrawToasts(ui, hideEveryday: false, hideAll: true, T0.AddSeconds(1));
        Assert.Empty(_drawnTexts);
        Assert.Equal(3, UiEngine.ToastsNow().Length);

        // At T0 + 4s while still hidden: the 3s toast has expired and is pruned; nothing drawn.
        UiEngine.DrawToasts(ui, hideEveryday: false, hideAll: true, T0.AddSeconds(4));
        Assert.Empty(_drawnTexts);
        Assert.Equal(2, UiEngine.ToastsNow().Length);
        Assert.DoesNotContain(UiEngine.ToastsNow(), t => t.Text == "Auto Loot: inventory full");

        // At T0 + 5s HUD comes back: expired toast does NOT pop out; remaining live toasts draw cleanly.
        _drawnTexts.Clear();
        UiEngine.DrawToasts(ui, hideEveryday: false, hideAll: false, T0.AddSeconds(5));
        Assert.DoesNotContain("Auto Loot: inventory full", _drawnTexts);
        Assert.Contains("Longer notice", _drawnTexts);
        Assert.Contains("Mods did not start", _drawnTexts);

        // 2. End-to-end through UiEngine.Frame: toast hidden in play, shown when a game menu, chat,
        //    interactive UiWindow, or UiScreen is open.
        UiEngine.ClearToasts();
        UiEngine.AddToast("Inventory full", ToastKind.Warning, 10.0);

        StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: true);
        Assert.DoesNotContain("Inventory full", _drawnTexts);

        StepOverlayFrame(GameUiState.Play, HudScreen.SystemMenu, hidden: true);
        Assert.Contains("Inventory full", _drawnTexts);

        StepOverlayFrame(GameUiState.Play, HudScreen.TextChat, hidden: true);
        Assert.Contains("Inventory full", _drawnTexts);

        Mod("toast-win-mod", 50005);
        using (var win = Ui.Window("Tools", _ => { }, new UiWindowOptions { Interactive = true, StartOpen = true }))
        {
            StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: true);
            Assert.Contains("Inventory full", _drawnTexts);
            win.Open = false;
        }

        StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: true);
        Assert.DoesNotContain("Inventory full", _drawnTexts);

        using (var scr = Ui.Screen("Dialog", _ => { }))
        {
            scr.Open();
            StepOverlayFrame(GameUiState.Play, HudScreen.InGame, hidden: true);
            Assert.Contains("Inventory full", _drawnTexts);
        }
    }

    [Fact]
    public void A_full_stack_of_notices_awaiting_dismissal_survives_everyday_toasts_in_order()
    {
        for (var i = 0; i < 8; ++i)
            UiEngine.AddToastAt($"notice {i}", ToastKind.Warning, 1, HudAnchor.BottomLeft, T0, dismiss: true);
        UiEngine.DrawToasts(UiEngine.DrawContext, false, true, T0.AddMinutes(1));
        UiEngine.AddToastAt("loot", ToastKind.Info, 5, HudAnchor.BottomLeft, T0.AddMinutes(1));
        Assert.Equal(Enumerable.Range(0, 8).Select(i => $"notice {i}"), UiEngine.ToastsNow().Select(t => t.Text));
    }

    [Fact]
    public void GameHints_follow_Hide_HUD_and_restore_cleanly()
    {
        GameHintsRuntime.ResetForTests();
        FakeGameHud.Install(withParts: false, withPlayHide: false, withHints: true);
        Capabilities.Reset();
        Mod("hints-mod", 50006);
        var playHint = new GameHint("Mount") { Key = new KeyChord('R', KeyMods.None), Screens = [HudScreen.InGame] };
        var bagHint = new GameHint("Sort") { Key = new KeyChord('G', KeyMods.None), Screens = [HudScreen.Backpack] };
        Assert.True(Ui.GameHints.Set("mount", playHint).Ok);
        Assert.True(Ui.GameHints.Set("sort", bagHint).Ok);

        _nativeHudHidden = false;
        GameHintsRuntime.Tick(ScreenOf(GameUiState.Play, HudScreen.InGame));
        Assert.Equal(["Mount"], FakeGameHud.LastHints);

        _nativeHudHidden = true;
        GameHintsRuntime.Tick(ScreenOf(GameUiState.Play, HudScreen.InGame));
        Assert.Empty(FakeGameHud.LastHints);

        // On Backpack menu while Hide HUD is on: menu hints still show as today.
        GameHintsRuntime.Tick(ScreenOf(GameUiState.Play, HudScreen.Backpack));
        Assert.Equal(["Sort"], FakeGameHud.LastHints);

        // Shown again in play: play hint comes back with no re-registration.
        _nativeHudHidden = false;
        GameHintsRuntime.Tick(ScreenOf(GameUiState.Play, HudScreen.InGame));
        Assert.Equal(["Mount"], FakeGameHud.LastHints);

        Ui.GameHints.Clear();
    }
}
