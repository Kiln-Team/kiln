# Visuals (Kiln.Visuals): part 1 of 2

## Appearance `1.0.0` — A character's look on the server world: what the game draws (`CharacterLook`) and Kiln's look overlay for what the game's own lists don't have.
- `static ClientOf(EntityId character) -> CharacterLook?` — The look the player's own game holds for a character: the local player's or any other the game draws, also for a...
- `static GameLook(EntityId character) -> CharacterLook?` — The look the game's bytes hold (what players without Kiln see).
- `static Of(EntityId character) -> CharacterLook?` — The character's look as players with Kiln see it: the game's look with the overlay over it.
- `static Set(EntityId character, CharacterLook look) -> bool` — Gives the character `look`: `CharacterLookChangingEvent` (source `LookChangeSource.Mod`) first, then the game's...

## BodyPartInfo `1.0.0` — One humanoid body part on the existing player rig: either one of the game's own body parts (including hairstyles and beards) or a custom part registered by a mod...
- `BlockKey { get; } -> string?` — The mod's block key (`mod-id:part-name`) when `BodyPartInfo.IsMod` is true; null for game parts.
- `DebugName { get; } -> string` — The game item's debug name (for example `VC_Body_Chest_Male_04_elder`), or empty when unknown.
- `DisplayName { get; } -> string` — The part's readable name, never null or empty.
- `Id { get; } -> LookItemRef` — The item representing this body part.
- `IsMod { get; } -> bool` — True when a mod registered this part; false for one of the game's own body parts.
- `Number { get; } -> int` — The 1-based number of this part in its slot's game list (0 for mod parts or unlisted game parts).
- `Part { get; } -> BodyPartSlot` — Which humanoid body slot this part occupies on the player rig.

## BodyPartSlot `1.0.0` — One of the 15 humanoid body-part slots on the existing player rig (matching the game's `BodyPart_*` visual slots).
enum: Head, Hair, EyeBrow, Beard, Neck, Collar, Chest, Waist, Crotch, UpperArms, LowerArms, Hands, UpperLegs, LowerLegs, Feet

## BodyPartsShownEvent `1.0.0` — The parts a character shows on this PC changed: the server's list, or a `BodyPlaces.TryOn`.
- `Character { get; } -> EntityId` — The character's entity.
- `DisplayName { get; } -> string` — A short description, never empty.
- `HiddenRegions { get; } -> IReadOnlyList<BodyRegionRef>` — The regions of its body that are hidden now.
- `Parts { get; } -> IReadOnlyDictionary<BodyPlaceRef, PlacedPart>` — What it shows in mods' places now.
- `TryOn { get; } -> bool` — True while a `BodyPlaces.TryOn` of this PC is over what the character wears.

## BodyPlaceInfo `1.0.0` — A place mods can put parts in.
- `Description { get; } -> string?` — The block's `Description`; null: none.
- `DisplayName { get; } -> string` — The block's `Name`.
- `ModId { get; } -> string` — The mod that makes the place.
- `Parts { get; } -> IReadOnlyList<PlacedPartInfo>` — The parts of every loaded mod that go in it, in the order their mods defined them.
- `Place { get; } -> BodyPlaceRef` — The place.
- `Unlock { get; } -> LookUnlock` — Who may pick something for it in Kiln's pickers.

## BodyPlaceRef `1.0.0` — A place on the character that holds one part, by its full name (`mod-id:name`).
- `BodyPlaceRef()`
- `BodyPlaceRef(string Key)`
- `DisplayName { get; } -> string` — The place's name as players read it, never null or empty: the block's `Name`, else one made from the full name.
- `static implicit operator BodyPlaceRef(string key) -> BodyPlaceRef` — The place with this full name.
- `Key { get; init; } -> string` — The full name.

## BodyPlaces `1.0.0` — Parts of a mod's own on the player character, any number of them: a mod makes places (`BodyPlaceBlock`), a `BodyPartBlock` with a `Place` goes in one, and every place...
- `static All { get; } -> IReadOnlyList<BodyPlaceInfo>` — Every place of the loaded mods, by name.
- `const Capability = "visuals.body_places" -> string` — The capability a game client needs to draw parts in places.
- `static Clear(EntityId character, BodyPlaceRef place) -> bool` — Empties a place of a player or villager: saved and sent.
- `static ClearAll(EntityId character) -> bool` — Empties every place of a player or villager, those of mods that aren't loaded too.
- `static EndTryOn(EntityId character) -> void` — Takes back every mod's `BodyPlaces.TryOn` on a character.
- `static EndTryOnAt(EntityId character, BodyPlaceRef place) -> bool` — Takes back this mod's `BodyPlaces.TryOn` in one place, even a choice to show it empty.
- `static Find(string name) -> BodyPlaceInfo?` — A place by its full name, or by a block name only one mod uses; null: none.
- `static FindPart(string name) -> PlacedPartInfo?` — A part for a place by its block (`mod-id:name`), or by a block name only one mod uses; null: none.
- `static Of(EntityId character) -> IReadOnlyDictionary<BodyPlaceRef, PlacedPart>` — What a character wears in mods' places: on the server (and the host) what is saved, on a joined client what the...
- `static PartsFor(BodyPlaceRef place) -> IReadOnlyList<PlacedPartInfo>` — The parts that go in a place.
- `static Set(EntityId character, BodyPlaceRef place, LookItemRef part, PartColors? colors = null) -> bool` — Puts a part in a place of a player or villager, over what was there: saved, and sent to players who have Kiln.
- `static Set(EntityId character, BodyPlaceRef place, string part, PartColors? colors = null) -> bool` — As `BodyPlaces.Set`, the part by its block.
- `static StateOf(EntityId character, BodyPlaceRef place) -> PlacedPartState` — Whether the part in a place is drawn on this PC now, and if not, why.
- `static TriedOn(EntityId character) -> IReadOnlyDictionary<BodyPlaceRef, PlacedPart?>` — What `BodyPlaces.TryOn` has over what a character wears on this PC, by place: the part tried there, or null for a...
- `static TryOn(EntityId character, BodyPlaceRef place, LookItemRef? part, PartColors? colors = null) -> bool` — Draws a part on this PC only, over what the character wears.

## BodyProportions `1.0.0` — Sizes of parts of a character's body, on top of `BodyShape.Height` (it is `BodyShape.Proportions`).
- `Arms { get; init; } -> BoneSize?` — Both arms, without the hands (the group `Arms`).
- `Bones { get; init; } -> IReadOnlyDictionary<string, BoneSize>` — Single bones and groups by name: a bone is `j40` or `j17_Head`, as `kiln skeleton player` writes it; a group is one...
- `DisplayName { get; } -> string` — A short description, never null or empty: every part and bone given ("legs (length 0.75, thickness 1.3)"), or "The...
- `Feet { get; init; } -> BoneSize?` — Both feet: the toes' bones (the group `Feet`).
- `Hands { get; init; } -> BoneSize?` — Both hands with their fingers (the group `Hands`).
- `Head { get; init; } -> BoneSize?` — The head and everything on it (the group `Head`).
- `IsNormal { get; } -> bool` — True when every size given is the game's (1, 1), or none is given.
- `Legs { get; init; } -> BoneSize?` — Both legs, without the feet (the group `Legs`).
- `Neck { get; init; } -> BoneSize?` — The neck (the group `Neck`).
- `Torso { get; init; } -> BoneSize?` — The spine and the shoulders (the groups `Spine` and `Shoulders`).

## BodyRegionInfo `1.0.0` — A region a mod describes.
- `DisplayName { get; } -> string` — The block's `Name`.
- `ModId { get; } -> string` — The mod that describes it.
- `Of { get; } -> BodyPartSlot` — The body slot it is a part of.
- `Region { get; } -> BodyRegionRef` — The region.

## BodyRegionRef `1.0.0` — A region of the game's own body that can be hidden, by its full name (`mod-id:name`).
- `BodyRegionRef()`
- `BodyRegionRef(string Key)`
- `DisplayName { get; } -> string` — The region's name as players read it, never null or empty.
- `static implicit operator BodyRegionRef(string key) -> BodyRegionRef` — The region with this full name.
- `Key { get; init; } -> string` — The full name.

## BodyRegions `1.0.0` — Regions of the game's own body hidden on a character (ears under a hat of one's own, for example), with or without a part.
- `static All { get; } -> IReadOnlyList<BodyRegionInfo>` — Every region of the loaded mods, by name.
- `const Capability = "visuals.body_regions" -> string` — The capability a game client needs to hide regions.
- `static Find(string name) -> BodyRegionInfo?` — A region by its full name, or by a block name only one mod uses; null: none.
- `static HiddenOn(EntityId character) -> IReadOnlyList<HiddenRegion>` — The regions hidden on a character, asked for by code and by worn parts, each with who asks.
- `static Hide(EntityId character, BodyRegionRef region) -> bool` — Hides a region on a player or villager: saved, and sent to players who have Kiln.
- `static Show(EntityId character, BodyRegionRef region) -> bool` — Takes back `BodyRegions.Hide`.

## BodyShape `1.0.0` — A character's body shape: the factors it is drawn and moves with.
- `Camera { get; init; } -> float?` — The factor of the local player's 3C camera pivot height, local shoulder offset and distance; null follows...
- `Colliders { get; init; } -> float?` — The factor of the character's server hit/push colliders and movement collider width/height; null follows...
- `DisplayName { get; } -> string` — A short description, never null or empty: "Normal size", or the height, every factor given, the proportions and the...
- `Height { get; init; } -> float` — The body's size factor: the drawn body, its worn gear and held items scale by it (on every axis, about the...
- `IsNormal { get; } -> bool` — True when every factor is 1 (as given, or through `BodyShape.Height`), `BodyShape.Proportions` are the game's and no...
- `Labels { get; init; } -> float?` — The factor of the heights the game draws a character's nameplate, health bar and interaction prompt at; null follows...
- `static Normal { get; } -> BodyShape` — The game's size: every factor 1.
- `OwnBones { get; init; } -> IReadOnlyDictionary<string, BoneAdjustment>` — What this character's look changes about bones of mods' own bone sets, by the bone's full name `mod:set/bone`.
- `Proportions { get; init; } -> BodyProportions?` — The length and thickness of parts of the body and of single bones, on top of `BodyShape.Height`.
- `Step { get; init; } -> float?` — The factor of the height the character steps up over voxels and props; null follows `BodyShape.Height`.
- `static Uniform(float factor) -> BodyShape` — A shape with every factor `factor` (`BodyShape.Height` only; the rest follow it).
- `Width { get; init; } -> float?` — How wide the body is, null following `BodyShape.Height`.

## BodyType `1.0.0` — The body a character is drawn with: the game's `keen::Gender`, picked in the creator's preset tab ("Body type").
enum: Female, Male

## BoneAdjustment `1.0.0` — What a character's look changes about one bone of a mod's own (`BodyShape.OwnBones`): a longer ear, a horn turned outward.
- `DisplayName { get; } -> string` — A short description, never null or empty: "Unchanged", or what it does ("moved 0 0.02 0 m, turned 15 deg, size 1 1.3...
- `static Euler(float x, float y, float z) -> BoneAdjustment` — A turn of `x`, `y` and `z` degrees about the bone's own axes: Z first, then X, then Y, as `BoneTurn.Euler`.
- `IsNormal { get; } -> bool` — True when it changes nothing: the bone as the mod made it.
- `Offset { get; init; } -> Vector3` — How far the bone moves from its place, in metres along its parent's axes, at most 100 m away.
- `Rotation { get; init; } -> Quaternion` — The turn, in the bone's own frame.
- `Scale { get; init; } -> Vector3` — The size along the bone's three axes, 1 as the mod made it.

## BoneClipEndedEvent `1.0.0` — A clip on a character was stopped or reached its end; it fades out from now, so it is still drawn for its fade.
- `Character { get; } -> EntityId` — The character.
- `Clip { get; } -> string` — The clip's full name, `mod:clip`.
- `DisplayName { get; } -> string` — The clip's name as players read it, never empty.
- `Involves(EntityId entity) -> bool`

## BoneClipInfo `1.0.0` — A bone clip of a loaded mod (`CharacterBones.Clips`).
- `Bones { get; } -> IReadOnlyList<string>` — The names of the bones it moves (the player's by `j17` names, a set's own as the glTF file has them).
- `DisplayName { get; } -> string` — The clip's name as players read it, never empty.
- `Loop { get; } -> bool` — True when it starts over at its end.
- `Mod { get; } -> string` — The mod that made it.
- `Name { get; } -> string` — The clip's full name, `mod:clip`: what `CharacterBones.Play` takes.
- `Seconds { get; } -> float` — The clip's length in seconds, at speed 1.
- `Set { get; } -> string` — The full name of the bone set it moves, `mod:set`; "" when it moves the player's bones only.

## BoneClipStartedEvent `1.0.0` — A clip started on a character: by `CharacterBones.Play`, a block's `while`, or (on a joined client) by the server's say, also for clips that already played when this...
- `Character { get; } -> EntityId` — The character.
- `Clip { get; } -> string` — The clip's full name, `mod:clip`.
- `DisplayName { get; } -> string` — The clip's name as players read it, never empty.
- `Involves(EntityId entity) -> bool`

## BonePlayOptions `1.0.0` — How `CharacterBones.Play` plays a clip, where it differs from the clip's block.
- `Fade { get; init; } -> float?` — Seconds in and out.
- `Place { get; init; } -> float?` — A place of the clip, 0 to 1, to hold it at (`CharacterBones.SetPlace`).
- `Speed { get; init; } -> float?` — Speed, 0 or more (1 is as made; 0 stands at the first picture: hold another with `BonePlayOptions.Place`).
- `Weight { get; init; } -> float?` — How much of the clip applies, 0 to 1.

## BoneSetInfo `1.0.0` — A bone set of a loaded mod: the bones it adds to the player's skeleton (`CharacterBones.Sets`).
- `AdjustableBones { get; } -> IReadOnlyList<string>` — The names of its bones a character's look may move, turn and size: what a slider can be made for.
- `Bones { get; } -> IReadOnlyList<string>` — The names of its own bones, as the glTF file has them.
- `DisplayName { get; } -> string` — The set's name as players read it, never empty.
- `FemaleSprings { get; } -> IReadOnlyList<SpringInfo>` — The springs of its bones on a female body: `BoneSetInfo.Springs` unless the set gives that body its own.
- `FollowingBones { get; } -> IReadOnlyList<string>` — The names of its bones that follow the body's proportions: they move and thicken with the bone they hang on.
- `FollowSprings { get; } -> string?` `1.0.5` — The full name (`mod:set`) of the set whose `CharacterBones.SetSpringTuning` and `CharacterBones.SetSpringStrength`...
- `Lines { get; } -> IReadOnlyList<SwingingLine>` — The lines of its bones the game swings by itself, each with its wind (`Visuals.LineWindCapability` says whether this...
- `Mod { get; } -> string` — The mod that made it.
- `Name { get; } -> string` — The set's full name, `mod:set`.
- `Springs { get; } -> IReadOnlyList<SpringInfo>` — The springs of its bones.
- `Strands { get; } -> IReadOnlyList<StrandInfo>` — The strands of its bones driven by Kiln's hair and strand solver.

## BoneSize `1.0.0` — The length and thickness of one part of the body or of one bone, as factors of the game's: 1 is the game's.
- `BoneSize(float Length = 1, float Thickness = 1)`
- `DisplayName { get; } -> string` — A short description, never null or empty ("length 0.75, thickness 1.3").
- `Length { get; init; } -> float` — Along the bone: how far the bones that follow it sit from it, as a factor of the game's.
- `Thickness { get; init; } -> float` — Across the bone: how thick the body is drawn around it, and how far out to its sides the bones that follow sit, as a...

## BoneTurn `1.0.0` — A bone's turn, place and size by code, relative to its rest (a set's own bones) or to the game's pose (the player's).
- `static Euler(float x, float y, float z) -> BoneTurn` — A turn of `x`, `y` and `z` degrees about the bone's own axes, added to the pose: Z first, then X, then Y.
- `Offset { get; init; } -> Vector3?` — A move in the parent's frame, metres, each number from -1000 to 1000.
- `Replaces { get; init; } -> bool` — True: the turn, place and size given replace the pose's instead of being added to it.
- `Rotation { get; init; } -> Quaternion?` — The turn, in the bone's own frame: added to the pose (or instead of it with `BoneTurn.Replaces`).
- `Scale { get; init; } -> Vector3?` — A factor of the size, per axis, each from -1000 to 1000.
- `static To(Quaternion direction) -> BoneTurn` — The bone turned exactly to `direction` (relative to its parent), instead of the pose's turn.
- `Weight { get; init; } -> float` — How much of it applies, 0 to 1.

## CharacterBody `1.0.0` — A character's body shape (`BodyShape`) on the server world: read it, set it, put it back to normal.
- `const DrawnCapability = "visuals.body_scale" -> string` — The capability of drawing a body's size on this game: `visuals.body_scale` (a Kiln client, or a host's own client...
- `const LabelsCapability = "visuals.body_labels" -> string` — The capability of moving a body's nameplate, health bar and prompt heights on this game: `visuals.body_labels`...
- `static Of(EntityId character) -> BodyShape?` — The character's body shape (`BodyShape.Normal` when Kiln holds none).
- `const ProportionsCapability = "visuals.body_proportions" -> string` — The capability of drawing a body's `BodyShape.Proportions` and `BodyShape.Width` on this game...
- `static Reset(EntityId character) -> bool` — Puts the character back to the game's size: `CharacterBody.Set` with `BodyShape.Normal`.
- `static Set(EntityId character, BodyShape shape) -> bool` — Gives the character `shape`, as `Appearance.Set` with the character's look and this shape...

## CharacterBones `1.0.0` — The bones of the player character: the sets and clips of the loaded mods, what a character plays, and turns by code.
- `static Clear(EntityId character, string bone) -> bool` — Takes this mod's turns off a bone or group.
- `static ClearAll(EntityId character) -> void` — Takes all of this mod's turns off a character.
- `static ClearSpringTuning(string set, string? bone = null) -> void` `1.0.5` — Takes the tuning of one of the calling mod's own sets back: the set, with each of its bones, springs as made again...
- `static Clips { get; } -> IReadOnlyList<BoneClipInfo>` — The bone clips of the loaded mods.
- `static Drawn(EntityId character, string bone) -> DrawnBone?` — Where one bone of a character was drawn last on this PC.
- `static GetSpringStrength(string set) -> float` — How strongly a set springs on this PC, as `CharacterBones.SetSpringStrength` or `CharacterBones.SetSpringTuning`...
- `static GetSpringTuning(string set, string? bone = null) -> SpringTuning` `1.0.5` — How a set's springs are tuned on this PC, or one bone's besides: `CharacterBones.SetSpringTuning`'s last word with...
- `const LayerCapability = "visuals.bone_layer" -> string` — Capability row for clips and turns on the player's own bones.
- `static Of(EntityId character, string bone) -> IReadOnlyList<(string Mod, BoneTurn Turn)>` — Every mod's turns on a bone (or on the bones of a group), in the order they apply.
- `const OwnBonesCapability = "visuals.own_bones" -> string` — Capability row for drawing the bones of a mod's own sets.
- `static Play(EntityId character, string clip, BonePlayOptions? options = null) -> bool` — Starts a clip on a character for everyone who has Kiln.
- `static PlayerSpringStrength { get; set; } -> float` — How strongly the bones of mods' sets spring on this PC, 0 (they don't) to 4, 1 as their mods made them: the player's...
- `static Playing(EntityId character) -> IReadOnlyList<PlayingBoneClip>` — The clips a character plays, in the order they apply (by the block's `order`, then mod and name); clips that are...
- `static Set(EntityId character, string bone, BoneTurn turn) -> bool` — Turns a bone or group on this PC until changed, cleared, the mod unloads or the character leaves this client's world.
- `static SetPlace(EntityId character, string clip, float place) -> bool` — Puts a clip at a place, 0 to 1, and holds it there (starting it when it does not play): one number for everyone...
- `static Sets { get; } -> IReadOnlyList<BoneSetInfo>` — The bone sets of the loaded mods.
- `static SetSpringStrength(string set, float strength) -> bool` — How strongly one of the calling mod's own sets springs on this PC, 0 (not at all) to 4, 1 as made, until the mod...
- `static SetSpringTuning(string set, SpringTuning tuning, string? bone = null) -> bool` `1.0.5` — Tunes the springs of one of the calling mod's own sets, or of one bone of it, on this PC until the mod unloads: on...
- `static Stop(EntityId character, string clip, float? fade = null) -> bool` — Stops a clip on a character; it fades out.

## CharacterCatalog `1.0.0` — The character look lists, in the creator's order: presets, skin, hair, eye and eyebrow colours, voices, hairstyles and beards, with their names; after the game's...
- `static AllColors { get; } -> IReadOnlyList<CharacterColorInfo>` — Every colour preset the game has, the creator's lists first, then the mods' colours.
- `static AllParts { get; } -> IReadOnlyList<BodyPartInfo>` — Every humanoid body part across all 15 slots: the game's body parts (in slot order) followed by any custom body...
- `static BeardColors { get; } -> IReadOnlyList<CharacterColorInfo>` — The colours a beard is offered in: the creator's hair colours (its beard tab lists them), then the mods' hair...
- `static Beards { get; } -> IReadOnlyList<LookItemInfo>` — The creator's beards, in its order, then the mods' (`BeardBlock`).
- `static Color(CharacterColorRef id) -> CharacterColorInfo?` — The colour preset with this id (the game's or a mod's), or null when there is none.
- `static EyeBrowColors { get; } -> IReadOnlyList<CharacterColorInfo>` — The creator's eyebrow colours, in its order, then the mods'.
- `static EyeColors { get; } -> IReadOnlyList<CharacterColorInfo>` — The creator's eye colours, in its order, then the mods'.
- `static FindColor(CharacterColorKind kind, string name) -> CharacterColorInfo?` — A colour by name in one of the lists: its `CharacterColorRef.DisplayName` ("Skin 03", a mod's "Ember"; any case), a...
- `static FindPart(BodyPartSlot part, string name) -> BodyPartInfo?` — Finds a body part for `part` by mod block key (`mod-id:name` or short unique `name`), `BodyPartInfo.DisplayName`...
- `static FindPart(string name) -> BodyPartInfo?` — Finds a body part across all 15 slots by mod block key (`mod-id:name` or short unique `name`)...
- `static FindPreset(string name) -> CharacterPresetInfo?` — A preset by name: its `CharacterPresetRef.DisplayName` ("Preset 07", a mod's "Tiefling"; any case), a mod's block...
- `static FindStyle(LookItemKind kind, string name) -> LookItemInfo?` — A hairstyle or beard by name ("Hair: Pony Bun" or "Pony Bun", a mod's item name; any case), a mod's block name...
- `static FindVoice(string name) -> VoicePackInfo?` — A voice by name ("Voice 04", any case), number or id in hex.
- `static FromGame { get; } -> bool` — True when the lists were read from the running game; false while they are Kiln's shipped table (before the game's...
- `static HairColors { get; } -> IReadOnlyList<CharacterColorInfo>` — The creator's hair colours, in its order, then the mods' hair colours.
- `static HairStyles { get; } -> IReadOnlyList<LookItemInfo>` — The creator's hairstyles, in its order, then the mods' (`HairBlock`).
- `static Nearest(CharacterColorKind kind, Color color) -> CharacterColorInfo?` — The game's colour of a creator's list whose swatch (`CharacterColorInfo.Swatch`) is closest to `color` (alpha...
- `static Part(LookItemRef id) -> BodyPartInfo?` — The body part with this item id (mod part or game part), or null when unknown.
- `static Parts(BodyPartSlot part) -> IReadOnlyList<BodyPartInfo>` — The body parts for `part`: the game's parts for that slot followed by any custom parts registered by loaded mods.
- `static Preset(CharacterPresetRef id) -> CharacterPresetInfo?` — The preset with this id (the game's or a mod's), or null when there is none.
- `static Presets { get; } -> IReadOnlyList<CharacterPresetInfo>` — Every preset: the creator's in its order, then the game's other presets (`CharacterPresetInfo.Number` 0), then the...
- `static SkinColors { get; } -> IReadOnlyList<CharacterColorInfo>` — The creator's skin colours, in its order, then the mods'.
- `static Style(LookItemRef id) -> LookItemInfo?` — The hairstyle or beard with this item: the creator's, or a mod's (`HairBlock`, `BeardBlock`).
- `static Voice(VoicePackRef id) -> VoicePackInfo?` — The voice with this id, or null when the creator doesn't list it.
- `static Voices { get; } -> IReadOnlyList<VoicePackInfo>` — The creator's voices, in its order.

## CharacterColorInfo `1.0.0` — One of the game's character colour presets.
- `Base { get; } -> CharacterColorRef` — The game's colour the game's bytes keep for a mod's colour (its `Base`, else the game's colour of its kind closest...
- `Block { get; } -> string?` — The colour's block name in `CharacterColorInfo.Mod`, or null for the game's.
- `DisplayName { get; } -> string` — The colour's name (`CharacterColorRef.DisplayName`: "Skin 03", a mod's block `Name`).
- `Gradient { get; } -> Guid` — The colour gradient texture (a `keen::RenderTextureResource`, 256x1) a game hair colour is drawn with, or...
- `Id { get; } -> CharacterColorRef` — The colour.
- `IsMod { get; } -> bool` — True for a mod's colour.
- `Kind { get; } -> CharacterColorKind` — The creator's list the colour is in.
- `Knowledge { get; } -> uint` — The knowledge query the creator and the barber check before offering the colour, or 0 when it is always offered.
- `Mod { get; } -> string?` — The mod that defines the colour (a `CharacterColorBlock`), or null for the game's.
- `Number { get; } -> int` — The creator's number of the colour in its list (1-based), or 0 when it is in none (a mod's colour).
- `Swatch { get; } -> Color` — The colour the creator draws the colour's swatch with (its `uiDisplayColor`, 8 bits a channel; black when the game's...
- `Tint { get; } -> Color` — The colour the game tints the body with (its `color`).
- `Tips { get; } -> Color` — Hair and beard: the colour at the tips (a mod's colour runs from `CharacterColorInfo.Swatch` at the root to it on...
- `Unlock { get; } -> LookUnlock?` — Who may pick the colour (a mod's), or null for the game's (see `CharacterColorInfo.Knowledge`).

## CharacterColorKind `1.0.0` — Which of the creator's colour lists a `CharacterColorInfo` is in.
enum: Unknown, Skin, Hair, Eyes, EyeBrows, Beard

## CharacterColorRef `1.0.0` — A colour preset of a character (skin, hair, beard, eyes or eyebrows): the game's `ColorPresetId`, FNV-1a-32 of the colour's GUID.
- `CharacterColorRef()`
- `CharacterColorRef(uint Value)`
- `DisplayName { get; } -> string` — The colour's name, never null or empty: its list and the creator's number in it ("Skin 03", "Hair Colour 12", "Eye...
- `IsNone { get; } -> bool` — True for `CharacterColorRef.None`.
- `static readonly None -> CharacterColorRef` — No colour (0).
- `static Of(Guid color) -> CharacterColorRef` — The id the game gives the colour preset with this GUID.
- `Value { get; init; } -> uint` — The id; 0 is none.

## CharacterDisplayPlace `1.0.0` — Where the game is about to draw a character outside a world (`CharacterLookDisplayingEvent.Place`).
enum: CharacterList

## CharacterEditor `1.0.0` — Hooks, 3D draft preview, and native UI tabs inside the game's character creator and in-game barber (client-only).
- `static Available { get; } -> bool` — True on a game client when character editor lifecycle hooks are active.
- `static CanOpen { get; } -> bool` — True on a game client when `CharacterEditor.Open` can ask the game for its barber screen...
- `static CanOpenFor(EntityId player) -> bool` — On the server tick thread, checks whether the player's game can be asked to open the barber screen.
- `const Capability = "ui.character_editor" -> string` — Capability name for character editor lifecycle hooks and draft editing.
- `static ClearHiddenTabs() -> void` — Releases all the calling mod's `CharacterEditor.HideTabs` requests.
- `static ClearPreview() -> void` — Clears every 3D draft preview override owned by the calling mod, its `CharacterEditor.SetPreviewShape` too.
- `static ClearTabOrder() -> void` — Removes every tab order set by the calling mod with `CharacterEditor.SetTabOrder`.
- `static ClearTabs() -> void` — Removes every native tab owned by the calling mod.
- `static CurrentCharacter { get; } -> CharacterKey` — The new character's identity while the main-menu character creator is open, or `CharacterKey.None` otherwise.
- `static CurrentLook { get; } -> CharacterLook?` — The current draft `CharacterLook` (including any staged non-vanilla look overlay) while an editor is open, or null...
- `static CurrentMode { get; } -> CharacterEditorMode` — Which customization screen is open on this client (`CharacterEditorMode.None` when closed).
- `static CurrentName { get; } -> string` — The current draft name while the main-menu character creator is open, or empty otherwise.
- `static CurrentOpener { get; } -> string?` — The id of the mod that opened the barber screen that is open on this client, or null: the player opened it at the...
- `static HiddenTabs { get; } -> IReadOnlyList<EditorTabRef>` — The game's built-in tabs currently hidden in the open editor, or empty when neither editor is open.
- `static HideTabs(IReadOnlyList<EditorTabRef> tabs, CharacterEditorShow modes = CharacterEditorShow.Both) -> EditorTabHideResult` — Requests that the creator or barber hide built-in tabs.
- `static IsOpen { get; } -> bool` — True while either the main-menu character creator or the in-game barber is open on this client.
- `static KeepsWholeDraft { get; } -> bool` — True when a finished draft keeps everything `CharacterEditor.SetDraft` gave it, also what the game has no place for...
- `static NativeTabsAvailable { get; } -> bool` — True on a game client when mods can add native tabs inside the creator and barber.
- `const NativeTabsCapability = "ui.character_editor.native" -> string` — Capability name for adding native tabs and controls inside the creator and barber.
- `static Open(EntityId player, CancellationToken cancellationToken = default(CancellationToken)) -> Task<CharacterEditorOpenResult>` — On the server: opens the game's barber screen on `player`'s game, with no barber near, for example from a mirror or...
- `static Open(CancellationToken cancellationToken = default(CancellationToken)) -> Task<CharacterEditorOpenResult>` — Opens the game's barber screen for the player at this game, with no barber near.
- `const OpenCapability = "ui.character_editor.open" -> string` — Capability name for opening the game's barber screen from a mod.
- `static OpenUnavailableReason { get; } -> string` — Why `CharacterEditor.CanOpen` is false, in words; empty when it is true.
- `static PresetTiles { get; } -> IReadOnlyList<CharacterPresetInfo>` — The mods' presets that have a tile in the game's own list now, in its order, locked ones too.
- `static PresetTilesAvailable { get; } -> bool` — True on a game client when a mod's preset with `CharacterPresetBlock.InCreator` gets a tile in the first tab of the...
- `const PresetTilesCapability = "ui.character_editor.presets" -> string` — Capability name for mods' presets as tiles in the game's own creator and barber.
- `static PreviewAvailable { get; } -> bool` — True on a game client when 3D draft preview overrides are active.
- `const PreviewCapability = "ui.character_editor.preview" -> string` — Capability name for 3D draft preview overrides inside the creator and barber.
- `static PreviewPartsAvailable { get; } -> bool` — True on a game client when the figure in the game's character previews (the creator, the barber, the inventory and...
- `const PreviewPartsCapability = "visuals.preview_parts" -> string` — Capability name for mods' body parts on the figure in the game's character previews.
- `static PreviewShape { get; } -> BodyShape?` — The shape `CharacterEditor.SetPreviewShape` shows now, of whichever mod set it last; null: none.
- `static PreviewShapeAvailable { get; } -> bool` — True on a game client when the game's character previews (the creator, the barber, the inventory and character...
- `const PreviewShapeCapability = "visuals.body_preview" -> string` — Capability name for a body shape on the figure in the game's character previews.
- `static RemoveTab(string tabId) -> void` — Removes the calling mod's tab with the given `tabId`, if present.
- `static SetDraft(CharacterLook look) -> void` — Updates the open editor's live draft look.
- `static SetPreview(CharacterLook? look) -> void` — Previews a full `CharacterLook`, its `CharacterLook.Shape` too (since 1.0), on the creator/barber 3D model without...
- `static SetPreview(VisualOverride entry) -> void` — Previews a body-slot override (`VisualSlot.Skin`, `VisualSlot.EyeBrows`, `VisualSlot.Eyes`, `VisualSlot.Hair`...
- `static SetPreviewShape(BodyShape? shape) -> void` — Shows a body shape on the figure in the game's character previews without staging it: the creator, the barber, the...
- `static SetTab(EditorTab tab) -> IDisposable` — Registers or updates a native customization tab owned by the calling mod.
- `static SetTabOrder(IReadOnlyList<EditorTabRef> order, CharacterEditorShow modes = CharacterEditorShow.Both) -> IDisposable` — Sets a preferred order for all tabs (the game's and mods') in the character creator and/or barber.
- `static TabOrder { get; } -> IReadOnlyList<EditorTabRef>` — The current tab order of the open editor (the game's tabs and registered mod tabs, with any tabs under More listed...

## CharacterEditorCamera `1.0.0` — Camera framing the preview uses when the player switches to a mod's native tab.
enum: Default, FullBody, Head, Eyes

## CharacterEditorDraftResetEvent `1.0.0` — Raised on the client after the player presses Reset at the barber and Kiln restores the draft.
- `DisplayName { get; } -> string` — Short description, never empty.
- `Look { get; } -> CharacterLook` — The restored draft, including the character's last known size as in `CharacterEditor.CurrentLook`.
- `Mode { get; } -> CharacterEditorMode` — Which customization screen reset the draft.

## CharacterEditorFinishedEvent `1.0.0` — Raised on the client when the character creator or the in-game barber closes (either finished/applied or cancelled).
- `Applied { get; } -> bool` — True when the player created the character (Creator) or clicked Apply (Barber); false when cancelled or closed...
- `Character { get; } -> CharacterKey` — The created/cancelled character's identity in `CharacterEditorMode.Creation`, or `CharacterKey.None` in the barber.
- `DisplayName { get; } -> string` — Short description, never empty.
- `Look { get; } -> CharacterLook` — The character's look at the moment the screen closed (including any staged mod look overlay).
- `Mode { get; } -> CharacterEditorMode` — Which customization screen closed.
- `Name { get; } -> string` — The chosen character name in `CharacterEditorMode.Creation`, or empty in the barber.
- `OpenedBy { get; } -> string?` — The id of the mod that opened the barber screen with `CharacterEditor.Open`, or on the server with...

## CharacterEditorMode `1.0.0` — Which customization screen is open on this client (`CharacterEditor.CurrentMode`).
enum: None, Barber, Creation

## CharacterEditorOpenedEvent `1.0.0` — Raised on the client when the character creator or the in-game barber opens.
- `Character { get; } -> CharacterKey` — The new character's identity in `CharacterEditorMode.Creation`, or `CharacterKey.None` in the barber.
- `DisplayName { get; } -> string` — Short description, never empty.
- `Look { get; } -> CharacterLook` — The initial character look when the editor opened.
- `Mode { get; } -> CharacterEditorMode` — Which customization screen opened (`CharacterEditorMode.Creation` or `CharacterEditorMode.Barber`).
- `Name { get; } -> string` — The initial name in `CharacterEditorMode.Creation`, or empty in the barber.
- `OpenedBy { get; } -> string?` — The id of the mod that opened the barber screen with `CharacterEditor.Open`, or on the server with...

## CharacterEditorOpenRefusal `1.0.0` — Why the barber screen did not open (`CharacterEditorOpenResult.Refusal`).
enum: None, NotInWorld, HudHidden, AnotherScreen, NotSeen, Busy, Unavailable, Dead, NoKiln, NoAnswer, ModUnloaded

## CharacterEditorOpenResult `1.0.0` — What `CharacterEditor.Open` or `CharacterEditor.Open` did: `CharacterEditorOpenResult.Opened` when the game shows the barber screen, else...
- `CharacterEditorOpenResult(EntityId Player, CharacterEditorOpenRefusal Refusal, string Message)`
- `Message { get; init; } -> string` — The refusal in words; empty when it opened.
- `Ok { get; } -> bool` — True when the game shows the screen (the same as `CharacterEditorOpenResult.Opened`).
- `Opened { get; } -> bool` — True when the game shows the screen.
- `Player { get; init; } -> EntityId` — The player whose game was asked; `EntityId.None` for the player's own request outside a world.
- `Reason { get; } -> string?` — Why it did not open, in words; null when `CharacterEditorOpenResult.Ok`.
- `Refusal { get; init; } -> CharacterEditorOpenRefusal` — Why it did not open; `CharacterEditorOpenRefusal.None` when it did.

## CharacterEditorShow `1.0.0` — Which editor screens show a mod's native tab (`EditorTab.Modes`).
enum: Creation, Barber, Both

## CharacterEditorTabChangedEvent `1.0.0` — Raised on the client when the player switches tabs inside the character creator or barber.
- `DisplayName { get; } -> string` — Short description, never empty.
- `Mode { get; } -> CharacterEditorMode` — Which customization screen is open.
- `OpenedBy { get; } -> string?` — The id of the mod that opened the barber screen.
- `TabId { get; } -> string?` — The mod's `EditorTab.Id` when a custom tab is active; null for vanilla tabs.
- `TabIndex { get; } -> int` — Zero-based tab index (0..9 for vanilla tabs, 10+ for mod tabs).

## CharacterEditorTabIcon `1.0.0` — Built-in tab bar icon reused from one of the game's customization tabs (also used as fallback while a custom `EditorTab.IconImage` uploads).
enum: Body, Skin, Hair, HairColor, Beard, BeardColor, Eyes, EyeBrows, Voice, Name

## CharacterLook `1.0.0` — A character's look, typed: the game's `keen::CharacterSetup` (what the creator and the barber pick).
- `Beard { get; init; } -> LookItemRef` — The beard (`LookItemRef.None`: none).
- `BeardColor { get; init; } -> CharacterColorRef` — The beard's colour preset (the creator offers the hair colours).
- `Body { get; init; } -> BodyType` — The body type (the creator's preset tab picks it with the preset).
- `static Decode(ReadOnlySpan<byte> bytes) -> CharacterLook` — Reads a look from the packed form, told apart by length: 38 bytes, or 37 (before character revision 5...
- `DisplayName { get; } -> string` — A short name of the look, never null or empty: its preset, body, skin and hair ("Preset 07 (Female), Skin 03, Hair...
- `Encode() -> byte[]` — The 38-byte packed form (what a save and the creator upload hold; the launcher's save editor reads it).
- `EyeBrows { get; init; } -> CharacterColorRef` — The eyebrows' colour preset.
- `Eyes { get; init; } -> CharacterColorRef` — The eyes' colour preset.
- `static FromHex(string hex) -> CharacterLook` — Reads a look from hex text of a form `CharacterLook.Decode` takes (76 digits, or 74 before revision 5).
- `static FromPreset(CharacterPresetRef preset) -> CharacterLook` — The look of a new character made from `preset`: `CharacterLook.WithPreset` on an empty look, with...
- `Hair { get; init; } -> LookItemRef` — The hairstyle (`LookItemRef.None`: bald).
- `HairColor { get; init; } -> CharacterColorRef` — The hair's colour preset.
- `NewProportions { get; init; } -> bool` — The game's `useNewProportions` flag: the creator sets it for every new character (characters from before revision 5...
- `const OldPackedSize = 37 -> int` — The packed form's size below character revision 5: 37 bytes (no `CharacterLook.NewProportions` byte).
- `const PackedSize = 38 -> int` — The packed form's size: 38 bytes (character revision 5 and later).
- `Part(BodyPartSlot slot) -> LookItemRef?` — The item in body slot `slot`: `CharacterLook.Hair` for `BodyPartSlot.Hair`, `CharacterLook.Beard` for...
- `Parts { get; init; } -> IReadOnlyDictionary<BodyPartSlot, LookItemRef>` — Custom body-part overrides on the existing player rig for the 13 body slots other than `BodyPartSlot.Hair` and...
- `Place(BodyPlaceRef place) -> PlacedPart?` — What a place holds (null: nothing).
- `Places { get; init; } -> IReadOnlyDictionary<BodyPlaceRef, PlacedPart>` — What the character wears in mods' places (`BodyPlaces`): one part per place, any number of places.
- `Preset { get; init; } -> CharacterPresetRef` — The preset: the body parts (head, torso, arms, legs) the game draws come from it.
- `Shape { get; init; } -> BodyShape` — The body's shape (its size; `BodyShape.Normal` by default, also when set to null).
- `Skin { get; init; } -> CharacterColorRef` — The skin's colour preset.
- `ToHex() -> string` — The packed form in lowercase hex (76 digits), as server character profiles write an appearance.
- `Voice { get; init; } -> VoicePackRef` — The voice pack.
- `WithoutPart(BodyPartSlot slot) -> CharacterLook` — The look with the custom override for `slot` removed so the preset's default part draws.
- `WithoutParts() -> CharacterLook` — The look with all custom overrides in `CharacterLook.Parts` cleared so the preset's body parts draw (a mod preset's...
- `WithoutPlace(BodyPlaceRef place) -> CharacterLook` — The look with `place` empty.
- `WithoutPlaces() -> CharacterLook` — The look with every place empty.
- `WithPart(BodyPartSlot slot, LookItemRef item) -> CharacterLook` — The look with `item` assigned to body slot `slot` (replaces the preset's part, adds into an empty slot such as...
- `WithPlace(BodyPlaceRef place, PlacedPart part) -> CharacterLook` — The look with `part` in `place`, over what was there.
- `WithPreset(CharacterPresetRef preset) -> CharacterLook` — The look with `preset` applied the way the game's creator applies a preset tile: the preset's body type, voice...

## CharacterLookChangedEvent `1.0.0` — A character's look changed (after `CharacterLookChangingEvent`, with what was applied).
- `Character { get; } -> EntityId` — The player's or villager's entity.
- `DisplayName { get; } -> string` — A short description, never empty: the source and the look.
- `Look { get; } -> CharacterLook` — The look now (with the overlay).
- `Old { get; } -> CharacterLook?` — The look before (with the overlay); null at a player's first `LookChangeSource.Join`.
- `Source { get; } -> LookChangeSource` — What changed the look.

## CharacterLookChangingEvent `1.0.0` — A character's look is about to change.
- `Character { get; } -> EntityId` — The player's or villager's entity.
- `DisplayName { get; } -> string` — A short description, never empty: the source and the new look.
- `Look { get; set; } -> CharacterLook` — The look the character gets.
- `Old { get; } -> CharacterLook?` — The look before the change (with the overlay); null at a player's first `LookChangeSource.Join` (not when the...
- `Source { get; } -> LookChangeSource` — What is changing the look.

## CharacterLookDisplayingEvent `1.0.0` — A character is about to be drawn outside a world (for example in the main menu's character list).
- `CharacterId { get; } -> Guid` — The character's unique identifier from its save slot.
- `DisplayName { get; } -> string` — A short description, never empty: the place and the look.
- `Look { get; set; } -> CharacterLook` — The look Kiln is about to draw (the save slot's look with any saved or cached look layer applied).
- `Place { get; } -> CharacterDisplayPlace` — Where the character is being drawn.
- `TryGetCarried<T>(string key, out T? value) -> bool` — Reads a copy of the calling mod's `Carried` value from this character's local file as it was when the event was raised.

## CharacterPresetInfo `1.0.0` — One of the game's character presets: the body parts it draws and the voice, styles and colours the creator gives a character made from it.
- `Base { get; } -> CharacterPresetRef` — The game's preset the game's bytes keep for a mod's preset: what players without Kiln, and the game itself, draw the...
- `Beard { get; } -> LookItemRef` — The beard a character made from the preset gets.
- `BeardColor { get; } -> CharacterColorRef` — The beard colour a character made from the preset gets.
- `Block { get; } -> string?` — The preset's block name in `CharacterPresetInfo.Mod`, or null for the game's.
- `Body { get; } -> BodyType` — The preset's body type.
- `Data { get; } -> Json.JsonElement?` — The mod's own data of the preset (its `Data`, as JSON), or null.
- `DisplayName { get; } -> string` — The preset's name (`CharacterPresetRef.DisplayName`: "Preset 07", a mod's block `Name`).
- `EyeBrows { get; } -> CharacterColorRef` — The eyebrow colour a character made from the preset gets.
- `Eyes { get; } -> CharacterColorRef` — The eye colour a character made from the preset gets.
- `Group { get; } -> string?` — The mod's grouping of its presets ("Race", "Class": the mod's word), or null (the game's, or none).
- `Hair { get; } -> LookItemRef` — The hairstyle a character made from the preset gets.
- `HairColor { get; } -> CharacterColorRef` — The hair colour a character made from the preset gets.
- `Id { get; } -> CharacterPresetRef` — The preset.
- `InCreator { get; } -> bool` — True for a mod's preset that asks for a tile in the first tab of the game's own creator and barber...
- `IsMod { get; } -> bool` — True for a mod's preset.
- `Look { get; } -> CharacterLook` — The look of a new character made from this preset (`CharacterLook.FromPreset`).
- `Mod { get; } -> string?` — The mod that defines the preset (a `CharacterPresetBlock`), or null for the game's.
- `Number { get; } -> int` — The creator's number of the preset (1-based, the order of its tiles), or 0 for one it doesn't offer (an NPC's, or a...
- `Offered { get; } -> bool` — True when the creator offers the preset (`CharacterPresetInfo.Number` is not 0).
- `Parts { get; } -> IReadOnlyDictionary<BodyPartSlot, LookItemRef>` — The body parts the preset gives (a mod's preset, `CharacterPresetBlock.Parts`): a slot to a mod's part or the...
- `Preview { get; } -> string?` — The preset's picture for pickers: a PNG file of the mod (an absolute path), or null.
- `Skin { get; } -> CharacterColorRef` — The skin colour a character made from the preset gets.
- `Unlock { get; } -> LookUnlock?` — Who may pick the preset (a mod's), or null for the game's (see the creator's lists).
- `Voice { get; } -> VoicePackRef` — The voice a character made from the preset gets.

## CharacterPresetRef `1.0.0` — A character preset: the game's `CharacterPresetId`, FNV-1a-32 of the preset's GUID.
- `CharacterPresetRef()`
- `CharacterPresetRef(uint Value)`
- `DisplayName { get; } -> string` — The preset's name, never null or empty: the creator's number ("Preset 07"; the game labels its tiles with the number...
- `IsNone { get; } -> bool` — True for `CharacterPresetRef.None`.
- `static readonly None -> CharacterPresetRef` — No preset (0).
- `static Of(Guid preset) -> CharacterPresetRef` — The id the game gives the preset with this GUID.
- `Value { get; init; } -> uint` — The id; 0 is none.

## CreatureAttachment `0.2.61` — A snapshot of an independent attachment on a creature's rig.
- `DisplayName { get; } -> string` — "Visuals_Sword_01 on HandR": the child's template and its slot.
- `Hide(TimeSpan duration) -> IDisposable` `0.2.63` — Asks matching Kiln clients to hide this attachment for the given real time.
- `Model { get; } -> GameModelRef` — The attachment's look: a live model reference bound to this child incarnation (not portable, never saved).
- `Parent { get; } -> EntityRef` — The creature the attachment hangs on (the reference `CreatureAttachments.List` was given).
- `Point { get; } -> string` — The game's slot label on the creature's rig, such as "HandR" or "Generic03".
- `TemplateName { get; } -> string` `0.2.63` — The child's template name when the game supplies it, otherwise an empty string.

## CreatureAttachments `0.2.61` — Lists a creature's existing visual attachments (since 0.2.0-dev.33.3).
- `static DisplayName { get; } -> string` — "Creature attachments".
- `static List(EntityRef creature) -> IReadOnlyList<CreatureAttachment>` — Independent rigid attachments in ascending child order, on the hosted server world's tick thread.
- `const ListCapability = "visuals.creature_attachments" -> string` — The capability row of `CreatureAttachments.List`.
- `static ListForHiding(EntityRef creature) -> IReadOnlyList<CreatureAttachment>` `0.2.63` — Independent slot children with a dynamic model, including children with their own animation.
- `static TryList(EntityRef creature, out IReadOnlyList<CreatureAttachment> attachments, out string reason) -> bool` — `CreatureAttachments.List` without exceptions for an unsupported or absent creature: false with the reason instead...
- `const VisibilityCapability = "visuals.attachment_visibility" -> string` `0.2.63` — Server discovery and timed visibility requests for independent attachment models.

## CreatureModelChangedEvent `0.2.74` — A creature is now drawn with another model in this game.
- `Before { get; } -> GameModelRef` — The model it was drawn with.
- `Entity { get; } -> EntityId` — The creature.
- `Involves(EntityId entity) -> bool`
- `Now { get; } -> GameModelRef` — The model it is drawn with now.

## CreatureModelInfo `0.2.74` — One creature's look as this game has it (`CreatureModels.TryGet`).
- `Chosen { get; } -> GameModelRef` — The model a mod chose for it; `GameModelRef.None` without one.
- `DisplayName { get; } -> string` — A name to show for the creature, never null or empty.
- `Entity { get; } -> EntityId` — The creature.
- `Model { get; } -> GameModelRef` — The model it is drawn with now.
- `OwnModel { get; } -> GameModelRef` — Its template's own model.
- `Reason { get; } -> string` — Why the chosen model is not used (`CreatureModelState.Refused`), "" otherwise.
- `State { get; } -> CreatureModelState` — Where the look stands.
- `Template { get; } -> Guid` — Its template's GUID.
- `TemplateName { get; } -> string` — The template's name, "" when unknown.
- `Variant { get; } -> string?` — The id of the `CreatureVariant` the server applied to it, null without one.

## CreatureModels `0.2.74` — Which model each living creature is drawn with, on the server and on every player's game.
- `static Available { get; } -> bool` — Whether a creature's model can be changed (or, on a dedicated server, chosen for the players).
- `const Capability = "visuals.creature_model" -> string` — The capability that says a creature's model can be changed on this build.
- `static TryGet(EntityId creature, out CreatureModelInfo info) -> bool` — The creature's look in this game, also for one nobody changed (then `CreatureModelInfo.Model` is its template's own).

## CreatureModelState `0.2.74` — Where a creature's look stands in this game.
enum: Own, Loading, Chosen, Refused

## CreatureModelStates `0.2.74` — Display names of `CreatureModelState` values.
- `static DisplayName(CreatureModelState state) -> string` — A readable name of `state`, never null or empty.
