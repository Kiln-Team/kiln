# Character editor: native tabs, 3D draft preview and lifecycle hooks

Since 0.2.0-dev.33.18, `Kiln.Visuals` (`<KilnServices>Visuals</KilnServices>`) lets client mods hook into the game's
main-menu character creator and in-game barber: watch when they open and finish, preview looks or body-slot overrides on
the 3D model before committing, update the live draft, and add native tabs and controls inside the game's own
customization screen. Since 1.0 a mod can also [open the barber screen](#opening-the-barber-screen) for a player, with no
barber near.

| Part | Where | What |
|---|---|---|
| `CharacterEditor` | `managed/services/Kiln.Visuals/Editor/CharacterEditor.cs` | Capabilities (`Available`, `NativeTabsAvailable`, `PreviewAvailable`), live state (`IsOpen`, `CurrentMode`, `CurrentCharacter`, `CurrentName`, `CurrentLook`), `SetTab` / `RemoveTab` / `ClearTabs`, `SetPreview` / `ClearPreview`, `SetDraft`; since 0.2.0-dev.33.42 `SetPreviewShape`, `PreviewShape`, `PreviewShapeAvailable`, `KeepsWholeDraft`, `PresetTiles`, `PresetTilesAvailable`; since 0.2.0-dev.33.43 `SetTabOrder` / `ClearTabOrder` / `TabOrder`; since 1.0 `Open`, `CanOpen`, `OpenUnavailableReason`, `CanOpenFor`, `CurrentOpener`; since 0.2.0-dev.33.45 `HideTabs` / `ClearHiddenTabs` / `HiddenTabs` |
| Opening the barber screen | `Editor/CharacterEditorOpen.cs`, `CharacterEditorOpenNet.cs` | `CharacterEditorOpenResult`, `CharacterEditorOpenRefusal`; the optional channel `kiln:character_editor` v1 |
| Whole drafts on a joined server | `Editor/CharacterEditorDraftNet.cs` | `KeepsWholeDraft`; the same channel ([below](#a-draft-on-a-server-the-player-joined)) |
| Mods' presets as tiles | `Editor/CharacterEditorPresets.cs`, `native/services/characters/preset_tiles.h` | `inCreator` of a `characterPresets` block ([below](#mods-presets-in-the-games-own-list-since-020-dev3342)); on a joined server the same channel says which it has |
| Tabs & controls | `Editor/CharacterEditorTypes.cs` | `EditorTab`, `EditorTabRef`, `EditorTabPlace`, `EditorTabHideResult`, `EditorImage`, `EditorLabelRow`, `EditorSwatchesRow`, `EditorTilesRow`, `EditorSliderRow`, `EditorToggleRow`, `EditorChoiceRow`, `EditorButtonRow`, `EditorSwatch`, `EditorTile`, `CharacterEditorShow`, `CharacterEditorCamera`, `CharacterEditorTabIcon` |
| Events | same file | `CharacterEditorOpenedEvent`, `CharacterEditorDraftResetEvent`, `CharacterEditorFinishedEvent`, `CharacterEditorTabChangedEvent`, `CharacterEditorMode` |
| Native service | `native/core/abi/services/kiln_character_editor.h` | `kiln.character_editor` v2 (hosted in `kiln-characters.dll`, client only); v2 (0.2.0-dev.33.42) reserves `open` and `cancel_open` (live in 1.0) and adds `set_presets`, `mark_preset`, `draft_preset` and `supply_png`; 0.2.0-dev.33.43 adds `set_tab_order`, `remove_tab_order` and `get_tab_order`; 0.2.0-dev.33.45 adds `get_slots`, `set_hidden_tabs`, `remove_hidden_tabs` and `get_hidden_tabs` |
| Server looks | [appearance.md](appearance.md) | `Appearance`, `CharacterLook`, `CharacterCatalog`, `CharacterLookChangingEvent` / `CharacterLookChangedEvent` |
| Sample | [mods/samples/CharacterLooks](../../../mods/samples/CharacterLooks/) | Adds a native "Looks" tab with colour swatches, preset tiles, tint strength slider, proportions toggle and preview reset |

## Capabilities and side

`CharacterEditor` is **client-only**, except `Open(player)` and `CanOpenFor(player)`, which belong to the server. On a dedicated server, `Available`, `NativeTabsAvailable`, `PreviewAvailable` and
`IsOpen` return `false`, and mutating calls throw `InvalidOperationException`.

| Capability | Property | What it gates |
|---|---|---|
| `ui.character_editor` | `CharacterEditor.Available` | Creator and barber lifecycle events, including the barber's Reset, and `SetDraft` |
| `ui.character_editor.native` | `CharacterEditor.NativeTabsAvailable` | Adding, ordering and hiding tabs and drawing controls in the creator and barber |
| `ui.character_editor.preview` | `CharacterEditor.PreviewAvailable` | 3D draft preview overrides on the creator and barber model |
| `ui.character_editor.open` (1.0) | `CharacterEditor.CanOpen` | Opening the barber screen from a mod |
| `ui.character_editor.presets` (since 0.2.0-dev.33.42) | `CharacterEditor.PresetTilesAvailable` | Mods' presets as tiles on the Body tab in the creator and barber |
| `visuals.body_preview` (since 0.2.0-dev.33.42) | `CharacterEditor.PreviewShapeAvailable` | A body shape on the figure in the game's previews |
| `visuals.preview_parts` (since 0.2.0-dev.33.42) | `CharacterEditor.PreviewPartsAvailable` | Mods' body parts and hidden regions on that figure |

## Lifecycle events

Use `Events` or `[Subscribe]` on the client. Subscribe to `CharacterEditorTabChangedEvent` to follow the selected tab.

Kiln delivers these events in order on the tick thread. A UI frame can run before the next tick, so a slider
callback may already have changed the draft. Use the event's `Look` for the snapshot at open, reset or finish.
Use `CharacterEditor.CurrentLook` to edit the live draft. Inside a handler, if that page has already closed or
been replaced, `IsOpen` is false, `CurrentLook` is null and Kiln ignores draft and preview edits. Tab registrations
belong to the mod and can outlive the page.

```csharp
[Subscribe]
void OnEditorOpened(CharacterEditorOpenedEvent e)
{
    Log.Info($"{e.Mode} opened for {e.Character}: {e.Look.DisplayName}");
}

[Subscribe]
void OnDraftReset(CharacterEditorDraftResetEvent e)
{
    CharacterEditor.ClearPreview();
    Log.Info($"Restored {e.Look.DisplayName}");
}

[Subscribe]
void OnEditorFinished(CharacterEditorFinishedEvent e)
{
    Log.Info($"{e.Mode} {(e.Applied ? "finished" : "cancelled")}: {e.Look.DisplayName}");
}
```

- **Character Creator**: `Opened` fires when the creator opens with the new character's `CharacterKey` (its GUID),
  initial name and look. `Finished` fires with `Applied == true` when the player finishes creating the character, or
  `Applied == false` when cancelled.
- **Barber**: `Opened` fires when the in-game barber page opens. `Finished` fires with `Applied == true` when the
  player applies changes, or `Applied == false` when they cancel or close the menu. These client UI lifecycle events
  never duplicate the server-side `CharacterLookChangingEvent` / `CharacterLookChangedEvent` ([appearance.md](appearance.md#events)).

- **Who opened it** (1.0) — `OpenedBy` on `Opened`, `TabChanged` and `Finished` names the mod that opened the barber screen, even when
  that mod runs on the server. It is null when the player went to the barber. `CharacterEditor.CurrentOpener` says the same
  while the screen is open.

### When the player presses Reset

Since 0.2.0-dev.33.43 (mod API 0.2.83), `CharacterEditorDraftResetEvent` fires once when the player uses **Reset**
at the open barber. Kiln has already removed the staged changes and refreshed the figure. `Mode` is
`CharacterEditorMode.Barber`. `Look` is a snapshot of the restored draft, including the character's last known size
as in `CurrentLook`. It stays the same if another handler edits the draft. `DisplayName` describes the reset.

Restore your tab's switches and sliders to the values you kept when the barber opened. Call `SetTab` with the same
ID to show those values. Your mod still owns its temporary preview. You can call `ClearPreview`, `SetPreview` or
`SetDraft` directly in the handler.

The event never fires on opening, a tab or preset change, `SetDraft`, `ClearPreview`, Apply or Cancel.
On the supported builds the creator has no built-in Reset or Random button. Returning to the Body tab keeps the
draft. Leaving the creator with Back raises `CharacterEditorFinishedEvent` with `Applied == false`. A Random button
that a mod implements with `SetDraft` counts as an edit.

## Opening the barber screen

Since 1.0. A server's mod opens the game's barber screen on a player's game with `CharacterEditor.Open(player)`. This example
gives nearby castle mirrors a prompt that does it (`<KilnServices>Visuals;Gameplay;Spawn;Chat</KilnServices>`):

```csharp
[Command("mirrors", Description = "makes the mirrors around you work as a barber")]
void Mirrors(CommandContext c)
{
    if (!Capabilities.Is("spawn.entities") || !World.TryGetPosition(c.Source.Player, out var here)) return;
    foreach (var mirror in Spawn.FindByName("Furniture_Castle_Mirror", here, radius: 30))
        Offers.TryAdd(mirror, "Change your looks", 0, a => _ = OpenFor(a.Player), out _);
}

async Task OpenFor(EntityId player)
{
    var result = await CharacterEditor.Open(player);
    if (!result.Opened) Log.Info($"{player}: {result.Reason}");
}
```

`Spawn.Templates` lists the names. This matches large, small and broken castle mirrors. Add [offers](../modding/offers.md) again in each world.

A client's mod opens it for the player at that game, for example from a key or a button of its own:

```csharp
var mine = await CharacterEditor.Open();
if (!mine.Opened) Log.Info(mine.Reason ?? "");
```

**It is the game's own screen.** Kiln makes the call the barber's dialogue makes. Styles, unlocks, mod hairstyles with
`Unlock`, controller buttons and every way out are those at the barber. Back leads to the game. Closing without Apply sends
no change. The screen draws the character in its own preview. Its lighting in a dark cellar still needs a live check.
The server checks a choice as it always does, without requiring a barber nearby.

**The answer** is a `CharacterEditorOpenResult`. Check `Opened` or read the `Refusal` and its `Reason`. A remote client reports
its own result. It can misreport success or give a false reason. Never use that reply to authorize a reward or a change.

| `Refusal` | When |
|---|---|
| `NotInWorld` | the main menu, loading, or the world ended meanwhile |
| `HudHidden` | the player has hidden the HUD |
| `AnotherScreen` | another screen stayed open (inventory, map, dialogue, chat, the barber screen itself) |
| `NotSeen` | the game could not queue the command or did not draw the screen in time |
| `Busy` | another request is waiting or the game's event queue has no room for another answer |
| `Unavailable` | a game build Kiln hasn't checked, or its hook was refused or failed |
| `Dead` | Kiln saw that the player was dead when it checked the request |
| `NoKiln` | that player's game has no Kiln, one older than 1.0, or is still joining; nothing is sent to it |
| `NoAnswer` | the player left, the server is stopping, or ten seconds went by without an answer |
| `ModUnloaded` | the mod that asked has unloaded |

Things to know:

- Kiln never closes a screen the player has open. Kiln waits for the plain HUD, then for the barber page.
  Each wait times out only after at least 30 UI frames and one second.
- Kiln allows requests in combat, on a mount and in the air. Check `player.IsInCombat` first to restrict combat use.
  The screen still needs a live check in all three situations.
- Call `CanOpenFor(player)` and `Open(player)` on the server tick thread. A hosting player's own game is asked in process.
  On the client, `CanOpen`, `OpenUnavailableReason` and `Open()` work on any thread.
- A 1.0 server sends nothing to a 33.x client and gets `NoKiln`. On a 33.x server a 1.0 client can still call `Open()`
  locally. The server checks any applied choice as at the barber.
- A local cancellation takes back a pending request. Once the game has been asked, the task still gets its answer.
  Unloading the mod cancels its pending task and withdraws any request the local game has yet to receive.
- Once the server sends a remote request, cancellation or unloading ends only the wait. The screen can still open, even
  after `NoAnswer`. An open screen stays the player's to close and keeps its `OpenedBy` name. Kiln holds no camera or lock.
- **The full creator** (name, saving a new character) can't be opened in a world. The game runs it only from the main menu, and
  its end writes a new character into a save slot. The barber screen has the same tabs for body, skin, hair, beard, eyes, brows
  and voice.
- The extra hook is installed on demand. Before then the editor's frame callback only checks for a waiting request.

## Adding native tabs and controls

Add a tab with `CharacterEditor.SetTab`. To open on your tab, give it `Place = EditorTabPlace.First`
([ordering tabs](#ordering-tabs-since-020-dev3343)). Up to six mod tabs have individual buttons. With more than
six, the first five have buttons and the rest share **More**. Kiln uses the
game's UI to draw labels, swatches, pictures, text tabs, sliders, switches, choices and buttons. A mod can supply
its own RGBA8 images. Here is a tab with custom controls.

```csharp
if (CharacterEditor.NativeTabsAvailable)
{
    var icon = EditorImage.FromSolid(24, 24, Color.Orange);
    var handle = CharacterEditor.SetTab(new EditorTab(
        Id: "my-mod.looks",
        Title: "Looks",
        Modes: CharacterEditorShow.Both,
        Order: 10,
        Icon: CharacterEditorTabIcon.HairColor,
        IconImage: icon,
        Camera: CharacterEditorCamera.Head,
        Rows:
        [
            new EditorLabelRow("hdr", "Custom Colours"),
            new EditorSwatchesRow("tints", "Skin Tint",
                [new EditorSwatch(Color.Cyan, "Frost"), new EditorSwatch(Color.Orange, "Ember")],
                SelectedIndex: 0,
                OnSelect: idx => Log.Info($"picked swatch {idx}")),
            new EditorToggleRow("prop", "New Proportions", true,
                OnToggle: on => Log.Info($"proportions: {on}")),
            new EditorButtonRow("clear", "Reset Preview",
                OnClick: () => CharacterEditor.ClearPreview()),
        ]));
}
```

- Calling `SetTab` again with the same `Id` updates the tab in place (e.g. to update `SelectedIndex`, `Value` or
  `Checked` after a callback).
- Disposing the returned `IDisposable` handle, calling `RemoveTab` / `ClearTabs`, or unloading the mod automatically
  removes the mod's tabs and releases its uploaded `EditorImage` assets.
- `EditorTab.Camera` frames the 3D preview (`FullBody`, `Head`, or `Eyes`) while that tab is selected.
- A switch fills the width of the tab. Click anywhere on the row to toggle it. Its value uses the game's words
  for On and Off in the player's language, with English as a fallback. The row is 84 UI units high, or 56 with
  `new EditorToggleRow("prop", "Proportions", true) { Small = true }` (native `KILN_CHAR_EDITOR_ROW_SMALL`).
  Buttons use the same heights and `Small` option. Their text is centered, and `EditorButtonRow.Color` still
  sets the background. The vertical gap between rows is 10 units.
- Since 0.2.0-dev.33.43 (mod API 0.2.83), `EditorChoiceRow` shows one value in the same 84- or 56-unit panel.
  For example, `new EditorChoiceRow("build", "Build", ["Light", "Medium", "Heavy"], selected, OnSelect: Pick)`.
  Supply nonempty labels and an in-range zero-based index. A click calls `Pick` once with the next index, wrapping
  from the last to zero. The displayed choice updates immediately. Save that index for your next `SetTab` call. A single value is read-only.
  Native callers use `KILN_CHAR_EDITOR_ROW_CHOICE`, `items[].label`, `selected_index` and the returned `item_index`.
- `EditorSliderRow` also uses 84 units, or 56 with `Small = true`. Click the line or drag the diamond. When pointer
  coordinates are unavailable, 21 positions along the line still accept clicks. A positive `Step` snaps the result.
  With `Step = 0`, dragging is continuous and the minus and plus buttons move by a tenth of the range.
- To show text tabs like the game's Local and Steam selectors, set `TextTabs = true` on an `EditorTilesRow`
  (native `KILN_CHAR_EDITOR_ROW_TEXT_TABS`, mod API 0.2.83). Use short nonempty labels, for example
  `new EditorTilesRow("group", "", [new EditorTile("Face"), new EditorTile("Body")], 0, OnSelect: Pick) { TextTabs = true }`.
  This draws one 40-unit line in the capitalization you supply. The selected word is white and bold. The tabs
  divide the available width evenly and ignore images, colours, `Columns` and `TileAspect`.
- The tab icons share the space of the game's original row. Long titles and labels clip inside the page.
  On a game version without the layout hooks, all mod tabs share one "More" button.
- The game draws the tab title once. A nonempty label above swatches, tiles or text tabs uses the game's regular
  font in light grey. Leave the label empty to start immediately with the grid.
- Grid sizes: `EditorSwatchesRow.Columns` is clamped to 1..16 (default 8), `EditorTilesRow.Columns` to 1..10 (default 4)
  and `EditorTilesRow.TileAspect` (tile height, 1 = 72 UI units) to 0.4..6 (up to 2.5 before 0.2.0-dev.33.43). Swatches
  are 36 units high. Pictures are 28.8 to 432 units high. Both grids have 8-unit gaps in both directions, so a cell's
  width is (available grid width − 8 × (columns − 1)) / columns. Selection keeps the picture the same size. Columns
  in swatch and tile grids stay equal width even on partial rows or with long tile captions. Long captions
  clip inside the tile, including fallback names on mod preset tiles in the Body type list.
- On a controller, use the shoulders to change tabs, the D-pad or left stick to move between controls and down
  to Next, A to select, left and right to adjust a choice or slider, and B to go back.
- Tall tabs scroll above the bottom controls. In the creator, allow about 780 units at 1080p or 1440p at UI scale
  1.0. The barber uses its own panel size. Larger UI scales leave less space before scrolling begins.
- If the game version lacks a drawing function or texture, Kiln uses a plain control or border for that part. The
  pictures, captions and clicks work independently of the decorative frame.
- `EditorTile.Image`, `EditorTab.IconImage` and preset tile pictures upload RGBA8 pixels through the native UI image
  pool at the main menu and at the barber. Deferred and evicted pictures retry with bounded backoff, and
  refused images log once in plain words. When a tile draws both a picture and a caption, the caption sits on a dark
  semi-transparent strip up to 30 units high along the lower edge. While an image is uploading or absent, the tile falls back to
  `EditorTile.Color` (or `EditorTab.Icon` / the base preset's picture) with any tile caption centered and no strip.

### Ordering tabs (since 0.2.0-dev.33.43)

To put **Race** first, set `Place` when you register it. To move the game's tabs too, call
`CharacterEditor.SetTabOrder`. Both need mod API 0.2.83 or later and
`"kiln": ">=0.2.0-dev.33.43"`. Register before the editor opens to choose the starting tab.

```csharp
if (CharacterEditor.NativeTabsAvailable)
{
    var race = CharacterEditor.SetTab(new EditorTab("race", "Race",
        [new EditorTilesRow("pick", "", [new EditorTile("Human"), new EditorTile("Elf")], 0)],
        CharacterEditorShow.Creation)
    {
        Place = EditorTabPlace.First,
    });

    // Optional. Put Voice just after Body. Replace my-race-mod with your manifest id.
    var order = CharacterEditor.SetTabOrder(
        [EditorTabRef.Mod("my-race-mod", "race"), EditorTabRef.Body, EditorTabRef.Voice,
         EditorTabRef.Skin, EditorTabRef.Hair, EditorTabRef.HairColor, EditorTabRef.Beard,
         EditorTabRef.BeardColor, EditorTabRef.Eyes, EditorTabRef.EyeBrows, EditorTabRef.Name],
        CharacterEditorShow.Creation);
}
```

- Use `EditorTabPlace.First`, `Last`, `Before(EditorTabRef.Name)` or
  `After(EditorTabRef.Mod("my-race-mod", "race"))`. Mod ids ignore ASCII case. Tab ids are case-sensitive.
- `SetTabOrder` accepts a full or partial list. For example, `[EditorTabRef.Hair, EditorTabRef.Skin]`
  puts Hair before Skin and keeps other tabs near their neighbours. To hide a tab, call
  [`HideTabs`](#hiding-the-games-tabs-since-020-dev3345).
  Choose `CharacterEditorShow.Creation`, `Barber` or the default, `Both`. The barber ignores Name.
- Kiln starts with the game's tabs, then mod tabs by `Order`, mod id and numeric tab key. It applies
  `Place` first, then the lists. **Later calls win conflicts.** The same calls in the same order give the
  same result. If two mods submit conflicting lists in a different order on another PC, the winner can change.
  Kiln logs a missing tab, duplicate or cycle once and skips the conflicting instruction.
- Dispose the order handle to undo one list. `CharacterEditor.ClearTabOrder()` removes all your lists.
  Neither removes your tabs. Unloading your mod removes its tabs and lists.
- Read `CharacterEditor.TabOrder` while the editor is open. It is empty when closed. **More** stands where
  its first tab would be. The getter lists all its tabs together there, in the order shown inside More.
  Changes during a draw take effect on the next frame and keep the selected tab if it still exists.
- **Next** follows the buttons. In the creator, **Name** always has the finish action, even in first place.
  Use the mouse, Q/E or shoulders to visit tabs after Name. Next on the last non-Name button returns to Name
  if Name is earlier. At the barber, Next wraps to the first button. Reset keeps the selected tab.
- If the bar hooks needed for ordering are unavailable, mod tabs stay at the end. Without sizing or
  heading support they share one More button.
- Kiln accepts up to 256 registered mod tabs and 256 active lists across both editors. A list can name up to
  266 tabs. Native `mod_id` and `tab_name` accept up to 64 UTF-8 bytes each. Kiln rejects longer native inputs.
  Managed tab ids can be longer. Kiln matches the whole id and reads it back from the registration.

### Hiding the game's tabs (since 0.2.0-dev.33.45)

[Tested outside the game only]

To replace one of the game's built-in tabs (such as **Body** or **Hair**) with your own tab, hide the built-in tab
with `CharacterEditor.HideTabs`. It uses `ui.character_editor.native` (`NativeTabsAvailable`). Put
`"kiln": ">=1.0.2-beta.1"` under [`dependencies`](../modding/manifest.md#requiring-a-particular-kiln-dev-release):
the first 1.0 betas have the same mod API version (1.0.0) but cannot hide tabs.

```csharp
if (CharacterEditor.NativeTabsAvailable)
{
    var face = CharacterEditor.SetTab(new EditorTab("face", "Face",
        [new EditorTilesRow("pick", "", [new EditorTile("Human"), new EditorTile("Elf")], 0)],
        CharacterEditorShow.Both)
    {
        Place = EditorTabPlace.Before(EditorTabRef.Body),
    });

    var hide = CharacterEditor.HideTabs([EditorTabRef.Body], CharacterEditorShow.Both);
    if (!hide.Ok) Log.Warn(hide.Reason ?? hide.DisplayName);
}
```

- **Name can never be hidden.** Players need it to finish creating a character. Including `EditorTabRef.Name` or
  a mod tab in any list refuses the whole request without throwing. No tabs change.
- Check `EditorTabHideResult.Ok` even when `NativeTabsAvailable` is true. An older native DLL, missing tab ordering
  support or the limit of 256 active requests across both editors can prevent hiding. Read `Reason` for the cause.
- Choose `CharacterEditorShow.Creation`, `Barber` or the default, `Both`. Dispose the result to undo one request.
  `CharacterEditor.ClearHiddenTabs()` or unloading your mod releases all your requests. Tabs should return on the
  next frame unless another mod still hides them.
- `hide.Tabs` lists the tabs Kiln agreed to hide. `CharacterEditor.HiddenTabs` lists those actually hidden in the
  open editor and is empty when closed. If the barber would have no tabs left, **Body** should stay visible.
- Kiln applies `Place` and `SetTabOrder` before hiding tabs. You can still use `Before` or `After` with a hidden
  tab as the reference. The editor should open on the first visible tab and return there if the open tab is hidden.
- Hidden tabs should disappear from the bar and `CharacterEditor.TabOrder`. Mouse clicks, Q/E, controller shoulders
  and **Next** should skip them. Choices the player already made on those tabs should stay in the draft.
- Hiding tabs affects this client only. Barber rules should also apply when a mod opens the screen with
  [`CharacterEditor.Open`](#opening-the-barber-screen), including when the request comes from the server.
- Native callers use `set_hidden_tabs`, `remove_hidden_tabs` and `get_hidden_tabs`. Check for a 192-byte or larger
  service table. If the bar only supports the default order, a hide request returns `KILN_ERR_UNAVAILABLE`.
- When no mod hides anything, the tab bar should work as before.

## 3D draft preview and live draft edits

Use `CharacterEditor.SetPreview` to show a look or body-slot override on the 3D preview model without mutating the
saved draft, and `CharacterEditor.SetDraft` to commit an edit into the open screen's live draft:

```csharp
if (CharacterEditor.PreviewAvailable)
{
    CharacterEditor.SetPreview(VisualOverride.Recolor(VisualSlot.Skin, VisualColors.All(Color.Cyan)));
}

if (CharacterEditor.Available && CharacterEditor.CurrentLook is { } cur)
{
    var hair = CharacterCatalog.HairColors[0].Id;
    CharacterEditor.SetDraft(cur with { HairColor = hair, BeardColor = hair });
}
```

- **Preview layering**: body-slot `Visuals.SetLocalPreview` overrides (`Skin`, `EyeBrows`, `Eyes`, `Hair`, `Beard`)
  also render on the creator and barber 3D preview model (layer 0). `CharacterEditor.SetPreview` (layer 1) wins over
  `Visuals.SetLocalPreview`.
- **Body parts, slot by slot** (`BodyHead` to `BodyFeet`, since 0.2.0-dev.33.46): the figure wears the first of these there is.
  1. `SetPreview(VisualOverride)`, of the mod that called last
  2. the part a look shown with `SetPreview(look)` has in that slot
  3. in the creator, `Visuals.SetLocalPreview` (only while no mod shows a whole look)
  4. the draft's part
  5. at the barber, what the character wears in the world, with `Visuals.Set` and `Visuals.SetLocalPreview`

  See [An add-on's body parts beside another mod's sliders](#an-add-ons-body-parts-beside-another-mods-sliders-since-020-dev3346).
- **Creator layer 0 starts empty**: the creator's model never shows previews set before it opened, and layer-0
  previews set while it is open end when it closes, so a new character never picks up an in-world preview. The barber's
  model shows the in-world `Visuals.SetLocalPreview` entries of the current world (not ones from an earlier world).
- **Automatic cleanup**: every `CharacterEditor.SetPreview` and `SetPreviewShape` entry clears automatically as soon as the creator or barber
  closes (applied or cancelled), while in-world `Visuals.SetLocalPreview` entries remain untouched.
- **Vanilla compatibility on `SetDraft`**: `SetDraft` runs the same split as `Appearance.Set` ([appearance.md](appearance.md#changing-a-look)).
  Vanilla fields write directly into the game's live customization draft (the 44-byte `CharacterSetup`) so saves and
  non-Kiln clients stay valid. Outside a [lifecycle handler](#lifecycle-events), `SetDraft` throws
  `InvalidOperationException` when no creator or barber is open.
  Every non-vanilla field is staged in Kiln's look overlay. A mod's hairstyle, beard, skin, eyebrow or eye colour is
  previewed live on the 3D model (a mod's hair or beard colour shows as the game colour it is based on):
  - When a **new character** finishes in the Character Creator, Kiln persists the overlay to that character's client
    sidecar (`kiln/data/characters/<id>.json`, owner `kiln-looks`, key `look`) so it travels with the character into any
    Kiln world.
  - When the **barber** applies on a hosted world, Kiln lays the staged overlay over the character's look on the server
    tick and writes it as `Appearance.Set` does, with Source `Barber` (a handler that refuses barber changes refuses it
    too). Only the fields the draft sets change: the character's mod hairstyle, colours, custom body parts and size
    that the draft doesn't name stay. Drafting a mod preset, even the same one again, replaces the stored looks and
    body parts and keeps the size. A later vanilla pick that changes a field in the draft bytes wins for that
    field. On the host, Kiln checks the local player, connection, character key and world before applying a queued draft.
    A hairstyle or beard tile the player picks requires its unlock in every draft, also when the mod copies
    it from `CurrentLook`. If the unlock refuses it, the character keeps the style it had and the rest of the
    draft still applies. A mod grants a style by setting it in its draft (`look with { Hair = style }`).
    A handler decides every staged draft once, as one `Barber` change when the editor finishes: a preset,
    parts, a mod's colour or style, or a copied tile, even if the game sends the preset before the
    styles and colours. Until the editor finishes, `Appearance.Of` keeps the previous look for a matching
    update and `Appearance.GameLook` exposes the game component. With nothing staged, the game's own
    update is the player's pick, as without `SetDraft`.
    If the character's saved data can't be read right now, the draft waits for the next successful read for that player.
    A newer applied choice takes its place. If the game applies a preset after the host decides the draft,
    matching changes keep the approved parts, even after a failed write, or restore the prior look on
    cancellation. A different change or the next barber opening ends this matching.
    A server the player only joined takes the whole draft too, since 0.2.0-dev.33.42
    ([below](#a-draft-on-a-server-the-player-joined)). The figure wears the draft's parts, also those of a
    preset ([since 0.2.0-dev.33.42](#body-parts-in-the-preview-since-020-dev3342)).

### Body shape in the preview (since 0.2.0-dev.33.42)

[Tests only; not yet seen in the game]

The figure takes the staged draft's [`CharacterLook.Shape`](appearance.md#body-shape) at once: height, width and proportions, and
since 0.2.0-dev.33.46 the [bones of mods' sets](appearance.md#bones-of-mods-sets-since-020-dev3346) (`BodyShape.OwnBones`).
So a slider needs no more than `SetDraft`:

```csharp
void SetLegs(float length)
{
    if (!CharacterEditor.Available || CharacterEditor.CurrentLook is not { } look) return;
    var parts = look.Shape.Proportions ?? new BodyProportions();
    CharacterEditor.SetDraft(look with { Shape = look.Shape with { Proportions = parts with { Legs = new(length, 1f) } } });
}
```

- **Ears, horns, a tail:** sliders for bones of your own work the same way. The whole example, tab and all, is
  [An ear slider and a horn slider](../modding/player-body.md#an-ear-slider-and-a-horn-slider-since-020-dev3346). Copy
  `look.Shape.OwnBones` and change your bones in the copy, so that another mod's stay.
- **Which call does what:** `SetDraft` stages a shape and shows it. `SetPreviewShape(shape)` only shows one, on the inventory and
  character pages too, and stages nothing. `SetPreview(look)` shows a whole look with the shape that look was given.
- **Who wins:** `SetPreviewShape`, then `SetPreview`, then the draft, then the character's own shape. Of two mods, the one that
  called last.
- **Where a slider starts.** At the barber, `CurrentLook.Shape` shows the last known size or the game's size until it arrives.
  Copying the look keeps the size. Setting `Shape = BodyShape.Normal` resets it, even while the client is still waiting.
- **When it goes.** Finishing or cancelling clears the preview. Leaving the inventory pages or the world clears it too.
  A call to `SetPreviewShape` after the screen closes does nothing. Pass null to remove your own preview.
  Unloading a mod clears its preview and keeps the player's draft. Switching body type keeps the shape.
- **The inventory, character and tinting pages, the main menu's character list, and `Ui.CreateCharacterPreview`** show the
  character's shape, also when a server's mod set it (tinting, the character list and `Ui.CreateCharacterPreview` since
  0.2.0-dev.33.45). The journal's NPC directory and `Ui.CreateEntityPreview` stay at the game's size.
- **The game's camera** doesn't move back for a tall figure, so very tall or wide figures can reach the edge of the card in
  the character list or the preview frame.
- Kiln accepts every positive finite factor. The preview tests cover ordinary sizes around 0.5 to 2 times the game's.
  Beyond that, the figure can leave the picture or its joints can look wrong. Kiln logs a warning. The bone renderer
  skips factors above 1,000 and the preview uses the game's height above 1,000. These drawing limits leave the saved size intact.

### Body parts in the preview (since 0.2.0-dev.33.42)

[Tests only; not yet seen in the game]

The figure wears the parts of the staged draft: the body's slots, [parts in places](../modding/cosmetics.md) and hidden
regions. A slider that swaps a part needs only `SetDraft`. To show one without staging it, preview a look:

```csharp
void Hover(LookItemRef? chest)
{
    if (!CharacterEditor.PreviewAvailable || CharacterEditor.CurrentLook is not { } look) return;
    if (!CharacterEditor.PreviewPartsAvailable) return;  // the figure keeps the game's body here
    if (chest is { } part) CharacterEditor.SetPreview(look.WithPart(BodyPartSlot.Chest, part));
    else CharacterEditor.ClearPreview();
}
```

- The figure shows `SetPreview(look)` or the draft over what the character wears now. A part shown
  [slot by slot](#an-add-ons-body-parts-beside-another-mods-sliders-since-020-dev3346) lies over both. A staged
  preset or another body picked in the game's list replaces the character's own parts. After Apply, the inventory shows the
  accepted look.
- At the barber, `CurrentLook` can omit parts the character already wears. Use `WithPart` or `WithPlace` on that draft
  to change just one slot or place. If you keep the opening body and stage no preset, the figure keeps the other worn parts.
- **With nothing staged** the barber shows the parts the character has. The inventory, character and tinting pages, the
  main menu's character list, and `Ui.CreateCharacterPreview` show them too (tinting, the character list and
  `Ui.CreateCharacterPreview` since 0.2.0-dev.33.45).
- **Same rules as in the world:** a worn helmet or chestpiece hides what it hides there, and sizes, fits, materials and skin
  colours apply. Until a model is loaded, the game's own part shows. A model made for
  another skeleton is turned away as in the world.
- Reloading a mod clears its temporary preview and keeps the player's draft. Closing the screen ends the preview.
- **It is a picture on this player's screen.** Nothing is sent, and Kiln has no rule about what may be shown. The server
  decides on Apply, as before.
- **Bones of your own:** parts on a [bone set](../modding/character-bones.md#bone-sets) with [`strands`](../modding/strands.md)
  should show and move here (since 0.2.0-dev.33.43), and so should those on a set with
  [`followProportions`, `adjustable` or `springs`](../modding/springs.md) (since 0.2.0-dev.33.46): they follow the body, take the
  shape and spring.
- **Not covered:** parts on a bone set with none of these four fields, whose bones only `swing`, clips or code move; clips
  and `CharacterBones.Set` turns on any set; the journal's NPC directory figure, and `Ui.CreateEntityPreview`. A
  free hair colour shows the game's nearest hair colour gradient (the preview uses its `Base` or nearest game gradient since
  0.2.0-dev.33.45; exact colours need Kiln-made gradient textures). On client 26430625 `PreviewPartsAvailable` is `false`.
- On an older Kiln the figure keeps the game's body; the parts show in the world once applied.

### An add-on's body parts beside another mod's sliders (since 0.2.0-dev.33.46)

[Tests only; not yet seen in the game]

Your mod puts its own chest on players with `Visuals.Set(player, VisualOverride.Show(VisualSlot.BodyChest, ...))`. In the creator
there is no player yet. Show the same part on the figure with `CharacterEditor.SetPreview(VisualOverride)`:

```csharp
[Subscribe]
void ShowOurChest(CharacterEditorOpenedEvent e)
{
    if (!CharacterEditor.PreviewAvailable || !CharacterEditor.PreviewPartsAvailable) return;  // the figure keeps the game's body here
    CharacterEditor.SetPreview(VisualOverride.Show(VisualSlot.BodyChest, new ItemId(OurChest)));
}
```

- **The draft stays in charge of everything else.** When another mod's slider calls
  `SetDraft(look with { Shape = ... })`, your chest takes the new height, proportions and
  [own bones](appearance.md#bones-of-mods-sets-since-020-dev3346) at once. `SetPreview(look)` can't do that: it covers
  the whole draft, with the shape that look was given.
- **Only a picture.** Nothing is staged, saved or sent. The new character has your chest once your mod sets it in the world.
- **Taking it back:** `SetPreview(VisualOverride.Clear(VisualSlot.BodyChest))` for one slot, `ClearPreview()` for all you show. It
  also goes when the editor closes or your mod unloads. The figure then shows what is under it.
- **Two mods, one slot:** the one that called last shows. When it takes its part back, the other's shows again. `Priority`
  changes nothing here.
- `VisualOverride.Hide` shows nothing in that slot. A part also shows where the body has none, such as `BodyEyeBrow`, with or
  without `ApplyWhenEmpty`.
- **No colours or dyes:** a body part takes the character's skin, eyebrow and eye colours, as in the world. `Colors`,
  `GradientColor`, `Dye`, `ClearDye` and `PreserveAnimationSets` throw `ArgumentException`. To show a skin colour, preview
  `VisualOverride.Recolor(VisualSlot.Skin, ...)` beside it.
- The part hides its own [regions](../modding/cosmetics.md), and those of the part it covers show again. Until its model is
  loaded, the game's part shows.
- Where `PreviewPartsAvailable` is false the call throws `KilnUnavailableException` for a body part. On an older Kiln it throws
  `ArgumentException`, so ask for `"kiln": ">=0.2.0-dev.33.46"`.
- `Visuals.SetLocalPreview` for these slots shows on the creator's figure too, until the creator closes. At the barber it was
  already there, as part of what the character wears.

### A draft on a server the player joined

[Tests only; not yet seen in the game]

With Kiln 0.2.0-dev.33.42 or newer on both sides, the server gets the whole draft when the barber is applied: the shape, custom parts, and a mod's
preset, styles and colours. It is one `Barber` change, asked of the same handlers as on a hosted world.

```csharp
if (!CharacterEditor.KeepsWholeDraft)
    Log.Info("This server keeps only what the game itself has at the barber.");
```

| Server | What it keeps | `KeepsWholeDraft` |
|---|---|---|
| hosted world, or the creator | everything | true |
| joined, Kiln 0.2.0-dev.33.42 or newer | everything it knows and its mods allow | true |
| joined, an older Kiln or no Kiln | the game's own fields | false |

- **The server decides.** It asks each mod content's unlock rule, also for one the drafting mod set itself: a client's word
  is no grant. A refused field stays as it was and the rest applies. To give a locked style, let the rule allow that player.
- **What it leaves out:** contents of mods it doesn't have, the game's own contents named in Kiln's half (the game's barber sends
  those), and hidden body regions.
- The server accepts one draft of up to 32 KiB per announced visit, at most once a second, for the sender's own living character.
  The game gives the server no way to confirm that the player is standing at a barber.
- **Bones of mods' sets** (since 0.2.0-dev.33.46): the server is told what the draft changes about `BodyShape.OwnBones`. Every other
  bone stays as it was, also one of a mod this player's game doesn't have. A draft that changes more of them than 32 KiB hold
  (about 200, each moved, turned and sized) should still save the rest, and the client logs that these are missing.
- A zero, negative or non-finite size factor leaves the previous shape in place. The server logs it and keeps the other choices.
- **Timing:** the game's half can come first. The server then waits up to three seconds for the rest, so there is one change.
  If the connection is lost before the draft arrives, the character keeps the look it had, or gets the game's half alone.
- Since 0.2.0-dev.33.43, if the client cannot tell the server to expect a draft, it tries again on the next draft edit
  and once on Apply if mod changes remain. It sends the draft only after that notice succeeds. If either send still
  fails, the client logs one warning saying which part of the look was lost and why. The game sends its own fields
  independently.

### Choosing size limits in a server mod

The [`CharacterLookChangingEvent`](appearance.md#events) handler sees the requested shape before Kiln saves or sends it.
This example keeps the player's height between two values your mod picks. Other choices, including hair and colours, stay.
Set `e.Canceled = true` instead to refuse the entire change.

```csharp
Events.On<CharacterLookChangingEvent>(e =>
{
    if (e.Source != LookChangeSource.Barber) return;
    var shape = e.Look.Shape;
    var height = Math.Clamp(shape.Height, 0.75f, 1.5f);
    e.Look = e.Look with { Shape = shape with { Height = height } };
});
```

## Mods' presets in the game's own list (since 0.2.0-dev.33.42)

[Tests only; not yet seen in the game]

A [`characterPresets`](appearance.md#mod-looks) block with `"inCreator": true` adds a tile after the game's presets on the
**Body** tab in both editors, wherever that tab appears. You need no code or tab of your own. See the
[example with a custom head](../modding/cosmetics.md#a-face-in-the-games-own-list-since-020-dev3342).

- **Picking it** does what one of the game's tiles does, with the values of the preset's `base`, and the block's own fields over
  them: body type, voice, hair, beard, colours, `parts` and `places`. The figure shows it at once. The tile is marked as chosen, also
  when the character comes back to the barber, and stays marked after a change of hair or colour. Cancelling, resetting and going back work as with the
  game's tiles.
- **The picture** is the block's `preview`: upright, 2 wide to 3 high, best at 512 x 768 (at most 1024 x 1024). Kiln cuts
  another shape to 2:3 around its middle. Without one, the tile shows the base's picture with the preset's name on it.
- **The order** is the same every time: by mod, then by the order in the block file.
- **The tab grows with the faces**, up to 1,024 of mods' beside the game's own. On a game version Kiln doesn't know well enough
  for that it holds 64 with the game's. What doesn't fit has no tile and is named in one warning in the log. Mods' own pickers still
  have it.
- **Reloading or removing a mod** while the screen is open changes the list. If the chosen tile goes, the base's is marked.

**What is saved.** The game's own bytes always hold the base: the page, the change it sends, the character and the save
never contain an id of a mod's. The preset itself is in Kiln's layer, like every [mod look](appearance.md#mod-looks). A character that visits a world
without the mod shows the base there and has its face back in a world with it.

| Where | Tile | Kept |
|---|---|---|
| creator | yes | with the new character, for every Kiln world |
| barber, hosted world | yes | yes |
| barber, joined server with Kiln 0.2.0-dev.33.42 or newer | the presets that server has too | yes |
| barber, joined server with an older Kiln or none | no | - |
| client build 26430625, a build Kiln hasn't checked, a client with an older Kiln | no | - |

A player without Kiln sees the base's face. One with Kiln but without the mod's files sees the colours and styles they can draw, and the
game's part where a model is missing.

**Locked tiles.** A preset whose [`unlock`](appearance.md#mod-looks) says no is drawn with the game's lock and can't be picked. The page has no room for a reason.

- In the creator there is no character to ask about yet: every rule but `always` locks the tile.
- At the barber the server's rule decides, in a hosted world and on a joined server. It is asked again every ten
  seconds, so a fresh unlock can take that long to show. The server asks again when the choice arrives.
- An allowed preset brings the styles and colours it names, also those with `"unlock": "mods"`. Picked alone they stay locked.

`CharacterEditor.PresetTiles` lists the presets that have a tile now, and `CharacterPresetInfo.InCreator` says whether a preset asks for
one:

```csharp
void LogTiles()
{
    if (!CharacterEditor.PresetTilesAvailable) return;
    foreach (var preset in CharacterEditor.PresetTiles) Log.Info($"{preset.DisplayName} is in the game's own list");
}
```

`CharacterEditor.CurrentLook` names the picked preset, and the server's `CharacterLookChangingEvent` handlers can refuse it, as with any
choice at the barber. Since 0.2.0-dev.33.45 the main menu's character list draws the character's preset and parts too (from the
character's saved layer, Kiln's last-drawn client cache, or a mod's [`CharacterLookDisplayingEvent`](appearance.md#events)
handler); the journal's NPC directory draws NPCs, not the player.

If no preset asks for a tile, Kiln leaves the game's list alone and sends nothing.

## Not proven yet

This service is built from static reverse engineering of the game (`docs/re/character-editor-creator.md`) and unit
tests; it has not yet run in a live client. Until it has:

- The tab bar, option grid and camera framing of Kiln tabs, how the game redraws a page after `SetDraft`, and the
  3D preview overrides are unverified on screen.
- The close detection is a heuristic: the barber counts as closed after 3 UI frames without its page and the creator
  after 60 frames without its page (when the game's finish or cancel was not seen).
- `Open`: that the screen comes up without the barber, its light in a dark place, its buttons on a controller, and how it looks
  over a fight, a mount and a fall. The call, its place in the frame and the way out were read from the game's code.
- The body shape on the preview: its look on the figure, the hands and feet at the edge of the picture, and how fast it
  follows a slider.
- Body parts on the preview: how soon a part's model is there, the seams beside the game's own parts, and the change
  between the creator's characters.
- A whole draft on a joined server, with a real connection between the two.
- Mods' presets as tiles: their pictures and names on screen, scrolling to the chosen one, and picking with a controller.
- Reordered creator and barber tabs, hiding built-in game tabs (including hiding the open tab live, skipping hidden
  tabs with Q/E, controller shoulders and `Next`, and keeping choices on hidden tabs), opening on a custom first tab,
  `Next` across reordered tabs, and controller focus after a reorder.
- Item tinting, the main menu's character list (across local and cloud tabs, including PreGame item registration, last-drawn
  cache `kiln/data/looks/drawn.json`, `CharacterLookDisplayingEvent`, strand-solved hair and subsurface skin glow),
  `Ui.CreateCharacterPreview`, and preview hair/beard colour gradients have not yet run in a live client.
- It is qualified on client builds 27054636 to 27410447; on 26430625 and any unmeasured build the service is off
  (`Available`, `NativeTabsAvailable`, `PreviewAvailable` and `CanOpen` stay `false`).
