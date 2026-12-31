// SPDX-License-Identifier: MIT
// Parts in mods' places (KilnVisualsApi.placed_part_defs / placed_parts / placed_part_state): body_places.cpp; the rules
// are in body_places_core.h.
#pragma once
#include <cstring>
#include <memory>
#include <vector>
#include "kiln_api.h"
#include "services/kiln_visuals.h"

namespace kpp {
class Loads;
}
struct KilnCapsApi;
struct KilnGameSlice;
struct KilnWorldApi;

namespace kpl {

void places_init(const KilnApi* api, KilnOwner owner);
// Reports visuals.body_places; on a player's game with everything there, follows the client world.
void places_ready(const KilnCapsApi* caps, const KilnWorldApi* world);
// Whether parts are drawn here (after places_ready): the stage also hides regions (body_regions.cpp).
bool places_drawn();
void places_retire(KilnOwner owner);
void places_unload();
KilnResult KILN_CALL wings(KilnOwner owner, const KilnVisualsWing* rows, uint32_t count);

// For the equipment hook (any thread): whether some character's parts hide body parts or raise fits, and the masks of one.
// places_caller first, with the resolve's return address: only the program Kiln draws the parts after takes their masks.
// The inventory's doll resolves the same character too; its parts are put on by preview_parts.cpp.
bool places_masks_wanted();
void places_caller(uintptr_t return_address);
bool places_masks(uint32_t entity, uint32_t* hides, uint32_t* fits, void* unused);
// The hook's answer: the slots only the character's parts hide in this step. The stage reads the masks without them.
void places_added(uint32_t entity, uint32_t slots, void* unused);

KilnResult KILN_CALL placed_part_defs(KilnOwner owner, const KilnVisualsPlacedPartDef* defs, uint32_t count,
                                      uint32_t row_size);
KilnResult KILN_CALL placed_parts(KilnOwner owner, uint32_t entity, const KilnVisualsPlacedPart* parts, uint32_t count,
                                  uint32_t row_size, const uint8_t* regions, uint32_t region_count);
KilnResult KILN_CALL placed_part_state(uint32_t entity, KilnVisualsPlacedPartState* out, uint32_t capacity, uint32_t* count);

// ---- the figure of the game's own character preview (preview_parts.cpp), on the thread the game updates it on ----
// kiln-game-value: not a game value: the number the figure goes by in its own list
constexpr uint32_t kPreviewCharacter = 1;
// Only model IDs cross from the prefix to Update. The item registry belongs to the producer.
// One entry at most per placed part in the plan, all resolved for the same blend.
struct PreviewItems {
    struct Entry { uint32_t item; uint8_t model[16]; };
    // kiln-game-value: not a game value: the placed list limit, checked against kMaxParts in body_places.cpp
    Entry entries[255];
    uint32_t count = 0, blend = 0;
    void copy_from(const PreviewItems& source) {
        count = source.count;
        blend = source.blend;
        std::memcpy(entries, source.entries, count * sizeof(Entry));
    }
};
void preview_items(const void* registry, uint32_t list, uint32_t blend, PreviewItems& out);
struct PreviewFigure {
    const void* preview = nullptr;    // the preview instance key (isolates concurrent previews, e.g. Inventory + UiCharacterPreview)
    const void* scene = nullptr;      // the preview's own RenderScene
    const PreviewItems* items = nullptr;  // borrowed only for preview_step
    uint32_t list = 0;                // whose parts it wears (placed_parts' entity); 0: none
    uint64_t sequence = 0;            // an editor list at the time the figure was named; 0 follows the world
    const void* transform = nullptr;  // WorldTransform, 16-byte aligned
    uint32_t pose = 0, hide = 0, worn_hide = 0, blend = 0;
    uint32_t handles[24]{};
    uint8_t models[24][16]{};
    uint32_t colors[3]{}, hair_gradient = 0, beard_gradient = 0;
};
struct PreviewMasks {
    uint32_t hides = 0, fits = 0;  // of the parts that are drawn now, for the next update
};
bool preview_worn(uint32_t list);
uint64_t preview_sequence(uint32_t list);
// The model an item has for these fits.
bool preview_model(const void* items, uint32_t item, uint32_t blend, uint8_t model[16]);
bool preview_step(const PreviewFigure& figure, kpp::Loads& loads, PreviewMasks* out);
// False while the renderer is unavailable. Retry on the next Update with a live scene.
bool preview_drop(const void* preview, const void* scene, kpp::Loads& loads, bool replacing = false);
bool preview_has();
uint32_t preview_gradient(const void* registry, uint32_t color);

// ---- strand handoff hooks (registered by strand_slots.cpp; zero link dependency from body_places.cpp) ----
class Runner;
struct StrandEntityRaw {
    uint32_t entity = 0;
    uintptr_t equipment = 0;
    uint32_t equipment_size = 0;
    const void* transform = nullptr;  // 56-byte RenderTransform.transform
    bool teleport = false;
    uintptr_t setup = 0;
    uint32_t setup_size = 0;
    void* renderer = nullptr;
    const void* gradients = nullptr;
    uint32_t handles_off = 0, last_models_off = 0, colors_off = 0, blend_off = 0, pose_off = 0;
    uint32_t hair_color_off = 0, beard_color_off = 0;
    const Runner* runner = nullptr;  // stage only, for matching placed models before copying appearance
    bool tracked = false;
    uint32_t matched_slots = 0;
    uint8_t models[24][16]{};  // same slots as PreviewFigure
};
struct StrandHooks {
    bool (*is_strand_set)(uint32_t set) = nullptr;
    bool (*stage_wanted)() = nullptr;
    void (*begin_slice)(KilnGameSlice* slice) = nullptr;
    bool (*match_entity)(StrandEntityRaw& raw) = nullptr;
    void (*collect_entity)(const StrandEntityRaw& raw) = nullptr;
    void (*finish_slice)(KilnGameSlice* slice, void* scene, void* renderer, void* models, int* makes_budget,
                         int max_makes) = nullptr;
    void (*on_stage_unhealthy)() = nullptr;
};
void set_strand_hooks(const StrandHooks* hooks);
// Separate figure-preview strand hooks (registered by strand_figure.cpp; kept disjoint from StrandHooks for clean merges).
struct PreviewPlacedRef {
    uint32_t place = 0;
    uint32_t handle = 0;
    uint8_t model[16]{};
    uint32_t color[3]{};
    uint32_t gradient = 0;
    int visible = -1;
};
struct FigureStrandHooks {
    uint32_t (*preview_pose_for)(const void* scene, uint32_t set, uint32_t base_pose) = nullptr;
};
void set_figure_strand_hooks(const FigureStrandHooks* hooks);
void preview_placed_drawn(const void* preview, const void* renderer, std::vector<PreviewPlacedRef>& out);
void wake_stage();
bool stage_healthy();
bool layout_resolved();
bool has_last_models();
bool may_restore_slot(uint64_t session, uint32_t entity, uint32_t slot, uint32_t handle);

}  // namespace kpl
