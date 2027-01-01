# Visuals (Kiln.Visuals): part 2 of 2

## DrawnBone `1.0.0` — Where a bone was last drawn: in the world, and relative to its parent.
- `DrawnBone()`
- `DrawnBone(WorldPosition Position, Quaternion Rotation, Vector3 LocalPosition, Quaternion LocalRotation, Vector3 LocalScale)`
- `LocalPosition { get; init; } -> Vector3` — Its place in its parent's frame.
- `LocalRotation { get; init; } -> Quaternion` — Its turn in its parent's frame.
- `LocalScale { get; init; } -> Vector3` — Its size in its parent's frame.
- `Position { get; init; } -> WorldPosition` — Its place in the world.
- `Rotation { get; init; } -> Quaternion` — Its turn in the world.

## EditorButtonRow `1.0.0` — A clickable native action button row.
- `EditorButtonRow(string Id, string Label, Action? OnClick = null, Color? Color = null, bool Disabled = false)`
- `Color { get; init; } -> Color?` — The button's background colour; null for the game's own.
- `OnClick { get; init; } -> Action?` — Called when the player clicks the button; null for none.
- `Small { get; init; } -> bool` — Use the compact 56-unit row instead of the full 84-unit row.

## EditorChoiceRow `1.0.0` — A selector that advances one value per click and wraps to the first.
- `EditorChoiceRow(string Id, string Label, IReadOnlyList<string> Choices, int SelectedIndex = 0, Action<int>? OnSelect = null, bool Disabled = false)`
- `Choices { get; init; } -> IReadOnlyList<string>` — One or more nonempty labels in selection order.
- `OnSelect { get; init; } -> Action<int>?` — Receives the next index.
- `SelectedIndex { get; init; } -> int` — Zero-based index of the displayed value.
- `Small { get; init; } -> bool` — Use the compact 56-unit row instead of the full 84-unit row.

## EditorImage `1.0.0` — An RGBA8 bitmap drawn on a tile (`EditorTile.Image`) or custom tab button (`EditorTab.IconImage`) inside the native character editor.
- `DisplayName { get; } -> string` — Short description, never empty.
- `static FromRgba(int width, int height, ReadOnlySpan<byte> rgba8) -> EditorImage` — Creates an `EditorImage` by copying tightly packed RGBA8 pixels.
- `static FromSolid(int width, int height, Color color) -> EditorImage` — Creates a solid-colour `EditorImage`.
- `Height { get; } -> int` — Image height in pixels (1..1024).
- `Rgba8 { get; } -> ReadOnlyMemory<byte>` — Tightly packed RGBA8 pixel bytes (`Width * Height * 4` bytes).
- `Width { get; } -> int` — Image width in pixels (1..1024).

## EditorLabelRow `1.0.0` — A native text header or informational label row.
- `EditorLabelRow(string Id, string Text, Color? Color = null, bool Small = false)`
- `Color { get; init; } -> Color?` — The text colour; null for the game's white.
- `Small { get; init; } -> bool` — Draws the text in the smaller font.
- `Text { get; init; } -> string` — The text drawn (also the row's `EditorRow.Label`).

## EditorRow `1.0.0` — Base class for native rows drawn inside an `EditorTab`.
- `EditorRow(EditorRow original)`
- `EditorRow(string Id, string Label, bool Disabled = false)`
- `Disabled { get; init; } -> bool` — Draws the row greyed out and ignores clicks on it.
- `DisplayName { get; } -> string` — Short description, never empty.
- `Id { get; init; } -> string` — The row's id, stable across `CharacterEditor.SetTab` calls; unique within its tab.
- `Label { get; init; } -> string` — The text beside or above the row's control.

## EditorSliderRow `1.0.0` — A slider with a clickable track, optional dragging and decrement/increment buttons.
- `EditorSliderRow(string Id, string Label, float Min, float Max, float Value, float Step = 0, Color? Color = null, Action<float>? OnChange = null, bool Disabled = false)`
- `Color { get; init; } -> Color?` — The colour of the filled track; null for the game's gold.
- `Max { get; init; } -> float` — The highest value.
- `Min { get; init; } -> float` — The lowest value.
- `OnChange { get; init; } -> Action<float>?` — Called with the new value when the player moves the slider; null for none.
- `Small { get; init; } -> bool` — Use the compact 56-unit row instead of the full 84-unit row.
- `Step { get; init; } -> float` — How far the - and + buttons move the value; 0 moves it a tenth of the range.
- `Value { get; init; } -> float` — The value drawn, between `Min` and `Max`.

## EditorSwatch `1.0.0` — One colour swatch inside an `EditorSwatchesRow`.
- `EditorSwatch(Color Color, string? Label = null)`
- `Color { get; init; } -> Color` — The swatch's colour.
- `DisplayName { get; } -> string` — Short description, never empty.
- `Label { get; init; } -> string?` — An optional caption; null for none.

## EditorSwatchesRow `1.0.0` — A grid of clickable colour swatches drawn with native UI rectangles; `Columns` is clamped to 1..16.
- `EditorSwatchesRow(string Id, string Label, IReadOnlyList<EditorSwatch> Swatches, int SelectedIndex = -1, int Columns = 8, Action<int>? OnSelect = null, bool Disabled = false)`
- `Columns { get; init; } -> int` — Swatches per line (1..16).
- `OnSelect { get; init; } -> Action<int>?` — Called with the index of the swatch the player clicks; null for none.
- `SelectedIndex { get; init; } -> int` — The highlighted swatch (zero-based), or -1 for none.
- `Swatches { get; init; } -> IReadOnlyList<EditorSwatch>` — The swatches, in grid order.

## EditorTab `1.0.0` — A native customization tab added to the game's character creator and/or barber tab bar.
- `EditorTab(string Id, string Title, IReadOnlyList<EditorRow> Rows, CharacterEditorShow Modes = CharacterEditorShow.Both, int Order = 0, CharacterEditorTabIcon Icon = CharacterEditorTabIcon.Body, EditorImage? IconImage = null, CharacterEditorCamera Camera = CharacterEditorCamera.Default)`
- `Camera { get; init; } -> CharacterEditorCamera` — How the preview is framed while the tab is selected.
- `DisplayName { get; } -> string` — Short description, never empty.
- `Icon { get; init; } -> CharacterEditorTabIcon` — The game's tab icon shown on the tab button (also while `IconImage` uploads).
- `IconImage { get; init; } -> EditorImage?` — A picture of the mod's own for the tab button; null for `Icon`.
- `Id { get; init; } -> string` — The tab's id, unique within the mod: `CharacterEditor.SetTab` with the same id updates the tab in place.
- `Modes { get; init; } -> CharacterEditorShow` — Which screens show the tab.
- `Order { get; init; } -> int` — Where the tab sorts among the mod tabs: lower first.
- `Place { get; init; } -> EditorTabPlace?` — Where this tab asks to stand in the tab bar (first, last, before or after another tab).
- `Rows { get; init; } -> IReadOnlyList<EditorRow>` — The rows drawn in the tab, top to bottom.
- `Title { get; init; } -> string` — The tab's title.

## EditorTabHideResult `1.0.0` — The result of `CharacterEditor.HideTabs`.
- `DisplayName { get; } -> string` — Short description, never empty.
- `Dispose() -> void` — Releases just this request.
- `Modes { get; } -> CharacterEditorShow` — Which editor screens this hide applies to.
- `Ok { get; } -> bool` — True if Kiln accepted the request.
- `Reason { get; } -> string?` — Why the request was refused, or null when `EditorTabHideResult.Ok`.
- `Tabs { get; } -> IReadOnlyList<EditorTabRef>` — The accepted tabs in game order, or empty on refusal.

## EditorTabPlace `1.0.0` — A requested position for a custom `EditorTab` in the creator or barber tab bar (`EditorTab.Place`).
- `static After(EditorTabRef target) -> EditorTabPlace` — Place the tab immediately after `target`.
- `static Before(EditorTabRef target) -> EditorTabPlace` — Place the tab immediately before `target`.
- `DisplayName { get; } -> string` — Short description, never empty.
- `Equals(EditorTabPlace? other) -> bool`
- `static First { get; } -> EditorTabPlace` — Place the tab first in the tab bar.
- `static Last { get; } -> EditorTabPlace` — Place the tab last in the tab bar.
- `static operator !=(EditorTabPlace? left, EditorTabPlace? right) -> bool` — Inequality operator.
- `static operator ==(EditorTabPlace? left, EditorTabPlace? right) -> bool` — Equality operator.

## EditorTabRef `1.0.0` — Identifies a game tab such as `EditorTabRef.Body` or a mod tab created with `EditorTabRef.Mod`.
- `static Beard { get; } -> EditorTabRef` — The game's Beard style tab.
- `static BeardColor { get; } -> EditorTabRef` — The game's Beard colour tab.
- `static Body { get; } -> EditorTabRef` — The game's Body / preset tab.
- `DisplayName { get; } -> string` — Short description, never empty.
- `Equals(EditorTabRef? other) -> bool` — Compares two tab references; mod ids compare case-insensitively and tab ids compare ordinally.
- `static EyeBrows { get; } -> EditorTabRef` — The game's Eyebrow colour tab.
- `static Eyes { get; } -> EditorTabRef` — The game's Eye colour tab.
- `GameTab { get; } -> CharacterEditorTabIcon?` — The built-in tab, or null for a mod tab.
- `static Hair { get; } -> EditorTabRef` — The game's Hairstyle tab.
- `static HairColor { get; } -> EditorTabRef` — The game's Hair colour tab.
- `static Mod(string modId, string tabId) -> EditorTabRef` — Refers to a mod's custom tab by mod id and `EditorTab.Id`.
- `ModId { get; } -> string?` — The owning mod's id, or null for a game tab.
- `static Name { get; } -> EditorTabRef` — The game's Name tab (creator only).
- `static operator !=(EditorTabRef? left, EditorTabRef? right) -> bool` — Inequality operator.
- `static operator ==(EditorTabRef? left, EditorTabRef? right) -> bool` — Equality operator.
- `static Skin { get; } -> EditorTabRef` — The game's Skin colour tab.
- `TabId { get; } -> string?` — The mod's `EditorTab.Id`, or null for a game tab.
- `static Voice { get; } -> EditorTabRef` — The game's Voice tab.

## EditorTile `1.0.0` — One visual tile inside an `EditorTilesRow`.
- `EditorTile(string Label, Color? Color = null, EditorImage? Image = null)`
- `Color { get; init; } -> Color?` — The fill colour while no image is drawn; null for the neutral tile plate.
- `DisplayName { get; } -> string` — Short description, never empty.
- `Image { get; init; } -> EditorImage?` — The picture drawn on the tile once uploaded; null for none.
- `Label { get; init; } -> string` — The caption under the tile; empty for none.

## EditorTilesRow `1.0.0` — A grid of clickable visual tiles (optional RGBA image, colour fallback, and caption); `Columns` is clamped to 1..10 and `TileAspect` (tile height, 1 = 72 UI units) to...
- `EditorTilesRow(string Id, string Label, IReadOnlyList<EditorTile> Tiles, int SelectedIndex = -1, int Columns = 4, float TileAspect = 1, Action<int>? OnSelect = null, bool Disabled = false)`
- `Columns { get; init; } -> int` — Tiles per line (1..10).
- `OnSelect { get; init; } -> Action<int>?` — Called with the index of the tile the player clicks; null for none.
- `SelectedIndex { get; init; } -> int` — The highlighted tile (zero-based), or -1 for none.
- `TextTabs { get; init; } -> bool` — Show the labels as one line of text tabs.
- `TileAspect { get; init; } -> float` — The tile height, 1 = 72 UI units (0.4..6.0).
- `Tiles { get; init; } -> IReadOnlyList<EditorTile>` — The tiles, in grid order.

## EditorToggleRow `1.0.0` — A native switch.
- `EditorToggleRow(string Id, string Label, bool Checked, Action<bool>? OnToggle = null, bool Disabled = false)`
- `Checked { get; init; } -> bool` — Whether the toggle is drawn ON.
- `OnToggle { get; init; } -> Action<bool>?` — Called with the new state when the player clicks the toggle; null for none.
- `Small { get; init; } -> bool` — Use the compact 56-unit row instead of the full 84-unit row.

## GliderWing `1.0.0` — Turn the glider's rigid wing around the hand mount for everyone watching a player.
- `static Clear(EntityId player) -> bool` — Remove this mod's turn.
- `static Of(EntityId player) -> Quaternion?` — The latest turn on either side, or null when no mod is turning this wing.
- `static Set(EntityId player, Quaternion rotation) -> bool` — Apply a local turn, for example the roll of a body trick.

## HiddenRegion `1.0.0` — A region hidden on a character, and who asks for it.
- `HiddenRegion()`
- `HiddenRegion(BodyRegionRef Region, string By)`
- `By { get; init; } -> string` — `"code"` (`BodyRegions.Hide`), the block of a worn part (`mod-id:name`), or `"server"` on a joined client, which...
- `DisplayName { get; } -> string` — The region's name and who asks, never empty.
- `Region { get; init; } -> BodyRegionRef` — The region.

## ItemDyeResult `1.0.0` — The result of setting an item's dye channel.
enum: Applied, NoChannel, ModelUnavailable, ModUnloaded

## LookChangeSource `1.0.0` — What changed a character's look (`CharacterLookChangingEvent.Source`).
enum: Join, Barber, Creator, Mod

## LookItemInfo `1.0.0` — One of the hairstyles or beards the creator and the barber offer.
- `Base { get; } -> LookItemRef` — The game's style the game's bytes keep for a mod's style (the one its look is `like`, when that is one of the game's...
- `Block { get; } -> string?` — The style's block name in `LookItemInfo.Mod`, or null for the game's.
- `Colors { get; } -> IReadOnlyList<CharacterColorRef>` — The colours pickers offer with the style (a mod's `Colors`); empty: every colour of the list.
- `DisplayName { get; } -> string` — The style's name (`LookItemRef.DisplayName`: "Hair: Pony Bun", a mod's block `Name`).
- `Id { get; } -> LookItemRef` — The style (an item; `LookItemRef.None` is the creator's "None").
- `IsMod { get; } -> bool` — True for a mod's style.
- `Kind { get; } -> LookItemKind` — Hairstyle or beard.
- `Knowledge { get; } -> uint` — The knowledge query the barber checks before offering the style (the creator leaves such styles out), or 0 when it...
- `Mod { get; } -> string?` — The mod that defines the style (a `HairBlock` or `BeardBlock`), or null for the game's.
- `Number { get; } -> int` — The creator's number of the style in its list (1-based), or 0 for a mod's.
- `Preview { get; } -> string?` — The style's picture for pickers: a PNG file of the mod (an absolute path), or null (the picture of the game style it...
- `Unlock { get; } -> LookUnlock?` — Who may pick the style (a mod's), or null for the game's (see `LookItemInfo.Knowledge`).

## LookItemKind `1.0.0` — Whether a `LookItemInfo` is a hairstyle or a beard.
enum: Hair, Beard

## LookItemRef `1.0.0` — A hairstyle, beard or body part: the item the game draws in a humanoid body slot (an `ItemId`; the game's styles and parts are `VC_Hair...`, `VC_Beard...` and...
- `LookItemRef()`
- `LookItemRef(uint Value)`
- `DisplayName { get; } -> string` — The style's name, never null or empty: the item's name ("Hair: Pony Bun", "Beard: Chin Curtain" for the game's...
- `static implicit operator ItemId(LookItemRef style) -> ItemId` — The item of a style.
- `static implicit operator LookItemRef(ItemId item) -> LookItemRef` — The style of an item.
- `IsNone { get; } -> bool` — True for `LookItemRef.None`.
- `Item { get; } -> ItemId` — The item.
- `static readonly None -> LookItemRef` — No item (0): no hair or no beard.
- `Value { get; init; } -> uint` — The item id; 0 is none (no hair, no beard, or hidden body part).

## LookUnlock `1.0.0` — Who may pick a mod's look content (a `CharacterColorBlock`, `CharacterPresetBlock`, `HairBlock` or `BeardBlock`) in the game's own screens: the barber, and Kiln's...
- `Allows(EntityId character) -> bool` — Whether `character` may pick it (a picker's question).
- `static Always { get; } -> LookUnlock` — Anyone may pick it (the default).
- `DisplayName { get; } -> string` — The rule's name, never null or empty: "Always", "Mods only", "Knowledge: \<name>", or the name `LookUnlock.When` got...
- `IsModOnly { get; } -> bool` — True for `LookUnlock.ModOnly`.
- `static Knowledge(string name) -> LookUnlock` — A character may pick it when a knowledge name holds for it (`Knowledge.Has`: a game knowledge name or a mod's...
- `KnowledgeName { get; } -> string?` — The knowledge name of a `LookUnlock.Knowledge` rule, else null.
- `static ModOnly { get; } -> LookUnlock` — Only mods give it: Kiln's pickers don't offer it, and a barber pick of it is put back (the game's barber lists a mod...
- `static When(Func<EntityId, bool> test, string? displayName = null) -> LookUnlock` — A character may pick it when `test` says so (server tick, when the barber's change comes in; a test that throws...

## ModelColors `0.2.74` — Colour and glow of one creature's own model (`Visuals.SetModelColors`).
- `Duration { get; init; } -> TimeSpan?` — How long they stay; null (the default) until cleared.
- `FadeSeconds { get; init; } -> float` — Seconds each client takes from what it shows to these colours, 0 to 60.
- `Glow { get; init; } -> Color` — Multiplies the light the model's materials give off (their emissive).
- `Priority { get; init; } -> int` — Between mods on one creature the higher priority shows, at the same priority the later call.
- `Pulse { get; init; } -> ModelPulse?` — A beat of the glow that each client works out by itself; null (the default): steady.
- `Tint { get; init; } -> Color` — Multiplies the model's colour.

## ModelPulse `0.2.74` — A beat of the glow (`ModelColors.Pulse`): it swells and falls between all of `ModelColors.Glow` and `Low` of it, once every `Seconds`.
- `ModelPulse()`
- `ModelPulse(float Low, float Seconds)`
- `Low { get; init; } -> float` — The share of the glow at the bottom, 0 to 1.
- `Seconds { get; init; } -> float` — One beat, 0.1 to 60.

## OverlayGrowth `1.0.0` — How an overlay's image comes in as its strength rises.
enum: Spread, Fade

## OverlayLayer `1.0.0` — One layer of a whole-character overlay (`Visuals.SetOverlay`): a mod's image over everything a character wears and holds, such as blood, mud, ash or snow.
- `Color { get; init; } -> Color` — A tint over the image.
- `Cover { get; init; } -> float` — 0 stains what is under it, 1 paints over it.
- `FadeTime { get; init; } -> float` — Seconds to get to `OverlayLayer.Strength` from the strength shown now (from 0 for a new layer).
- `Growth { get; init; } -> OverlayGrowth` — How the image comes in as the strength rises.
- `Key { get; init; } -> string` — Tells this mod's layers apart on one character: setting a layer replaces this mod's layer with the same key.
- `Opacity { get; init; } -> float` — 0 to 1: the most the layer ever hides.
- `Priority { get; init; } -> int` — A layer with a higher priority is on top, across all mods.
- `Roughness { get; init; } -> float?` — 0 mirror to 1 matt; null keeps the surface's own.
- `Softness { get; init; } -> float` — For `OverlayGrowth.Spread`: how wide the edge of the filled part is, 0 to 1.
- `Strength { get; init; } -> float` — 0 to 1: how far the layer has come in.
- `Texture { get; init; } -> string?` — A PNG in the mod's folder (`overlays/blood.png`), up to 16384 x 16384 (tested up to 4096 x 4096; larger images warn...
- `TileSize { get; init; } -> float` — How many metres of the character one image covers.

## OverlayState `1.0.0` — One overlay layer a character has now (`Visuals.OverlayOf`, `Visuals.OverlaysOf`).
- `CurrentStrength { get; init; } -> float` — The strength shown now, 0 to 1.
- `DisplayName { get; } -> string` — Whose and which, for a player or an admin: "\<mod's name>: \<key>" ("Blood and Mud: blood"), the mod's id when this...
- `FadeRemaining { get; init; } -> float` — Seconds until the strength stops changing; 0 when it has.
- `Key { get; init; } -> string` — The layer's `OverlayLayer.Key`.
- `Layer { get; init; } -> OverlayLayer` — The layer as it was set.
- `Mine { get; init; } -> bool` — The mod whose code reads set it, on a joined client too: this is the layer `Visuals.OverlayOf` answers for its key.
- `Mod { get; init; } -> string` — The id of the mod that set it.

## PartColors `1.0.0` — Up to three colours of a part's own (sRGB).
- `PartColors(Color? Main = null, Color? Second = null, Color? Third = null)`
- `DisplayName { get; } -> string` — A short text of the colours, never empty.
- `Main { get; init; } -> Color?` — The first colour.
- `Second { get; init; } -> Color?` — The second colour.
- `Third { get; init; } -> Color?` — The third colour.

## PlacedPart `1.0.0` — What a place holds on one character.
- `PlacedPart(LookItemRef Part, PartColors? Colors = null)`
- `Colors { get; init; } -> PartColors?` — Colours of its own; null: the character's.
- `DisplayName { get; } -> string` — The part's name, never null or empty.
- `Part { get; init; } -> LookItemRef` — The part.

## PlacedPartInfo `1.0.0` — A part that goes in a place.
- `BlockKey { get; } -> string` — Its block, `mod-id:name`.
- `DisplayName { get; } -> string` — The block's `Name`.
- `Id { get; } -> LookItemRef` — The part's item, what `BodyPlaces.Set` takes.
- `ModId { get; } -> string` — The mod that defines it.
- `Place { get; } -> BodyPlaceRef` — The place its block names.

## PlacedPartState `1.0.0` — Whether a worn part is drawn here now, and if not, why.
enum: Drawn, Hidden, NotLoaded, NoPose, SceneFull, Unavailable

## PlayerAttachment `1.0.0` — A temporary, rigid item model on a player.
- `PlayerAttachment(string Joint, EquipmentSlot? Slot = null, ItemId Item = default(ItemId))`
- `HideOriginal { get; init; } -> bool` — Hide a matching dynamic model attached to the player's back while showing this copy.
- `HideWhenDrawn { get; init; } -> bool` — Hide this copy while the player's ranged weapon is in hand.
- `Item { get; init; } -> ItemId` — Show this item even when the player does not own it.
- `Joint { get; init; } -> string` — One player bone, for example `j15_Chest`.
- `Offset { get; init; } -> Vector3` — Metres along the joint's local axes.
- `Rotation { get; init; } -> Quaternion` — Local turn after the joint's own turn.
- `Scale { get; init; } -> float` — Uniform size of just this copy.
- `Slot { get; init; } -> EquipmentSlot?` — Follow the item equipped here, including changes to it.

## PlayerAttachments `1.0.0` — Show a copy of an item in a registered body place.
- `static Clear(EntityId player, string place) -> bool` — Remove this mod's choice on the server, revealing what was underneath it.
- `static EndTryOn(EntityId player, string place) -> bool` — End this mod's local preview and show the previous choice again.
- `static Of(EntityId player, string place) -> PlayerAttachmentState?` — The server's choice in this place on either side, or null if there is none.
- `static Set(EntityId player, string place, PlayerAttachment attachment) -> bool` — Show this mod's choice to everyone.
- `static Shown(EntityId player, string place) -> PlayerAttachmentState?` — The local choice including previews, or null if empty, unresolved or hidden while drawn.
- `static TryOn(EntityId player, string place, PlayerAttachment attachment) -> bool` — Show a named item or try a new fit for the server's item source here on this screen only.

## PlayerAttachmentState `1.0.0` — The latest choice in a place and the item it currently follows.
- `PlayerAttachmentState(PlayerAttachment Attachment, ItemId Item, Guid Model)`
- `Attachment { get; init; } -> PlayerAttachment` — How the model follows the player.
- `DisplayName { get; } -> string` — The resolved item's name for players, falling back to its number or the joint for an empty place.
- `Item { get; init; } -> ItemId` — The resolved item, or none for an empty slot.
- `Model { get; init; } -> Guid` — The item's render model, or empty while unavailable.

## PlayingBoneClip `1.0.0` — A clip a character plays (`CharacterBones.Playing`).
- `PlayingBoneClip(string Clip, float Weight, float Speed, float? Place, long StartedMs)`
- `Clip { get; init; } -> string` — The clip's full name, `mod:clip`.
- `DisplayName { get; } -> string` — The clip's name as players read it, never empty.
- `Place { get; init; } -> float?` — Where it is held, 0 to 1.
- `Speed { get; init; } -> float` — Its speed, 1 as made.
- `StartedMs { get; init; } -> long` — When it started, by this PC's `Environment.TickCount64`.
- `Weight { get; init; } -> float` — How much of it applies, 0 to 1.

## PropModelChangedEvent `1.0.0` — A placed piece is now drawn with another model in this game.
- `Before { get; } -> GameModelRef` — The model it was drawn with.
- `Entity { get; } -> EntityId` — The piece.
- `Involves(EntityId entity) -> bool`
- `Now { get; } -> GameModelRef` — The model it is drawn with now.

## PropModelInfo `1.0.0` — One placed piece's look as this game has it (`PropModels.TryGet`).
- `Chosen { get; } -> GameModelRef` — The model chosen for it, by a mod or by its looks; `GameModelRef.None` without one.
- `DisplayName { get; } -> string` — A name to show for the piece, never null or empty.
- `Entity { get; } -> EntityId` — The piece.
- `Model { get; } -> GameModelRef` — The model it is drawn with now.
- `OwnModel { get; } -> GameModelRef` — Its template's own model.
- `Reason { get; } -> string` — Why the chosen model is not used (`PropModelState.Refused`), "" otherwise.
- `State { get; } -> PropModelState` — Where the look stands.
- `Template { get; } -> Guid` — Its template's GUID.
- `TemplateName { get; } -> string` — The template's name, "" when unknown.

## PropModels `1.0.0` — The model one placed piece is drawn with: a full and an empty shelf, a lit lamp, a sign with another picture.
- `static Available { get; } -> bool` — Whether a placed piece's model can be changed (or, on a dedicated server, chosen for the players).
- `const Capability = "visuals.prop_model" -> string` — The capability that says a placed piece's model can be changed on this build.
- `static Set(EntityId piece, GameModelRef model) -> void` — Chooses the model for `piece` on the server tick thread.
- `static TryGet(EntityId piece, out PropModelInfo info) -> bool` — The piece's look in this game, also for one nobody changed (then `PropModelInfo.Model` is its template's own).

## PropModelState `1.0.0` — Where a placed piece's look stands in this game.
enum: Own, Loading, Chosen, Refused

## PropModelStates `1.0.0` — Display names of `PropModelState` values.
- `static DisplayName(PropModelState state) -> string` — A readable name of `state`, never null or empty.

## SeenGear `1.0.0` — What a player is seen in, in one slot (`Visuals.Seen`).
- `SeenGear()`
- `SeenGear(VisualSlot Slot, SeenGearState State, ItemId Item, EntityId Entity, EntityId AttachTo, Slot AttachSlot)`
- `AttachSlot { get; init; } -> Slot` — The slot of `AttachTo` for that effect.
- `AttachTo { get; init; } -> EntityId` — The entity to play an effect on (`Vfx.PlayOn`), right on a server and on a client: the wing itself, the player for...
- `DisplayName { get; } -> string` — The name players see for the piece, never null or empty: in the player's language on a game client, English on a...
- `Entity { get; init; } -> EntityId` — The entity that is drawn: the wing, the weapon or the shield itself, else the player.
- `Is(string nameOrId) -> bool` — Whether the piece seen there is the one called `nameOrId`, on a server, a host and a joined client alike.
- `IsShown { get; } -> bool` — Something is seen there: `SeenGearState.OnBody` or `SeenGearState.OwnEntity`.
- `Item { get; init; } -> ItemId` — The item that is shown: a mod's look before the vanity piece before the armour.
- `Name { get; } -> string` — The piece's internal name (`Items.NameOf`): what `SeenGear.Is` takes and never changes with the language.
- `Slot { get; init; } -> VisualSlot` — The slot asked for.
- `State { get; init; } -> SeenGearState` — What was found.

## SeenGearChangedEvent `1.0.0` — What a player is seen in changed, in one slot: a piece put on or off, a vanity piece, a look a mod set, a weapon drawn or put away, a wing opened or closed, a cloak.
- `Before { get; } -> SeenGear` — What was seen there before.
- `Involves(EntityId entity) -> bool` — For event filters (`EventFilter`): the player.
- `Now { get; } -> SeenGear` — What is seen there now.
- `Player { get; } -> EntityId` — The player.
- `Slot { get; } -> VisualSlot` — The slot that changed.

## SeenGearState `1.0.0` — What `Visuals.Seen` found in a slot.
enum: Unknown, Empty, OnBody, OwnEntity

## SeenGearStateNames `1.0.0` — Names of `SeenGearState`.
- `static DisplayName(this SeenGearState state) -> string` — The state in English, never null or empty: "Can't be read now", "Nothing", "On the body", "Its own entity".

## ShownModelColors `0.2.74` — What one creature is shown with (`Visuals.ModelColorsOf`).
- `Colors { get; init; } -> ModelColors` — The colours that show.
- `Mine { get; init; } -> bool` — True when they are the calling mod's; false when another mod's show, and always on a joined client.

## SlotLook `1.0.0` — An extra equipment slot and where its item is shown (`Visuals.SetSlotLook`).
- `SlotLook(ExtraEquipmentSlot Slot, VisualSlot Shown, VisualOverrideFlags Flags)`
- `DisplayName { get; } -> string` — The extra slot's name.
- `Flags { get; init; } -> VisualOverrideFlags` — How it is shown.
- `Shown { get; init; } -> VisualSlot` — Where the item is shown.
- `Slot { get; init; } -> ExtraEquipmentSlot` — The extra slot that holds the item.

## SpringInertia `1.0.0` — How much of the body's movement a spring takes up, by the kind of movement: 1 as it is, 0 none of it, 2 twice as much.
- `SpringInertia()` — 1 for every kind of movement: the body's as it is.
- `SpringInertia(double Linear = 1, double Vertical = 1, double Angular = 1)`
- `SpringInertia(double all)` — The same for every kind of movement.
- `Angular { get; init; } -> double` — Turning of the bone it hangs on: a turn of the body, a shake of the head, 0 to 10.
- `Deconstruct(out double Linear, out double Vertical, out double Angular) -> void`
- `Equals(SpringInertia other) -> bool`
- `static implicit operator SpringInertia(double all) -> SpringInertia` — One number stands for all three.
- `Linear { get; init; } -> double` — Starting, stopping and changing direction on level ground, 0 to 10.
- `static operator !=(SpringInertia left, SpringInertia right) -> bool`
- `static operator ==(SpringInertia left, SpringInertia right) -> bool`
- `Vertical { get; init; } -> double` — Up and down: a jump, a landing, a step, 0 to 10.

## SpringInfo `1.0.0` — A spring on a bone of a loaded mod's set (`BoneSetInfo.Springs`), with every number as the set has it: what the mod left out has its default here.
- `Bone { get; } -> string` — The bone it moves, as the glTF file has it.
- `Damping { get; } -> double` — How soon it settles: below 1 it swings past its place, at 1 and above it does not.
- `Drag { get; } -> double` — How much the air holds it back, per second.
- `GravityScale { get; } -> double` — How much of the game's gravity pulls at it when the body leans; 0 none, below 0 it lifts.
- `Inertia { get; } -> SpringInertia` — How much of the body's movement it takes up.
- `MaxOffset { get; } -> Vector3` — How far it takes the bone to the character's left (x), up (y) and forward (z), in metres, each 0 or above.
- `MaxSquash { get; } -> double` — The most it stretches or squashes the bone, as a share of its size.
- `MaxTilt { get; } -> double` — The most it turns the bone, in degrees.
- `MinOffset { get; } -> Vector3` — How far it takes the bone to the character's right (x), down (y) and back (z), in metres, each 0 or below.
- `ScaleWithBoneSize { get; } -> bool` — Whether its way and its limits grow with the size the character's look gives the bone.
- `Squash { get; } -> double` — Share of its size it stretches the bone per centimetre (0.01 m) it is above its place, and squashes it per...
- `Stiffness { get; } -> double` — How stiff it is, in radians a second: a bone that is let go swings about `Stiffness / 6.28` times a second.
- `Tilt { get; } -> double` — Degrees it turns the bone per centimetre (0.01 m) it is off its place: 2 turns it by 2 degrees at 1 cm.
- `Wind { get; } -> double` — How much of the wind moves it.

## SpringTuning `1.0.5` — How a mod changes the springs of a set, or of one bone of it, while the game runs (`CharacterBones.SetSpringTuning`).
- `Damping { get; init; } -> float` — Bounce: a factor of `SpringInfo.Damping`, 0.1 to 10.
- `GravityScale { get; init; } -> float` — A factor of `SpringInfo.GravityScale`, 0 (none) to 10.
- `Inertia { get; init; } -> float` — A factor of all three numbers of `SpringInfo.Inertia`, 0 to 10: how much of the body's movement a bone takes up.
- `Squash { get; init; } -> float` — A factor of `SpringInfo.Squash`, 0 (none) to 10.
- `Stiffness { get; init; } -> float` — Springiness: a factor of `SpringInfo.Stiffness`, 0.1 to 10.
- `Strength { get; init; } -> float` — How far the bones go, as `CharacterBones.SetSpringStrength`: 0 (not at all) to 4.
- `Tilt { get; init; } -> float` — A factor of `SpringInfo.Tilt`, 0 (none) to 10.

## StrandInfo `1.0.0` — A strand of own bones driven by Kiln's hair and strand solver (`BoneSetInfo.Strands`).
- `StrandInfo(string RootBone, string TipBone, string? Preset = null)`
- `Preset { get; init; } -> string?` — The preset name it started from (from `strand_presets.json`, e.g. `hair`, `frontLock`, `beard`, `braid`, `tail`...
- `RootBone { get; init; } -> string` — The first bone of the strand, as the glTF file has it.
- `TipBone { get; init; } -> string` — The last bone of the strand, below `RootBone` along one branch.

## SwingingLine `0.2.82` — A line of own bones the game swings (`BoneSetInfo.Lines`).
- `SwingingLine(string RootBone, string TipBone, double Wind)`
- `RootBone { get; init; } -> string` — The first bone that swings, as the glTF file has it.
- `TipBone { get; init; } -> string` — The last bone of the line.
- `Wind { get; init; } -> double` — How much of the breeze moves it: 0 for none, 1 as the game's cloth is meant to look beside it.

## VisualColors `0.2.54` — The three tint colours a dye gives an armour piece, shield or weapon: the same three values a vanilla dye carries (its `itemColorCombinationSetup`), which the game...
- `VisualColors()`
- `VisualColors(Color Color0, Color Color1, Color Color2)`
- `static All(Color color) -> VisualColors` — All three tint channels in one colour.
- `Color0 { get; init; } -> Color` — The first tint colour (a dye's `color0`, usually the main cloth or leather).
- `Color1 { get; init; } -> Color` — The second tint colour (`color1`).
- `Color2 { get; init; } -> Color` — The third tint colour (`color2`).

## VisualOverride `0.2.51` — A single visual override entry for one `VisualSlot` on an entity: show another item's look, hide the slot's visual, recolour it, or clear the calling mod's override.
- `VisualOverride()`
- `VisualOverride(VisualSlot Slot, ItemId? Item = null, bool Hidden = false, ItemId? Dye = null, VisualOverrideFlags Flags = VisualOverrideFlags.None, int Priority = 0)`
- `static Clear(VisualSlot slot) -> VisualOverride` — Creates a clear entry that removes the calling mod's override on `slot` (an entry with no `VisualOverride.Item`, not...
- `Colors { get; init; } -> VisualColors?` `0.2.54` — Custom tint colours for the slot, drawn in place of its dye's colours; null (the default) keeps the dye's.
- `Deconstruct(out VisualSlot Slot, out ItemId? Item, out bool Hidden, out ItemId? Dye, out VisualOverrideFlags Flags, out int Priority) -> void`
- `Dye { get; init; } -> ItemId?` — Optional dye palette item to apply instead of the worn item's dye (ignored when `VisualOverrideFlags.ClearDye` is...
- `Equals(VisualOverride other) -> bool`
- `Flags { get; init; } -> VisualOverrideFlags` — Optional override behaviour flags.
- `GradientColor { get; init; } -> CharacterColorRef` `1.0.0` — For `VisualSlot.Hair` and `VisualSlot.Beard` with `VisualOverride.Colors`: the game's hair colour whose gradient...
- `static HairColor(VisualSlot slot, CharacterColorRef color, int priority = 0) -> VisualOverride` `1.0.0` — Creates a hair or beard colour override with one of the game's hair colours: drawn with its gradient, as the barber...
- `Hidden { get; init; } -> bool` — True to hide the slot's visual without removing the real equipped item or changing its stats.
- `static Hide(VisualSlot slot, int priority = 0) -> VisualOverride` — Creates a visual override that hides `slot` without altering the equipped item or its stats.
- `Item { get; init; } -> ItemId?` — Item whose visual model, entity, or glider template to display, or null when hiding or clearing.
- `static operator !=(VisualOverride left, VisualOverride right) -> bool`
- `static operator ==(VisualOverride left, VisualOverride right) -> bool`
- `Priority { get; init; } -> int` — Layer priority across mods; higher priority wins (default 0).
- `static Recolor(VisualSlot slot, VisualColors colors, int priority = 0) -> VisualOverride` `0.2.54` — Creates an override that keeps whatever the entity wears in `slot` and draws it with `colors` instead of its dye's...
- `static Show(VisualSlot slot, ItemId item, ItemId? dye = null, VisualOverrideFlags flags = VisualOverrideFlags.None, int priority = 0) -> VisualOverride` — Creates a visual override that displays `item`'s appearance in `slot`.
- `Slot { get; init; } -> VisualSlot` — The visual slot to override or clear.

## VisualOverrideFlags `0.2.51` — Behaviour modifiers for a `VisualOverride`.
enum: None, ApplyWhenEmpty, ClearDye, PreserveAnimationSets

## Visuals `0.2.51` — Entity equipment and glider visual overrides (armour, shields, main-hand weapons, and gliders) with priority layering across mods, client-only local try-on preview...
- `static AddCloakSlot() -> ExtraEquipmentSlot?` `1.0.0` — Give players a slot for a cloak, beside the chest piece they wear.
- `static AddGliderSlot() -> ExtraEquipmentSlot?` `1.0.0` — Give players a slot for a glider that is only looked at: the wing they see is this one, while flight, stamina and...
- `static Available { get; } -> bool` — True when equipment visual overrides (`Visuals.EquipmentCapability`) are active in this process.
- `static BodyAvailable { get; } -> bool` `1.0.0` — True when hairstyle and beard items and hiding (`Visuals.BodyCapability`) are available in this process.
- `const BodyCapability = "visuals.body" -> string` `1.0.0` — Capability row for hairstyle and beard items and hiding (`VisualSlot.Hair`, `VisualSlot.Beard`): the equipment hook...
- `const BodyColorsCapability = "visuals.body_colors" -> string` `1.0.0` — Capability row for drawing skin, eyebrow and eye colours (`VisualSlot.Skin`, `VisualSlot.EyeBrows`...
- `static BodyPartsAvailable { get; } -> bool` `1.0.0` — True when humanoid body-part overrides (`Visuals.BodyPartsCapability`, `VisualSlot.BodyHead` through...
- `const BodyPartsCapability = "visuals.body_parts" -> string` `1.0.0` — Capability row for humanoid body-part overrides on the existing player rig (`VisualSlot.BodyHead` through...
- `static Clear(EntityId entity, VisualSlot slot) -> void` — Clears the calling mod's server-authoritative visual override for `slot` on `entity`, falling back to any...
- `static ClearAll(EntityId entity) -> void` — Clears all of the calling mod's server-authoritative visual overrides on `entity`, leaving other mods' overrides...
- `static ClearAllLocalPreview() -> void` — Clears all of the calling mod's client-only local preview overrides on the local player.
- `static ClearHeldGlow(EntityId entity) -> void` `0.2.65` — Clears the calling mod's server-authoritative held-weapon glow on `entity`, falling back to any lower-priority mod...
- `static ClearInvisibleOutline(EntityId player) -> bool` `1.0.0` — Remove this mod's request for the player's own outline.
- `static ClearItemColors(ItemInstanceRef item) -> bool` `0.2.54` — Removes the tint colours `Visuals.SetItemColors` kept on `item`; its wearer goes back to the item's dye within a...
- `static ClearItemTint(ItemInstanceRef item) -> bool` `1.0.0` — Remove the item's whole-model multiplier, leaving dyes alone.
- `static ClearLocalHeldGlowPreview() -> void` `0.2.65` — Clears the calling mod's client-only local held-weapon glow preview on the local player, revealing any underlying...
- `static ClearLocalOverlayPreview(string key = "") -> void` `1.0.0` — Takes this mod's preview with `key` off the local player.
- `static ClearLocalPreview(VisualSlot slot) -> void` — Clears the calling mod's client-only local preview override for `slot` on the local player, revealing any underlying...
- `static ClearModelColors(EntityId entity, float fadeSeconds = 0) -> void` `0.2.74` — Ends the calling mod's colours on `entity`.
- `static ClearOverlay(EntityId entity, string key = "", float fadeTime = 0) -> bool` `1.0.0` — Takes this mod's layer with `key` off `entity`, at once or fading to nothing over `fadeTime` seconds.
- `static ClearOverlays(EntityId entity, float fadeTime = 0) -> bool` `1.0.0` — Takes every layer this mod put on `entity` off, as `Visuals.ClearOverlay` does one.
- `static ClearSlotLook(ExtraEquipmentSlot slot) -> bool` `1.0.0` — Stop showing the extra slot's item: takes back this mod's `Visuals.SetSlotLook`.
- `static CloakSlot { get; } -> ExtraEquipmentSlot?` `1.0.0` — The local registration for a cloak, including during the reload grace period, or null if absent...
- `static ColorsAvailable { get; } -> bool` `0.2.54` — True when tint colours (`Visuals.ColorsCapability`) are available in this process.
- `const ColorsCapability = "visuals.colors" -> string` `0.2.54` — Capability row for tint colours (`VisualOverride.Colors`, `Visuals.SetItemColors`): kiln.visuals v2 with its...
- `static Effective(EntityId entity, VisualSlot slot) -> VisualOverride?` — Returns the current effective winning visual override for `slot` on `entity` across all active layers (including...
- `static EffectiveChanged -> Action<EntityId, VisualSlot>?` — Raised on the server tick thread when the winning server-authoritative visual override for an `(entity, slot)` pair...
- `static EffectiveHeldGlow(EntityId entity) -> WeaponGlow?` `0.2.65` — Returns the current effective winning held-weapon glow on `entity` across all active layers (including any client...
- `const EquipmentCapability = "visuals.equipment" -> string` — Capability row for equipment visual overrides (`VisualSlot.Head` through `VisualSlot.MainHand`).
- `static GliderAvailable { get; } -> bool` — True when glider visual overrides (`Visuals.GliderCapability`) are active in this process.
- `const GliderCapability = "visuals.glider" -> string` — Capability row for glider visual overrides (`VisualSlot.Glider`).
- `static GliderSlot { get; } -> ExtraEquipmentSlot?` `1.0.0` — The local registration for a cosmetic glider, including during the reload grace period, or null if absent...
- `const HairColorsCapability = "visuals.hair_colors" -> string` `1.0.0` — Capability row for drawing hair and beard colours (`VisualSlot.Hair`, `VisualSlot.Beard` with...
- `static HeldGlowAvailable { get; } -> bool` `0.2.65` — True when held-weapon mesh glows (`Visuals.HeldGlowCapability`) are available in this process.
- `const HeldGlowCapability = "visuals.held_glow" -> string` `0.2.65` — Capability row for held-weapon mesh glows (`Visuals.SetHeldGlow`, `Visuals.SetLocalHeldGlowPreview`): active on...
- `static HeldGlowChanged -> Action<EntityId, WeaponGlow?>?` `0.2.65` — Raised on the server tick thread when the winning server-authoritative held-weapon glow on an entity changes (from...
- `static InvisibleOutlineOf(EntityId player) -> Color?` `1.0.0` — The effective colour requested by the server for this player, including its strength in alpha, or null for no request.
- `static ItemColors(ItemInstanceRef item) -> VisualColors?` `0.2.54` — The tint colours kept on `item` (`Visuals.SetItemColors`), or null when it has none.
- `static ItemDyeChannels(ItemId item) -> int?` `1.0.0` — Number of dye channels in this item's model (0 to 3), or null if the model or its material data cannot be read here...
- `static ItemTint(ItemInstanceRef item) -> Color?` `1.0.0` — The stored whole-model colour and strength, or null.
- `const LineWindCapability = "visuals.line_wind" -> string` `0.2.82` — Capability row for the breeze on swinging lines (`wind` of a model's chains and of a bone set's lines).
- `static LocalOverlayPreview(string key = "") -> OverlayLayer?` `1.0.0` — This mod's preview with `key` on the local player, or null.
- `static ModelColorsAvailable { get; } -> bool` `0.2.74` — True when model colours (`Visuals.ModelColorsCapability`) are available in this process.
- `const ModelColorsCapability = "visuals.model_colors" -> string` `0.2.74` — Capability row for `Visuals.SetModelColors`: on servers (dedicated ones too), which keep the colours and send them...
- `static ModelColorsOf(EntityId entity) -> ShownModelColors?` `0.2.74` — The colours that show on `entity` now, and whether they are the calling mod's; null when nothing is set.
- `static OverlayAvailable { get; } -> bool` `1.0.0` — True when whole-character overlays (`Visuals.OverlayCapability`) are available in this process.
- `const OverlayCapability = "visuals.overlay" -> string` `1.0.0` — Capability row for whole-character overlays (`Visuals.SetOverlay`): on a server (a dedicated server too) they are...
- `static OverlayOf(EntityId entity, string key = "") -> OverlayState?` `1.0.0` — This mod's layer with `key` on `entity`, or null.
- `static OverlaysChanged -> Action<EntityId>?` `1.0.0` — Raised when the layers on an entity change: set, cleared, or gone with the entity or a mod.
- `static OverlaysOf(EntityId entity) -> IReadOnlyList<OverlayState>` `1.0.0` — Every mod's layers on `entity`, the bottom one first; empty when it has none.
- `static Seen(EntityId player, VisualSlot slot) -> SeenGear` `1.0.0` — What a player is seen in, in `slot`, read now: the item (a mod's look before the vanity piece before the armour)...
- `static Set(EntityId entity, VisualOverride entry) -> void` — Sets or clears the calling mod's server-authoritative visual override for one slot on `entity` and syncs any change...
- `static Set(EntityId entity, ReadOnlySpan<VisualOverride> entries) -> void` — Atomically sets or clears a batch of the calling mod's server-authoritative visual overrides on `entity` and syncs...
- `static SetHeldGlow(EntityId entity, WeaponGlow glow) -> void` `0.2.65` — Sets or updates the calling mod's server-authoritative emissive glow on `entity`'s held weapon mesh(es) and...
- `static SetInvisibleOutline(EntityId player, Color tint) -> void` `1.0.0` — While this player is invisible, show them the outline of their own pose.
- `static SetItemColors(ItemInstanceRef item, VisualColors colors) -> void` `0.2.54` — Keeps the three dye colours on one item until `Visuals.ClearItemColors`.
- `static SetItemDye(ItemInstanceRef item, int channel, Color color) -> ItemDyeResult` `1.0.0` — Give this item a dye on channel 0, 1 or 2.
- `static SetItemTint(ItemInstanceRef item, Color tint) -> void` `1.0.0` — Multiply the colour of this held or sheathed weapon or shield on Kiln 1.0 clients.
- `static SetLocalHeldGlowPreview(WeaponGlow glow) -> void` `0.2.65` — Sets a client-only local preview glow on the local player's held weapon.
- `static SetLocalOverlayPreview(OverlayLayer layer) -> void` `1.0.0` — Shows a layer on the local player on this client only (a try-on): it takes the place of this mod's layer with the...
- `static SetLocalPreview(VisualOverride entry) -> void` — Sets or clears a client-only local preview override for one slot on the local player.
- `static SetLocalPreview(ReadOnlySpan<VisualOverride> entries) -> void` — Atomically sets or clears a batch of client-only local preview overrides on the local player.
- `static SetModelColors(EntityId entity, ModelColors colors) -> void` `0.2.74` — Gives one creature's own model a colour and glow of its own, for every player with this Kiln; a game without Kiln...
- `static SetOverlay(EntityId entity, OverlayLayer layer) -> void` `1.0.0` — Draws a mod's own image (or a colour) over everything one character wears and holds: blood, mud, ash, snow.
- `static SetSlotLook(ExtraEquipmentSlot slot, VisualSlot shown, VisualOverrideFlags flags = VisualOverrideFlags.None) -> void` `1.0.0` — Show whatever lies in an extra equipment slot (`Items.RegisterEquipmentSlot`) in `shown`, on every player.
- `static SlotLookOf(ExtraEquipmentSlot slot) -> SlotLook?` `1.0.0` — Where this extra slot's item is shown according to this game's local registrations, or null for no link.
- `static SlotLooks { get; } -> IReadOnlyList<SlotLook>` `1.0.0` — All local links in character sheet order.
- `const SyncCapability = "visuals.sync" -> string` — Capability row for server-to-client visual synchronization (`kiln:visuals` v1).
- `static TryGetModelBounds(GameModelRef model, out Vector3 min, out Vector3 max) -> bool` `0.2.63` — Reads the local bounding box of a prop template's model or an item's icon model before placement.

## VisualSlot `0.2.51` — Equipment, glider or body slot targeted by a visual override (`Visuals`).
enum: Head, UpperBody, Arms, LowerBody, Feet, Shield, MainHand, Glider, Skin `1.0.0`, EyeBrows `1.0.0`, Eyes `1.0.0`, Hair `1.0.0`, Beard `1.0.0`, BodyHead `1.0.0`, BodyEyeBrow `1.0.0`, BodyNeck `1.0.0`, BodyCollar `1.0.0`, BodyChest `1.0.0`, BodyWaist `1.0.0`, BodyCrotch `1.0.0`, BodyUpperArms `1.0.0`, BodyLowerArms `1.0.0`, BodyHands `1.0.0`, BodyUpperLegs `1.0.0`, BodyLowerLegs `1.0.0`, BodyFeet `1.0.0`, Cloak `1.0.0`

## VoicePackInfo `1.0.0` — One of the game's voice packs.
- `DisplayName { get; } -> string` — The voice's name (`VoicePackRef.DisplayName`: "Voice 04").
- `Id { get; } -> VoicePackRef` — The voice.
- `Knowledge { get; } -> uint` — The knowledge query the creator checks before offering the voice, or 0 when it is always offered.
- `Number { get; } -> int` — The creator's number of the voice (1-based), or 0 when it doesn't list it.
- `Resource { get; } -> Guid` — The `keen::VoicePackResource` GUID.

## VoicePackRef `1.0.0` — A voice pack: the game's `VoicePackId`, FNV-1a-32 of the `keen::VoicePackResource` GUID.
- `VoicePackRef()`
- `VoicePackRef(uint Value)`
- `DisplayName { get; } -> string` — The voice's name, never null or empty: the creator's number ("Voice 04"), "Voice 28c5c26c" for one it doesn't list...
- `IsNone { get; } -> bool` — True for `VoicePackRef.None`.
- `static readonly None -> VoicePackRef` — No voice (0).
- `static Of(Guid voicePack) -> VoicePackRef` — The id the game gives the voice pack resource with this GUID.
- `Value { get; init; } -> uint` — The id; 0 is none.

## WeaponGlow `0.2.65` — Emissive glow parameters for an entity's held weapon mesh (`Visuals.SetHeldGlow`).
- `WeaponGlow()`
- `WeaponGlow(Color Color, float Intensity = 1.5, float PulseSpeed = 0, float PulseMinFactor = 0.4, bool ClearOnUnequip = true, int Priority = 0)`
- `ClearOnUnequip { get; init; } -> bool` — When `true` (the default), the server automatically clears this glow if the entity unequips or switches away from...
- `Color { get; init; } -> Color` — Tint colour of the glow (RGB channels; alpha is ignored).
- `Deconstruct(out Color Color, out float Intensity, out float PulseSpeed, out float PulseMinFactor, out bool ClearOnUnequip, out int Priority) -> void`
- `Equals(WeaponGlow other) -> bool`
- `Intensity { get; init; } -> float` — Positive HDR radiance scale (default `1.5`; around `1.0` gives a clear enchant sheen, `2.0`-`4.0` drives vivid HDR...
- `static operator !=(WeaponGlow left, WeaponGlow right) -> bool`
- `static operator ==(WeaponGlow left, WeaponGlow right) -> bool`
- `Priority { get; init; } -> int` — Layer priority across mods; higher priority wins (default `0`).
- `PulseMinFactor { get; init; } -> float` — Minimum intensity fraction at the bottom of each pulse cycle, in `[0, 1]` (default `0.4`; ignored when `PulseSpeed`...
- `PulseSpeed { get; init; } -> float` — Pulse frequency in cycles per second (`0` for a steady glow, e.g. `0.75` for a gentle breathing enchant).
- `static Pulsing(Color color, float intensity = 1.5, float pulseSpeed = 0.8, float minFactor = 0.4, bool clearOnUnequip = true, int priority = 0) -> WeaponGlow` — Creates a pulsing held-weapon glow whose intensity breathes smoothly between `intensity * minFactor` and `intensity`.
- `static Steady(Color color, float intensity = 1.5, bool clearOnUnequip = true, int priority = 0) -> WeaponGlow` — Creates a steady (non-pulsing) held-weapon glow.
