// SPDX-License-Identifier: MIT
// gate: binder assets (the game's room for materials, docs/re/vfx.md 5.1; writes no game memory)
// gate: raw-function one detour, on the only code that gives out a material's place. Its continuation, no other call.
//
// A model whose material finds no place is not drawn, and the game says nothing. The failed material is given back in the
// same call of the model loader, so the tables never show it afterwards: it is seen here, right after the game's own code,
// or not at all. That code runs while models load. The detour copies what it left and who it was; a thread does the rest.
#include "assets.h"

#include "../../core/src/limits_watch.h"
#include "kiln_hook.hpp"
#include "material_places.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

namespace ka {
namespace {
using namespace places;

struct Refusal {
    uint32_t room;
    uint32_t capacity;
    Guid material;
};
struct Count {  // the loader's thread writes, the worker reads
    std::atomic<uint64_t> used{0}, peak{0}, capacity{0};
    void note(const Room& r) {
        used.store(r.used, std::memory_order_relaxed);
        const uint64_t most = std::max(r.used, r.peak);
        if (most > peak.load(std::memory_order_relaxed)) peak.store(most, std::memory_order_relaxed);
        capacity.store(r.capacity, std::memory_order_relaxed);
    }
};
constexpr size_t kMostWaiting = 1024;  // refusals between two passes; more of one second are not listed

kiln::RawHook g_take;
std::atomic<bool> g_odd{false};
Count g_pbr, g_lists;
std::mutex g_mu;  // the two below
std::vector<Refusal> g_refusals;
std::deque<std::string> g_notices;
std::mutex g_life_mu;
std::condition_variable g_wake;
bool g_exit = false;

void note(const Look& seen, const uint8_t* material) {
    if (seen.odd) return g_odd.store(true, std::memory_order_relaxed);
    if (!seen.type) return;
    if (seen.type == kPbr) g_pbr.note(seen.places);
    g_lists.note(seen.lists);
    if (!seen.refused && !seen.blurry) return;
    Refusal r{};
    r.room = seen.refused ? seen.type : kFeedback;
    r.capacity = static_cast<uint32_t>(seen.refused ? seen.places.capacity : seen.lists.capacity);
    std::memcpy(r.material.data(), material + kGuid, r.material.size());
    try {
        const std::lock_guard lock(g_mu);
        if (g_refusals.size() < kMostWaiting) g_refusals.push_back(r);  // reserved at install
    } catch (...) {
    }
}

uint64_t on_take(const uint8_t* system, const uint8_t* material) {
    const bool was_new = material[kState] == kNew;
    const uint64_t result = g_take.call<uint64_t>(system, material);
    if (was_new && !g_odd.load(std::memory_order_relaxed)) note(look(system, material), material);
    return result;
}

void watch(kiln::limits::Watch& w, const Count& c, uint64_t lost, uint64_t now_ms) {
    kiln::limits::WatchSample s;
    s.capacity = c.capacity.load(std::memory_order_relaxed);
    s.used = c.used.load(std::memory_order_relaxed);
    s.peak = c.peak.load(std::memory_order_relaxed);
    s.lost = lost;
    if (s.capacity) w.note({kiln::limits::watch_api(g_api), g_self}, 1, s, now_ms);
}

class Worker {
    Ledger ledger_;
    kiln::limits::Watch pbr_{"render.material.pbr", KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND};
    kiln::limits::Watch lists_{"render.feedback", KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND};
    bool odd_said_ = false;

public:
    void pass(uint64_t now_ms) {
        std::vector<Refusal> refusals;
        {
            const std::lock_guard lock(g_mu);
            if (!g_refusals.empty()) refusals.assign(g_refusals.begin(), g_refusals.end());
            g_refusals.clear();
        }
        struct Batch {
            uint32_t capacity = 0;
            std::vector<Guid> materials;
        };
        std::map<uint32_t, Batch> fresh;
        for (const auto& r : refusals)
            if (ledger_.fresh(r.room, r.material)) {
                auto& batch = fresh[r.room];
                batch.capacity = r.capacity;
                batch.materials.push_back(r.material);
            }
        for (const auto& [room, batch] : fresh) {
            bool others = false;
            const auto mods = store_material_mods(batch.materials, &others);
            ledger_.hit(room, batch.capacity, mods, others, now_ms);
        }
        for (const auto& notice : ledger_.due(now_ms)) {
            const std::string line = notice.line();  // whole: it can name many mods
            g_api->log(g_self, KILN_LOG_WARN, {line.data(), line.size()});
            const std::lock_guard lock(g_mu);
            g_notices.push_back(notice.wire());
        }
        watch(pbr_, g_pbr, ledger_.refused(kPbr), now_ms);
        watch(lists_, g_lists, ledger_.refused(kFeedback), now_ms);
        if (g_odd.load(std::memory_order_relaxed) && !std::exchange(odd_said_, true))
            LOGW("materials: the game's tables do not read as they should; its room for them is not watched any more");
    }
};

void run() {
    Worker worker;
    for (;;) {
        {
            std::unique_lock lock(g_life_mu);
            if (g_wake.wait_for(lock, std::chrono::seconds(1), [] { return g_exit; })) return;
        }
        try {
            worker.pass(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()));
        } catch (...) {  // the next second tries again
        }
    }
}

bool measured() {
    constexpr std::pair<const char*, size_t> fields[] = {
        {"assets/material.textures", kTextures},   {"assets/material.tables", kTables},
        {"assets/material.places", kPlaces},       {"assets/material.free", kFree},
        {"assets/material.state", kState},         {"assets/material.guid", kGuid},
        {"assets/material.place", kPlace},         {"assets/material.type", kType},
        {"assets/material.lists", kLists},         {"assets/material.list_count", kListCount},
        {"assets/material.indexes", kIndexes},     {"assets/material.array_count", kArrayCount},
        {"assets/material.array_capacity", kArrayCapacity},
        {"assets/feedback.lists", kFeedbackLists}, {"assets/feedback.free", kFeedbackFree},
        {"assets/feedback.pool", kFeedbackPool},   {"assets/feedback.peak", kPoolPeak},
    };
    for (const auto& [name, expected] : fields) {
        int64_t value = 0;
        if (g_api->constant(KilnStr{name, std::strlen(name)}, &value) != KILN_OK || value != static_cast<int64_t>(expected)) return false;
    }
    return true;
}
}  // namespace

void install_material_places() {
    constexpr char feature[] = "assets.material_places", symbol[] = "assets/MaterialPlaceTake";
    uintptr_t take = 0;
    if (!g_api->feature(KilnStr{feature, sizeof feature - 1}) || !measured() ||
        g_api->symbol(KilnStr{symbol, sizeof symbol - 1}, &take) != KILN_OK || !take) {
        LOGW("materials: Kiln does not know this build's tables; it cannot say when the game has no room for a model's materials");
        return;
    }
    try {
        g_refusals.reserve(kMostWaiting);
        std::thread(&run).detach();
    } catch (...) {
        LOGW("materials: no thread to watch the game's room for them");
        return;
    }
    if (!g_take.install(g_api, g_self, take, reinterpret_cast<void*>(&on_take), symbol)) {
        stop_material_places();
        LOGW("materials: %s; the game's room for them is not watched", g_take.error());
    }
}

void stop_material_places() {
    const std::lock_guard lock(g_life_mu);
    g_exit = true;
    g_wake.notify_all();
}

bool next_material_notice(size_t cap, std::string* text) {
    if (!g_take) return false;
    const std::lock_guard lock(g_mu);
    text->clear();
    if (g_notices.empty()) return true;
    *text = g_notices.front();
    if (text->size() < cap) g_notices.pop_front();
    return true;
}
}  // namespace ka
