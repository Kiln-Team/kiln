// SPDX-License-Identifier: MIT
// CharacterEditor (0.2.0-dev.33.18, experimental KILNX037): client-side hooks, 3D draft preview, and native tabs/controls
// inside the game's character creator and in-game barber. Wraps kiln.character_editor v1.
using System.Diagnostics.CodeAnalysis;
using System.Reflection;
using System.Runtime.CompilerServices;

namespace Kiln;

/// <summary>
/// Hooks, 3D draft preview, and native UI tabs inside the game's character creator and in-game barber (client-only).
/// Since 0.2.0-dev.33.18 (experimental).
/// </summary>
/// <remarks>
/// <para>Lifecycle events (<see cref="CharacterEditorOpenedEvent"/>, <see cref="CharacterEditorDraftResetEvent"/>,
/// <see cref="CharacterEditorFinishedEvent"/>, <see cref="CharacterEditorTabChangedEvent"/>) are raised through
/// <see cref="Events"/> on the client's tick thread. During a handler, live draft and preview operations target
/// the page that raised the event. If it has closed, <see cref="IsOpen"/> is false, <see cref="CurrentLook"/> is null
/// and draft and preview edits are ignored. Lifecycle events do not duplicate <see cref="CharacterLookChangingEvent"/> or
/// <see cref="CharacterLookChangedEvent"/>.</para>
/// <para>Preview overrides set with <see cref="SetPreview(CharacterLook?)"/> or <see cref="SetPreview(VisualOverride)"/>
/// apply only to the editor's 3D preview model, beat body-slot <see cref="Visuals.SetLocalPreview(VisualOverride)"/>,
/// and clear automatically when the creator or barber closes.</para>
/// <para>Tabs registered with <see cref="SetTab"/> appear alongside the game's built-in tabs using the game's own UI
/// widgets and are cleaned up automatically when the owning mod unloads. When no mod registers a tab, the game's UI is
/// untouched.</para>
/// </remarks>
[Experimental(LookApi.Id, UrlFormat = LookApi.Url)]
public static class CharacterEditor
{
    /// <summary>Capability name for character editor lifecycle hooks and draft editing.</summary>
    public const string Capability = "ui.character_editor";

    /// <summary>Capability name for adding native tabs and controls inside the creator and barber.</summary>
    public const string NativeTabsCapability = "ui.character_editor.native";

    /// <summary>Capability name for 3D draft preview overrides inside the creator and barber.</summary>
    public const string PreviewCapability = "ui.character_editor.preview";

    /// <summary>Capability name for a body shape on the figure in the game's character previews. Since 0.2.0-dev.33.42 (mod API 0.2.82).</summary>
    public const string PreviewShapeCapability = "visuals.body_preview";

    /// <summary>Capability name for mods' body parts on the figure in the game's character previews. Since 0.2.0-dev.33.42 (mod API 0.2.82).</summary>
    public const string PreviewPartsCapability = "visuals.preview_parts";

    /// <summary>Capability name for mods' presets as tiles in the game's own creator and barber. Since 0.2.0-dev.33.42 (mod API 0.2.82).</summary>
    public const string PresetTilesCapability = "ui.character_editor.presets";

    /// <summary>True on a game client when character editor lifecycle hooks are active.</summary>
    [AnyThread, CapabilityGuard(Capability)]
    public static bool Available => CharacterEditorRuntime.IsAvailable();

    /// <summary>True on a game client when mods can add native tabs inside the creator and barber.</summary>
    [AnyThread, CapabilityGuard(NativeTabsCapability)]
    public static bool NativeTabsAvailable => CharacterEditorRuntime.IsNativeTabsAvailable();

    /// <summary>True on a game client when 3D draft preview overrides are active.</summary>
    [AnyThread, CapabilityGuard(PreviewCapability)]
    public static bool PreviewAvailable => CharacterEditorRuntime.IsPreviewAvailable();

    /// <summary>True on a game client when the game's character previews (the creator, the barber, the inventory and character
    /// pages) draw a body shape: the draft's, the character's own, or a mod's <see cref="SetPreviewShape"/>. Not yet seen in a
    /// running game. Since 0.2.0-dev.33.42 (mod API 0.2.82).</summary>
    [AnyThread, CapabilityGuard(PreviewShapeCapability)]
    public static bool PreviewShapeAvailable => CharacterEditorRuntime.IsPreviewShapeAvailable();

    /// <summary>True on a game client when the figure in the game's character previews (the creator, the barber, the inventory
    /// and character pages) wears mods' body parts: those a mod shows with <c>SetPreview</c>, the draft's,
    /// or what the character wears in the world. Not yet seen in a running game. Since 0.2.0-dev.33.42 (mod API 0.2.82).</summary>
    [AnyThread, CapabilityGuard(PreviewPartsCapability)]
    public static bool PreviewPartsAvailable => CharacterEditorRuntime.IsPreviewPartsAvailable();

    /// <summary>True on a game client when a mod's preset with <c>CharacterPresetBlock.InCreator</c> gets a tile in the first
    /// tab of the game's creator and barber. Not yet seen in a running game. Since 0.2.0-dev.33.42 (mod API 0.2.82).</summary>
    [AnyThread, CapabilityGuard(PresetTilesCapability)]
    public static bool PresetTilesAvailable => CharacterEditorRuntime.IsPresetTilesAvailable();

    /// <summary>The mods' presets that have a tile in the game's own list now, in its order, locked ones too. In the main menu
    /// that is the creator's list, in a world the barber's: on a joined server only presets that server has too, and none
    /// where <see cref="KeepsWholeDraft"/> is false. Empty when no preset asks for a tile
    /// (<see cref="CharacterPresetInfo.InCreator"/>), and on a dedicated server. Since 0.2.0-dev.33.42 (mod API 0.2.82).</summary>
    [AnyThread]
    public static IReadOnlyList<CharacterPresetInfo> PresetTiles => CharacterEditorPresets.Current;

    /// <summary>True while either the main-menu character creator or the in-game barber is open on this client.</summary>
    [AnyThread]
    public static bool IsOpen => CharacterEditorRuntime.IsOpen();

    /// <summary>Which customization screen is open on this client (<see cref="CharacterEditorMode.None"/> when closed).</summary>
    [AnyThread]
    public static CharacterEditorMode CurrentMode => CharacterEditorRuntime.CurrentMode();

    /// <summary>The new character's identity while the main-menu character creator is open, or
    /// <see cref="CharacterKey.None"/> otherwise.</summary>
    [AnyThread]
    public static CharacterKey CurrentCharacter => CharacterEditorRuntime.CurrentCharacter();

    /// <summary>The current draft name while the main-menu character creator is open, or empty otherwise.</summary>
    [AnyThread]
    public static string CurrentName => CharacterEditorRuntime.CurrentName();

    /// <summary>The current draft <see cref="CharacterLook"/> (including any staged non-vanilla look overlay) while an
    /// editor is open, or null when closed. At the barber <see cref="CharacterLook.Shape"/> shows the draft's choice or
    /// the character's last known size. Until that size arrives it shows <see cref="BodyShape.Normal"/>. Since 0.2.0-dev.33.42 (mod API 0.2.82).</summary>
    [AnyThread]
    public static CharacterLook? CurrentLook => CharacterEditorRuntime.CurrentLook();

    /// <summary>Registers or updates a native customization tab owned by the calling mod. Disposing the returned handle
    /// removes the tab; tabs are also removed automatically when the mod unloads.</summary>
    /// <param name="tab">The tab definition and its rows.</param>
    /// <returns>A handle whose disposal removes this tab registration.</returns>
    [ClientOnly, AnyThread, RequiresCapability(NativeTabsCapability)]
    [MethodImpl(MethodImplOptions.NoInlining)]
    public static IDisposable SetTab(EditorTab tab) => CharacterEditorRuntime.SetTab(tab, Assembly.GetCallingAssembly());

    /// <summary>Removes the calling mod's tab with the given <paramref name="tabId"/>, if present.</summary>
    [ClientOnly, AnyThread]
    [MethodImpl(MethodImplOptions.NoInlining)]
    public static void RemoveTab(string tabId) => CharacterEditorRuntime.RemoveTab(tabId, Assembly.GetCallingAssembly());

    /// <summary>Removes every native tab owned by the calling mod.</summary>
    [ClientOnly, AnyThread]
    [MethodImpl(MethodImplOptions.NoInlining)]
    public static void ClearTabs() => CharacterEditorRuntime.ClearTabs(Assembly.GetCallingAssembly());

    /// <summary>Sets a preferred order for all tabs (the game's and mods') in the character creator and/or barber.
    /// List up to 266 tabs in the relative order you want. Omitted tabs stay near their neighbours.
    /// Later calls win conflicts. Dispose the handle to remove this order. Unloading the mod removes all its orders. Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
    /// <param name="order">The tabs in their wanted relative order.</param>
    /// <param name="modes">Which editor screens this order applies to.</param>
    /// <returns>A handle for removing this order.</returns>
    [ClientOnly, AnyThread, RequiresCapability(NativeTabsCapability)]
    [MethodImpl(MethodImplOptions.NoInlining)]
    public static IDisposable SetTabOrder(IReadOnlyList<EditorTabRef> order, CharacterEditorShow modes = CharacterEditorShow.Both) =>
        CharacterEditorRuntime.SetTabOrder(order, modes, Assembly.GetCallingAssembly());

    /// <summary>Removes every tab order set by the calling mod with <see cref="SetTabOrder"/>.
    /// Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
    [ClientOnly, AnyThread]
    [MethodImpl(MethodImplOptions.NoInlining)]
    public static void ClearTabOrder() => CharacterEditorRuntime.ClearTabOrder(Assembly.GetCallingAssembly());

    /// <summary>The current tab order of the open editor (the game's tabs and registered mod tabs, with any tabs under
    /// More listed in their order at More's position), or empty when neither editor is open.
    /// Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
    [AnyThread]
    public static IReadOnlyList<EditorTabRef> TabOrder => CharacterEditorRuntime.GetTabOrder();

    /// <summary>Requests that the creator or barber hide built-in tabs. Asking for <see cref="EditorTabRef.Name"/>
    /// or a mod tab refuses the whole request without throwing. The barber should keep Body visible if it would
    /// otherwise have no tabs. The player's choices should stay intact. Dispose the result to release this request.
    /// Unloading a mod releases all its requests. Mod API 0.2.85. Since 0.2.0-dev.33.45.</summary>
    /// <param name="tabs">The game tabs to hide (any built-in tab except <see cref="EditorTabRef.Name"/>).</param>
    /// <param name="modes">Which editor screens these tabs are hidden in.</param>
    /// <returns>Check <see cref="EditorTabHideResult.Ok"/> for acceptance and <see cref="EditorTabHideResult.Reason"/>
    /// for a refusal. Read <see cref="HiddenTabs"/> for the tabs actually hidden in the open editor.</returns>
    [ClientOnly, AnyThread, RequiresCapability(NativeTabsCapability)]
    [MethodImpl(MethodImplOptions.NoInlining)]
    public static EditorTabHideResult HideTabs(IReadOnlyList<EditorTabRef> tabs, CharacterEditorShow modes = CharacterEditorShow.Both) =>
        CharacterEditorRuntime.HideTabs(tabs, modes, Assembly.GetCallingAssembly());

    /// <summary>Releases all the calling mod's <see cref="HideTabs"/> requests. Tabs should return on the next frame
    /// unless another mod still hides them. Mod API 0.2.85. Since 0.2.0-dev.33.45.</summary>
    [ClientOnly, AnyThread]
    [MethodImpl(MethodImplOptions.NoInlining)]
    public static void ClearHiddenTabs() => CharacterEditorRuntime.ClearHiddenTabs(Assembly.GetCallingAssembly());

    /// <summary>The game's built-in tabs currently hidden in the open editor, or empty when neither editor is open.
    /// Mod API 0.2.85. Since 0.2.0-dev.33.45.</summary>
    [AnyThread]
    public static IReadOnlyList<EditorTabRef> HiddenTabs => CharacterEditorRuntime.GetHiddenTabs();

    /// <summary>Shows a body shape on the figure in the game's character previews without staging it: the creator, the barber,
    /// the inventory and character pages. It is drawn with the next picture, over the draft's shape and the character's own;
    /// of several mods the one that set it last shows. It goes with null, <see cref="ClearPreview"/>, the creator or barber
    /// closing, leaving the inventory pages or the world, and the mod's unload. With no such screen open a new shape is
    /// ignored. To keep a shape, give the draft one with <see cref="SetDraft"/>.
    /// Not yet seen in a running game. Since 0.2.0-dev.33.42 (mod API 0.2.82).</summary>
    /// <param name="shape">The shape (<see cref="BodyShape.Normal"/>: the game's size), or null to take the mod's back.</param>
    /// <exception cref="KilnUnavailableException"><see cref="PreviewShapeAvailable"/> is false.</exception>
    /// <exception cref="InvalidOperationException">This is a dedicated server, or the caller is no mod.</exception>
    [ClientOnly, AnyThread, RequiresCapability(PreviewShapeCapability)]
    [MethodImpl(MethodImplOptions.NoInlining)]
    public static void SetPreviewShape(BodyShape? shape) => CharacterEditorShape.Set(shape, Assembly.GetCallingAssembly());

    /// <summary>The shape <see cref="SetPreviewShape"/> shows now, of whichever mod set it last; null: none. Since 0.2.0-dev.33.42 (mod API 0.2.82).</summary>
    [AnyThread]
    public static BodyShape? PreviewShape => CharacterEditorRuntime.EventPageGone ? null : CharacterEditorShape.Current;

    /// <summary>Previews a full <see cref="CharacterLook"/>, its <see cref="CharacterLook.Shape"/> too (since 0.2.0-dev.33.42), on the
    /// creator/barber 3D model without modifying the saved draft. Pass null to clear the calling mod's editor preview. Clears automatically when the editor closes.</summary>
    [ClientOnly, AnyThread, RequiresCapability(PreviewCapability)]
    [MethodImpl(MethodImplOptions.NoInlining)]
    public static void SetPreview(CharacterLook? look) => CharacterEditorRuntime.SetPreview(look, Assembly.GetCallingAssembly());

    /// <summary>Previews a body-slot override (<see cref="VisualSlot.Skin"/>, <see cref="VisualSlot.EyeBrows"/>,
    /// <see cref="VisualSlot.Eyes"/>, <see cref="VisualSlot.Hair"/>, <see cref="VisualSlot.Beard"/>, and since
    /// 0.2.0-dev.33.46 (mod API 0.2.86) a body part, <see cref="VisualSlot.BodyHead"/> to <see cref="VisualSlot.BodyFeet"/>) on the
    /// creator/barber 3D model without modifying the saved draft. Clears automatically when the editor closes.</summary>
    /// <remarks>A body part lies over the draft's, over that of a look shown with <see cref="SetPreview(CharacterLook)"/> and over
    /// what the character wears; the draft's <see cref="CharacterLook.Shape"/> goes on shaping the figure. Of several mods the one
    /// that called last shows. It takes an item or <see cref="VisualOverride.Hide"/>, and <see cref="VisualOverride.Clear"/> takes
    /// it back. <see cref="VisualOverrideFlags.ApplyWhenEmpty"/> and <see cref="VisualOverride.Priority"/> change nothing here: the
    /// part also shows where the body has none. Not yet seen in a running game.</remarks>
    /// <exception cref="ArgumentException">Another slot, or a body part with colours, a dye or a flag of worn gear.</exception>
    /// <exception cref="KilnUnavailableException"><see cref="PreviewAvailable"/> is false, or for a body part
    /// <see cref="PreviewPartsAvailable"/>.</exception>
    [ClientOnly, AnyThread, RequiresCapability(PreviewCapability)]
    [MethodImpl(MethodImplOptions.NoInlining)]
    public static void SetPreview(VisualOverride entry) => CharacterEditorRuntime.SetPreview(entry, Assembly.GetCallingAssembly());

    /// <summary>True when a finished draft keeps everything <see cref="SetDraft"/> gave it, also what the game has no place for:
    /// the shape, custom parts, a mod's preset, styles and colours. So in the creator, in a world this game hosts, and on a
    /// joined server that has Kiln 0.2.0-dev.33.42 or newer; there the server decides, as about any look. False on a joined
    /// server without Kiln or with an older one, which keeps only the game's own fields. Any time: with no world it is about the creator. Since 0.2.0-dev.33.42 (mod API 0.2.82).</summary>
    [AnyThread]
    public static bool KeepsWholeDraft => CharacterEditorRuntime.KeepsWholeDraft();

    /// <summary>Clears every 3D draft preview override owned by the calling mod, its <see cref="SetPreviewShape"/> too.</summary>
    [ClientOnly, AnyThread]
    [MethodImpl(MethodImplOptions.NoInlining)]
    public static void ClearPreview() => CharacterEditorRuntime.ClearPreview(Assembly.GetCallingAssembly());

    /// <summary>Updates the open editor's live draft look. Vanilla fields are written directly into the game's live
    /// customization draft so vanilla clients and saves remain valid; non-vanilla fields (such as mod hairstyles or beards)
    /// are staged in Kiln's look overlay and written to the character's carried sidecar on Creator finish, or become one
    /// <see cref="LookChangeSource.Barber"/> change together with the player's own picks when the barber is applied: in a world
    /// this game hosts, and since 0.2.0-dev.33.42 on a joined server that has that Kiln or a newer one. On any other joined
    /// server only the vanilla fields apply (<see cref="KeepsWholeDraft"/>). The preview's figure takes the draft's <see cref="CharacterLook.Shape"/> at once
    /// (since 0.2.0-dev.33.42).</summary>
    /// <remarks>At the barber a draft changes the shape only when the mod set one on the look, also the game's
    /// (<see cref="BodyShape.Normal"/>).</remarks>
    /// <exception cref="InvalidOperationException">No creator or barber is open outside a lifecycle handler, or this is a dedicated server.</exception>
    [ClientOnly, AnyThread, RequiresCapability(Capability)]
    public static void SetDraft(CharacterLook look) => CharacterEditorRuntime.SetDraft(look);
}
