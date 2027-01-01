// SPDX-License-Identifier: MIT
// The real detour, its worker and the real limits engine over a copy of the game's tables. The game's function is played by
// `take`, step by step as the client's code does it (docs/re/vfx.md 5.1). No game.
#include "../material_places.cpp"

#include "limits_watch_check.h"

#include <cstdarg>
#include <map>

namespace ka {
const KilnApi* g_api = nullptr;
KilnOwner g_self = watchtest::kOwner;
void logf(int level, const char* fmt, ...);

std::map<Guid, std::pair<std::string, bool>> g_whose;  // material -> mod, or the game's too
std::set<std::string> store_material_mods(const std::vector<Guid>& materials, bool* others) {
    std::set<std::string> out;
    for (const auto& m : materials) {
        const auto& [mod, game] = g_whose.at(m);
        if (!mod.empty()) out.insert(mod);
        *others = *others || game;
    }
    return out;
}
}  // namespace ka

using namespace ka;
using namespace ka::places;

namespace {
std::vector<std::string> g_log;
std::map<std::string, int64_t> g_constants;
bool g_feature = true;

template <class T>
void put(uint8_t* at, T v) {
    std::memcpy(at, &v, sizeof v);
}

struct Game {
    std::vector<uint8_t> system = std::vector<uint8_t>(0x5d0), textures = std::vector<uint8_t>(0x1200);
    std::array<std::vector<uint32_t>, kTypes> free;
    std::vector<uint32_t> lists;
    static inline Game* now = nullptr;
    bool data_there = true;
    static inline int calls = 0;

    void fill(uint8_t* array, std::vector<uint32_t>& items, uint32_t capacity) {
        items.resize(capacity);
        for (uint32_t i = 0; i < capacity; ++i) items[i] = capacity - 1 - i;
        put(array, items.data());
        put(array + 8, uint64_t{capacity});
        put(array + 16, uint64_t{capacity});
    }
    Game(uint32_t pbr, uint32_t sky, uint32_t feedback) {
        now = this;
        put(system.data() + kTextures, textures.data());
        fill(system.data() + kPlaces + kPbr * kTableBytes, free[kPbr], pbr);
        put(system.data() + kTables + kPbr * kTableBytes, uint64_t{1});
        fill(system.data() + kPlaces + 10 * kTableBytes, free[10], sky);
        put(system.data() + kTables + 10 * kTableBytes, uint64_t{1});
        fill(textures.data() + kFeedbackLists, lists, feedback);
    }
    uint32_t pop(uint8_t* array) {
        const auto count = get<uint64_t>(array + 8);
        if (!count) return 0;
        put(array + 8, count - 1);
        return get<uint32_t>(get<uint8_t*>(array) + (count - 1) * 4) + 1;
    }
};

struct Material {
    std::array<uint8_t, 0xa8> bytes{};
    explicit Material(uint8_t id, uint8_t type = kPbr, uint32_t lists = 2) {
        bytes[kGuid] = id;
        bytes[0xa0] = type;
        put(bytes.data() + 0x9c, lists);
    }
    Guid guid() const {
        Guid g;
        std::memcpy(g.data(), bytes.data() + kGuid, 16);
        return g;
    }
};

uint64_t take(uint8_t* system, uint8_t* m) {
    ++Game::calls;
    if (m[kState] != kNew) return 0;
    if (!Game::now->data_there) return 0;
    const uint8_t type = m[0xa0];
    uint8_t* table = system + type * kTableBytes;
    if (!get<uint64_t>(table + kTables)) return m[kState] = kFailed, 0;
    m[kType] = type;
    const uint32_t place = Game::now->pop(table + kPlaces);
    if (!place) return m[kState] = kFailed, 0;
    put(m + kPlace, place);
    put(m + kLists, m + kListCount + 8);
    const auto lists = get<uint32_t>(m + 0x9c);
    put(m + kListCount, uint64_t{lists});
    for (uint32_t i = 0; i < lists; ++i) put(m + kListCount + 8 + i * 4, Game::now->pop(Game::now->textures.data() + kFeedbackLists));
    m[kState] = 1;
    return 0;
}

KilnHooksApi hooks_table() {
    KilnHooksApi h{};
    h.header = {sizeof h, 2};
    h.raw_detour = [](KilnOwner, uintptr_t target, const KilnHookOrder*, void*, void** original, KilnHandle* handle) -> KilnResult {
        *original = reinterpret_cast<void*>(target);
        *handle = 1;
        return KILN_OK;
    };
    h.revoke = [](KilnHandle) -> KilnResult { return KILN_OK; };
    return h;
}
KilnHooksApi g_hooks = hooks_table();

KilnApi core_table() {
    KilnApi a{};
    a.size = sizeof a;
    a.log = [](KilnOwner, int32_t, KilnStr text) { g_log.emplace_back(text.ptr, text.len); };
    a.feature = [](KilnStr) { return g_feature; };
    a.symbol = [](KilnStr, uintptr_t* out) -> KilnResult { return *out = reinterpret_cast<uintptr_t>(&take), KILN_OK; };
    a.constant = [](KilnStr name, int64_t* out) -> KilnResult {
        const auto it = g_constants.find(std::string(name.ptr, name.len));
        return it == g_constants.end() ? KILN_ERR_NOT_FOUND : (*out = it->second, KILN_OK);
    };
    a.service = [](KilnStr name, uint32_t) -> const void* {
        const std::string n(name.ptr, name.len);
        if (n == KILN_HOOKS_SERVICE) return &g_hooks;
        return n == KILN_LIMITS_INTERNAL_SERVICE && watchtest::Host::now ? &watchtest::Host::now->api : nullptr;
    };
    return a;
}
KilnApi g_core = core_table();

std::string notice(size_t cap = 4096) {
    std::string text;
    CHECK(next_material_notice(cap, &text));
    return text;
}

void looks() {
    Game game(2, 1, 3);
    Material a(1), b(2), c(3), cloud(4, 2), waits(5);
    take(game.system.data(), a.bytes.data());
    auto seen = look(game.system.data(), a.bytes.data());
    CHECK(!seen.odd && !seen.refused && !seen.blurry && seen.places.used == 1 && seen.places.capacity == 2 && seen.lists.used == 2);
    take(game.system.data(), b.bytes.data());  // the last place, and one list for two
    seen = look(game.system.data(), b.bytes.data());
    CHECK(!seen.odd && !seen.refused && seen.blurry && seen.places.used == 2 && seen.lists.used == 3);
    take(game.system.data(), c.bytes.data());
    seen = look(game.system.data(), c.bytes.data());
    CHECK(!seen.odd && seen.refused && !seen.blurry && seen.type == kPbr);
    take(game.system.data(), cloud.bytes.data());  // a type without a table fails for another reason
    CHECK(cloud.bytes[kState] == kFailed && !look(game.system.data(), cloud.bytes.data()).type);
    game.data_there = false;
    take(game.system.data(), waits.bytes.data());
    CHECK(!look(game.system.data(), waits.bytes.data()).type && !look(game.system.data(), waits.bytes.data()).odd);
    // what does not fit together is no refusal
    Material wrong(6);
    wrong.bytes[kState] = kFailed, wrong.bytes[kType] = 10;  // a failed sky material without a place while one is free
    CHECK(look(game.system.data(), wrong.bytes.data()).odd);
    wrong.bytes[kType] = kTypes;
    CHECK(look(game.system.data(), wrong.bytes.data()).odd);
    wrong.bytes[kType] = kPbr, wrong.bytes[kState] = kFailed + 1;
    CHECK(look(game.system.data(), wrong.bytes.data()).odd);
    put(game.system.data() + kFree + kPbr * kTableBytes, uint64_t{3});  // more free than there are
    CHECK(look(game.system.data(), a.bytes.data()).odd);
}

void words() {
    Ledger l;
    const Guid one{1};
    CHECK(l.fresh(kPbr, one) && !l.fresh(kPbr, one) && l.fresh(kFeedback, one) && l.refused(kPbr) == 1);
    l.hit(kPbr, 4096, {"b", "a"}, true, 1000);
    CHECK(l.waits() && l.due(1000).empty());
    l.hit(kPbr, 4096, {"c", "a"}, false, 2500);  // the same moment: one notice
    auto said = l.due(3000);
    CHECK(said.size() == 1 && !l.waits() && said[0].wire() == "models\nfirst\nothers\na\nb\nc");
    CHECK(said[0].line() == "materials: the game's room for 4096 PBR materials is full, so some models are not drawn. Hit: a, b, c, "
                            "and models of the game or of a mod that changes the game's files");
    l.hit(kPbr, 4096, {"a", "b"}, true, 5000);  // nobody new
    CHECK(!l.waits());
    l.hit(kPbr, 4096, {"d"}, false, 6000);  // later mods: at most once a minute
    l.hit(kPbr, 4096, {"e"}, false, 40'000);
    CHECK(l.due(62'999).empty());
    said = l.due(63'000);
    CHECK(said.size() == 1 && said[0].wire() == "models\nmore\n\nd\ne" &&
          said[0].line() == "materials: the game's room for PBR materials is still too small. Also hit: d, e");
    l.hit(kFeedback, 4095, {}, true, 100'000);
    said = l.due(200'000);
    CHECK(said.size() == 1 && said[0].wire() == "textures\nfirst\nothers");
    CHECK(said[0].line().starts_with("materials: the game's room for 4095 texture feedback lists is full, so some textures stay blurry. Hit: models of the game"));
    l.hit(10, 128, {}, false, 300'000);  // nobody it can name: still said once
    said = l.due(400'000);
    CHECK(said.size() == 1 && said[0].line() == "materials: the game's room for 128 sky materials is full, so some models are not drawn");
}

void session() {
    watchtest::Host host;
    Worker worker;
    Game game(3, 1, 7);
    Material a(1), b(2), c(3), d(4), e(5), again(4);
    g_whose = {{d.guid(), {"castle", false}}, {e.guid(), {"", true}}, {c.guid(), {"birds", false}}};
    auto load = [&](Material& m) { return on_take(game.system.data(), m.bytes.data()); };
    game.data_there = false;
    load(a), load(a);  // waits for its data
    worker.pass(1000);
    CHECK(host.files == 0 && g_log.empty() && notice().empty());
    game.data_there = true;
    load(a), load(b);
    const auto tables = game.system;
    load(a);  // loaded: nothing of it is looked at again
    CHECK(tables == game.system);
    worker.pass(2000);
    CHECK(host.has("\"peakUsed\":2") && host.has("render.material.pbr") && host.has("render.feedback") && g_log.empty() && notice().empty());
    load(c);  // the last place, 7 lists for 6: all fine
    CHECK(get<uint64_t>(game.textures.data() + kFeedbackFree) == 1);
    load(d), load(e), load(again);  // no place
    worker.pass(3000);
    CHECK(g_log.empty() && notice().empty());  // gathers
    worker.pass(5000);
    CHECK(g_log.size() == 1 && g_log[0].starts_with("materials: the game's room for 3 PBR materials is full, so some models are not drawn. Hit: castle, and"));
    CHECK(notice(5) == "models\nfirst\nothers\ncastle");  // too long for the caller: kept
    CHECK(notice() == "models\nfirst\nothers\ncastle" && notice().empty());
    CHECK(host.has("\"peakUsed\":3") && host.has("it had no room") && host.refused == 0);
    CHECK(host.has("\"requestedAdd\":2"));  // two materials, one of them asked for twice
    // a place comes free, and the material's second list is missing
    put(game.system.data() + kFree + kPbr * kTableBytes, uint64_t{1});
    Material f(3);
    load(f);
    CHECK(f.bytes[kState] == 1 && !get<uint32_t>(f.bytes.data() + kListCount + 12));
    worker.pass(80'000), worker.pass(83'000);
    CHECK(g_log.size() == 2 && g_log[1] == "materials: the game's room for 7 texture feedback lists is full, so some textures stay blurry. Hit: birds");
    CHECK(notice() == "textures\nfirst\n\nbirds");
    // tables that stop making sense: one line, and no more looks
    put(game.system.data() + kFree + kPbr * kTableBytes, uint64_t{2});
    put(game.system.data() + kPlaces + kArrayCapacity + kPbr * kTableBytes, uint64_t{1});
    Material g(7), h(8);
    load(g), load(h);
    worker.pass(200'000), worker.pass(201'000);
    CHECK(g_log.size() == 3 && g_log[2].find("not watched any more") != std::string::npos);
    CHECK(Game::calls > 0);
}
}  // namespace

void ka::logf(int, const char* fmt, ...) {
    char text[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    g_log.emplace_back(text);
}

int main() {
    std::string text;
    CHECK(!next_material_notice(100, &text));  // not watched: Kiln.Ui stops asking
    looks();
    words();
    g_api = &g_core;
    g_constants = {{"assets/material.textures", kTextures}, {"assets/material.tables", kTables}, {"assets/material.places", kPlaces},
                   {"assets/material.free", kFree}, {"assets/material.state", kState}, {"assets/material.guid", kGuid},
                   {"assets/material.place", kPlace}, {"assets/material.type", kType}, {"assets/material.lists", kLists},
                   {"assets/material.list_count", kListCount}, {"assets/material.indexes", kIndexes},
                   {"assets/material.array_count", kArrayCount}, {"assets/material.array_capacity", kArrayCapacity},
                   {"assets/feedback.lists", kFeedbackLists}, {"assets/feedback.pool", kFeedbackPool},
                   {"assets/feedback.peak", kPoolPeak}};
    install_material_places();  // one value of this build is not known
    g_constants["assets/feedback.free"] = kFeedbackFree + 8;  // ... or another one
    install_material_places();
    g_feature = false;
    g_constants["assets/feedback.free"] = kFeedbackFree;
    install_material_places();
    CHECK(!g_take && g_log.size() == 3 && g_log[0] == g_log[2] && !next_material_notice(100, &text));
    g_log.clear();
    g_feature = true;
    stop_material_places();  // the test runs the passes itself
    install_material_places();
    CHECK(static_cast<bool>(g_take) && g_log.empty());
    session();
    std::printf("PASS material places: refusals, peaks and notices (%d checks)\n", g_checks);
}
