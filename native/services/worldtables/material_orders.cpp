// SPDX-License-Identifier: MIT
// gate: binder materials (keeps the build menu's Last Used and Favorites orders inside the 64 places the game and the character's save have)
// gate: raw-function the two return addresses that tell Last Used from Favorites; the hook itself is ui.materialOrderInsert of gameFunctions
#include "material_orders.h"

#include <atomic>
#include <cstdio>
#include <cstring>

#include "game_functions/ui.g.h"

namespace kwt::material_orders {
namespace {
namespace gf = kiln::gate::functions;

const KilnApi* g_api = nullptr;
KilnOwner g_owner = 0;
// The two places the insert returns to (sigdb ui/MaterialUsedInsertReturn, ui/MaterialFavoriteInsertReturn): which order it is.
uintptr_t g_used = 0, g_favorite = 0;
std::atomic<bool> g_told_used{false}, g_told_favorite{false};
KilnHandle g_sub = 0;

KilnStr ks(const char* s) noexcept { return KilnStr{s, std::strlen(s)}; }

void tell_once(std::atomic<bool>& told, const char* line, uint64_t room) noexcept {
    if (told.exchange(true, std::memory_order_acq_rel)) return;
    char buf[224];
    std::snprintf(buf, sizeof buf, line, static_cast<unsigned long long>(room));
    g_api->log(g_owner, KILN_LOG_INFO, ks(buf));
}

void on_insert(gf::ui::materialOrderInsert::BeforeEvent& ev) noexcept {
    if (ev.cancelled() || !ev.list) return;
    const uintptr_t from = ev.caller();
    if (from != g_used && from != g_favorite) return;
    auto& list = *static_cast<List*>(ev.list);
    switch (step(list, from == g_favorite ? Order::Favorites : Order::LastUsed)) {
        case Step::Insert: return;
        case Step::DropOldest:
            // The id is not in the list: the game took it out before this call. Its insert moves the rest one place down.
            list.count = list.capacity - 1;
            tell_once(g_told_used, "worldtables: the build menu's Last Used list holds %llu materials of a kind: the one used longest ago makes room for the new one", list.capacity);
            return;
        case Step::Refuse:
            ev.cancel(nullptr);  // the caller does not read it
            tell_once(g_told_favorite, "worldtables: the build menu holds %llu favorite materials of a kind: one more was not added. Take one off the list first", list.capacity);
            return;
    }
}
}  // namespace

bool arm(const KilnApi* api, KilnOwner owner, std::string* why) {
    if (g_sub) return true;
    const KilnGateFunctionsApi* gate = gf::bound() ? gf::bound() : gf::bind_from(api);
    if (!gate) {
        *why = "kiln.gate.functions is unavailable";
        return false;
    }
    uintptr_t used = 0, favorite = 0;
    if (!api->feature(ks("ui.material_orders")) || api->symbol(ks("ui/MaterialUsedInsertReturn"), &used) != KILN_OK || !used ||
        api->symbol(ks("ui/MaterialFavoriteInsertReturn"), &favorite) != KILN_OK || !favorite || used == favorite) {
        *why = "the game's Last Used and Favorites lists were not recognized on this build";
        return false;
    }
    g_api = api;
    g_owner = owner;
    g_used = used;
    g_favorite = favorite;
    auto sub = gf::ui::materialOrderInsert::before(gate, owner, &on_insert, 0, 0, "worldtables/MaterialOrders");
    if (!sub.ok()) {
        *why = "the hook on the game's Last Used and Favorites lists could not be set";
        return false;
    }
    g_sub = sub.detach();
    return true;
}

}  // namespace kwt::material_orders
