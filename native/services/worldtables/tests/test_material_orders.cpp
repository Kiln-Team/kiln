// SPDX-License-Identifier: MIT
// The build menu's Last Used and Favorites orders (material_orders.cpp, kiln#538): the production hook on a copy of the
// game's own list code (client 27410447: insert 0x412570, remove 0x4118a0, use 0x4124a0, favorite 0x412ec0, load 0x3a7590).
// Without the hook the copy stops at the 65th id as the game does.
#include "../material_orders.cpp"

#include <algorithm>
#include <cassert>
#include <numeric>
#include <random>
#include <vector>

namespace kwt::material_orders {
namespace {

constexpr uint64_t kRoom = 64;
constexpr uintptr_t kUsedRet = 0x412542, kFavoriteRet = 0x412f54;
struct GameStopped {};  // "No allocator set in BaseDynamicArray"

KilnGameFuncFn g_fn = nullptr;
void* g_user = nullptr;
bool g_feature = true, g_gate = true;
int g_lines = 0;

// What the game keeps per kind: the list with its 64 places behind it. `guard` shows a write past them.
struct GameList {
    List head{ids, 0, kRoom};
    uint32_t ids[kRoom]{};
    uint32_t guard = 0xfeedbeef;
    GameList() = default;
    GameList(const GameList&) = delete;
    std::vector<uint32_t> all() const { return {head.items, head.items + head.count}; }
};

uint32_t* game_insert(List* list, uint64_t index, const uint32_t* id) {
    if (index > list->count) return nullptr;
    if (list->count + 1 > list->capacity) throw GameStopped{};
    std::memmove(list->items + index + 1, list->items + index, (list->count - index) * 4);
    list->items[index] = *id;
    ++list->count;
    return list->items + index;
}
// kiln.gate.functions around it, as the game's two functions call it.
uint32_t* hooked_insert(List* list, uint64_t index, const uint32_t* id, uintptr_t from) {
    KilnCallFrame frame{};
    frame.gpr[0] = reinterpret_cast<uintptr_t>(list);
    frame.gpr[1] = index;
    frame.gpr[2] = reinterpret_cast<uintptr_t>(id);
    KilnGameFuncCall call{};
    call.size = sizeof call;
    call.func_id = gf::ui::materialOrderInsert::kStableId;
    call.frame = &frame;
    call.caller = from;
    if (g_fn) g_fn(&call, g_user);
    if (call.flags & KILN_GF_CALL_CANCELLED) return reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(frame.rax));
    return game_insert(list, index, id);
}
bool game_remove(List* list, uint32_t id) {
    for (uint64_t i = 0; i < list->count; ++i) {
        if (list->items[i] != id) continue;
        std::memmove(list->items + i, list->items + i + 1, (list->count - i - 1) * 4);
        --list->count;
        return true;
    }
    return false;
}
void game_use(GameList& list, uint32_t id) {
    game_remove(&list.head, id);
    hooked_insert(&list.head, 0, &id, kUsedRet);
}
void game_favorite(GameList& list, uint32_t id) {
    if (!game_remove(&list.head, id)) hooked_insert(&list.head, 0, &id, kFavoriteRet);
}
// The character's save into the same 64 places.
void game_load(GameList& list, const std::vector<uint32_t>& saved) {
    if (saved.size() > list.head.capacity) throw GameStopped{};
    std::copy(saved.begin(), saved.end(), list.head.items);
    list.head.count = saved.size();
}

KilnApi fake_api() {
    KilnApi api{};
    api.service = +[](KilnStr, uint32_t) -> const void* { return nullptr; };
    api.log = +[](KilnOwner, int32_t level, KilnStr line) {
        assert(level == KILN_LOG_INFO && line.len > 40 && std::string(line.ptr, line.len).find(" 64 ") != std::string::npos);
        ++g_lines;
    };
    api.feature = +[](KilnStr name) -> bool {
        assert(std::string(name.ptr, name.len) == "ui.material_orders");
        return g_feature;
    };
    api.symbol = +[](KilnStr name, uintptr_t* out) -> KilnResult {
        const std::string s(name.ptr, name.len);
        *out = s == "ui/MaterialUsedInsertReturn" ? kUsedRet : s == "ui/MaterialFavoriteInsertReturn" ? kFavoriteRet : 0;
        return *out ? KILN_OK : KILN_ERR_NOT_FOUND;
    };
    return api;
}

std::vector<uint32_t> first(size_t n, uint32_t from = 1000) {
    std::vector<uint32_t> v(n);
    std::iota(v.begin(), v.end(), from);
    return v;
}
bool stops(auto&& what) {
    try {
        what();
        return false;
    } catch (GameStopped) {
        return true;
    }
}

// What the report was: the 65th id stops the game, in either kind of list.
void without_the_hook() {
    assert(!g_fn);
    GameList used, favorites;
    for (uint32_t id : first(kRoom)) game_use(used, id), game_favorite(favorites, id);
    assert(stops([&] { game_use(used, 7); }));
    assert(stops([&] { game_favorite(favorites, 7); }));
}

void last_used() {
    GameList list;
    for (uint32_t id : first(kRoom)) game_use(list, id);
    assert(list.head.count == kRoom && g_lines == 0);
    const auto full = list.all();
    // Already in the full list: it moves to the front and nothing is dropped.
    for (uint32_t id : {full[0], full[20], full[63]}) {
        auto want = list.all();
        want.erase(std::find(want.begin(), want.end(), id));
        want.insert(want.begin(), id);
        game_use(list, id);
        assert(list.all() == want && g_lines == 0);
    }
    // Not in it: the oldest goes, the rest stays in order.
    for (uint32_t id = 1; id <= 200; ++id) {
        auto want = list.all();
        want.pop_back();
        want.insert(want.begin(), id);
        game_use(list, id);
        assert(list.all() == want && list.head.capacity == kRoom && list.guard == 0xfeedbeef);
    }
    assert(g_lines == 1);  // one line a session
    // The save takes the list, and the game reads it back with and without Kiln.
    GameList again;
    game_load(again, list.all());
    assert(again.all() == list.all());
    game_use(again, 5000);
    assert(again.head.count == kRoom && again.ids[0] == 5000);
    assert(stops([&] { game_load(again, first(kRoom + 1)); }));
}

void favorites() {
    g_lines = 0;
    GameList list;
    for (uint32_t id : first(kRoom)) game_favorite(list, id);
    const auto full = list.all();
    for (uint32_t id : {1u, 2u}) game_favorite(list, id);
    assert(list.all() == full && list.guard == 0xfeedbeef && g_lines == 1);
    // Taking one off works on a full list, and then there is room for another.
    game_favorite(list, full[10]);
    assert(list.head.count == kRoom - 1);
    game_favorite(list, 1);
    assert(list.head.count == kRoom && list.ids[0] == 1);
    GameList again;
    game_load(again, list.all());
    assert(again.all() == list.all());
}

// With room in the list the hook changes nothing: the same steps with and without it leave the same bytes.
void same_as_the_game_below_64() {
    g_lines = 0;
    KilnGameFuncFn const hook = g_fn;
    std::mt19937 random(538);
    GameList with[6], without[6];
    for (int step = 0; step < 20000; ++step) {
        const size_t k = random() % 6;  // walls, roofs, terrain last used, then their favorites
        const uint32_t id = 1000 + random() % kRoom;
        const auto act = k < 3 ? &game_use : &game_favorite;
        g_fn = hook, act(with[k], id);
        g_fn = nullptr, act(without[k], id);
        assert(with[k].head.count == without[k].head.count && !std::memcmp(with[k].ids, without[k].ids, sizeof with[k].ids));
    }
    g_fn = hook;
    assert(g_lines == 0);
}

// Another caller, a call an earlier hook cancelled, and a list without places stay as they are.
void leaves_others_alone() {
    GameList list;
    for (uint32_t id : first(kRoom)) game_use(list, id);
    uint32_t id = 7;
    assert(stops([&] { hooked_insert(&list.head, 0, &id, 0x1234); }));
    assert(list.head.count == kRoom);
    KilnCallFrame frame{};
    frame.gpr[0] = reinterpret_cast<uintptr_t>(&list.head);
    KilnGameFuncCall call{};
    call.frame = &frame;
    call.caller = kUsedRet;
    call.flags = KILN_GF_CALL_CANCELLED;
    g_fn(&call, g_user);
    assert(list.head.count == kRoom);
    assert(step(List{nullptr, 0, 0}, Order::LastUsed) == Step::Insert && step(List{nullptr, 0, 0}, Order::Favorites) == Step::Insert);
}

void run() {
    KilnGateFunctionsApi gate{};
    gate.header = {sizeof gate, KILN_GATE_FUNCTIONS_VERSION};
    gate.subscribe = +[](KilnOwner, const KilnGameFuncSubDesc* d, KilnGameFuncFn fn, void* user, KilnHandle* out) -> KilnResult {
        assert(d->func_id == gf::ui::materialOrderInsert::kStableId && !g_fn);
        if (!g_gate) return KILN_ERR_UNAVAILABLE;
        g_fn = fn, g_user = user, *out = 1;
        return KILN_OK;
    };
    gate.unsubscribe = +[](KilnHandle) -> KilnResult { return KILN_OK; };
    const KilnApi api = fake_api();
    std::string why;
    assert(!arm(&api, 1, &why) && why.find("kiln.gate.functions") != std::string::npos);
    gf::bind(&gate);
    g_feature = false;
    assert(!arm(&api, 1, &why) && why.find("not recognized") != std::string::npos);
    g_feature = true, g_gate = false;
    assert(!arm(&api, 1, &why) && why.find("could not be set") != std::string::npos);
    without_the_hook();
    g_gate = true;
    assert(arm(&api, 1, &why) && g_fn && arm(&api, 1, &why));
    last_used();
    favorites();
    same_as_the_game_below_64();
    leaves_others_alone();
    gf::bind(nullptr);
    std::puts("material orders: the 65th material, favorites, saves and the game's own steps passed");
}
}  // namespace
}  // namespace kwt::material_orders

int main() { kwt::material_orders::run(); }
