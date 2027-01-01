// SPDX-License-Identifier: MIT
// gate: binder assets (the renderer's streamed texture rows, docs/re/texture-shapes.md)
// gate: raw-function the sorted boot list and the shape insertion's continuation. No calls into the renderer elsewhere.
#include "assets.h"

#include "../../core/src/hooks_protect_internal.h"
#include "../../core/src/limits_watch.h"
#include "kiln_hook.hpp"
#include "stream_shapes.h"

namespace ka {
namespace {
using namespace shapes;

kiln::RawHook g_add;
kiln::MidHook2 g_list;
Rows g_rows;  // set at service install, and once more by stream_room.cpp before the renderer makes them
// The allocation of the rows: where its number is, the game's bytes there, and Kiln's change of them.
struct RowSite {
    uintptr_t at = 0;
    std::array<uint8_t, 5> game{};
    KilnHandle handle = 0;
} g_row_site;

KilnStr str(const char* s) { return {s, std::strlen(s)}; }
bool measured(const char* name, int64_t expected) {
    int64_t value = 0;
    return g_api->constant(str(name), &value) == KILN_OK && value == expected;
}
bool resolve(const char* name, uintptr_t& address) {
    return g_api->symbol(str(name), &address) == KILN_OK && address;
}

// For `kiln limits`: the renderer's two tables as this list fills them. The game's own part is what no mod is known for.
void report(const Census& totals, uint32_t places) {
    const auto* limits = kiln::limits::watch_api(g_api);
    if (!limits) return;
    const auto observe = [&](const char* key, uint64_t stock, uint64_t room, uint64_t used, const std::map<std::string, uint32_t>& mods) {
        std::vector<KilnLimitContribution> by;
        KilnLimitObserve o{};
        for (const auto& [mod, n] : mods) {
            by.push_back({{mod.data(), mod.size()}, n, KILN_LIMIT_CONTRIB_MOD, 0});
            o.kiln_used += n;
        }
        o.size = sizeof o;
        o.owner = g_self;
        o.key = str(key);
        o.scope = {KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND, 1, 0};  // one renderer from the start to the exit
        o.readiness = KILN_CAPACITY_VALID;
        o.stock_capacity = stock;
        o.effective_capacity = room;
        o.game_used = used > o.kiln_used ? used - o.kiln_used : 0;
        o.contributions = by.data();
        o.contribution_count = by.size();
        o.phase = str("renderer start");
        (void)limits->observe(&o, nullptr);
    };
    // One more than fit is where the count stops.
    observe("render.stream.hashes", usable_textures(), usable_textures(places), std::min(totals.textures, usable_textures(places)), totals.added);
    std::map<std::string, uint32_t> shapes;
    for (const auto& [_, mod] : totals.owners)
        if (!mod.empty()) ++shapes[mod];
    observe("render.stream.shapes", kPage, g_rows.wide ? g_rows.count : kPage, totals.owners.size(), shapes);
}

// One pass over the pointers the renderer just sorted. No KFC reads, reflection, decoding or
// changes to descriptors. This hook stands alone so a build without the repair still gets the warning.
void on_list(KilnRegisters& r) {
    try {
        if (r.rax > (1u << 20) || (r.rax && !r.rbx)) {
            LOGW("streamed texture shapes: cannot count this client's texture list, %u rows", g_rows.wide ? g_rows.count : kPage);
            return;
        }
        const auto mods = store_shape_sources();
        const auto source = [&](const Hash& h, const uint8_t* p) -> std::string {
            const auto blob = mods.blobs.find({h[0], h[1], h[2], h[3]});
            if (blob != mods.blobs.end()) return blob->second;
            const auto address = reinterpret_cast<uintptr_t>(p);
            auto it = mods.resources.upper_bound(address);
            if (it == mods.resources.begin()) return {};
            --it;
            return address - it->first < it->second.bytes ? it->second.mod : std::string{};
        };
        const uint32_t places = stream_places();
        Census totals(places);
        const auto* list = reinterpret_cast<const uint8_t* const*>(r.rbx);
        for (size_t i = 0; i < r.rax; ++i) totals.note(list[i], source);
        const std::string line = totals.line(g_rows);
        g_api->log(g_self, (g_rows.wide && !totals.saturated()) ? KILN_LOG_INFO : KILN_LOG_WARN, {line.data(), line.size()});
        report(totals, places);
    } catch (...) {
        LOGW("streamed texture shapes: count unavailable, %u rows", g_rows.wide ? g_rows.count : kPage);
    }
}

uint8_t on_add(uint8_t* table, void* device, uint8_t* texture) {
    return insert(table, texture, g_rows, [&](uint8_t* view) { return g_add.call<uint8_t>(view, device, texture); });
}

// Patches apply only to these exact instructions. Changing MOVZX byte to MOVZX word
// preserves its length, register, addressing form and flags. The only other edit is the
// size of the game's own allocation. Its allocator and destruction path stay paired.
struct Edit {
    const char* name;
    size_t size;
    std::array<uint8_t, 9> before{};
    uintptr_t at = 0;
    KilnHandle handle = 0;
};

const KilnHooksInternalApi* code_writer() {
    const auto* writer = static_cast<const KilnHooksInternalApi*>(g_api->service(str(KILN_HOOKS_INTERNAL_SERVICE), 2));
    return writer && writer->header.size >= offsetof(KilnHooksInternalApi, unpatch_code) + sizeof writer->unpatch_code &&
                   writer->patch_code && writer->unpatch_code
               ? writer
               : nullptr;
}
bool put_rows(const KilnHooksInternalApi* writer, uint32_t rows) {
    auto bytes = g_row_site.game;
    const uint32_t allocation = row_bytes(rows) + sizeof(Page);
    std::memcpy(bytes.data() + 1, &allocation, sizeof allocation);
    return writer->patch_code(g_self, g_row_site.at, bytes.data(), bytes.size(), &g_row_site.handle) == KILN_OK;
}

bool expand() {
    if (!g_api->feature(str("assets.stream_shapes")) || !g_api->feature(str("qualified/assets.stream_shapes"))) return false;
    if (!measured("assets/shape.header", kHeader) || !measured("assets/shape.rows", kRows) ||
        !measured("assets/shape.bits", kBits) || !measured("assets/shape.count", kCount) ||
        !measured("assets/shape.stride", kStride) || !measured("assets/shape.page", kPage) ||
        !measured("assets/shape.slots", kTextures)) return false;
    const auto* hooks = kiln::hooks_v2(g_api);
    const auto* writer = code_writer();
    if (!hooks || !hooks->read || hooks->header.size < offsetof(KilnHooksApi, read_original) + sizeof hooks->read_original ||
        !hooks->read_original || !writer) return false;

    Edit edits[] = {
        {"assets/ShapeRowAllocation", 5},
        {"assets/ShapeReadCurrent", 9},
        {"assets/ShapeReadQueue", 9},
        {"assets/ShapeReadLevel", 8},
        {"assets/ShapeReadPending", 9},
        {"assets/ShapeReadNext", 9},
        {"assets/ShapeReadLower", 8},
        {"assets/ShapeReadUpper", 8},
        {"assets/ShapeReadRequest", 7},
        {"assets/ShapeReadRetry", 7},
    };
    for (auto& e : edits) {
        std::array<uint8_t, 9> live{};
        if (!resolve(e.name, e.at) || hooks->read_original(e.at, e.before.data(), e.size) != KILN_OK ||
            hooks->read(e.at, live.data(), e.size) != KILN_OK || live != e.before) return false;
        // The only wildcards inside these instructions are the operands we replace.
        if (&e == edits) {
            uint32_t bytes = 0;
            std::memcpy(&bytes, live.data() + 1, sizeof bytes);
            if (live[0] != 0xba || bytes != kPage * kStride) return false;
        } else if (live[live[0] == 0x0f ? 1 : 2] != 0xb6 || live[e.size - 4] != 0xd5) {
            return false;
        }
    }
    uintptr_t add = 0;
    if (!resolve("assets/StreamShapeAdd", add) ||
        !g_add.install(g_api, g_self, add, reinterpret_cast<void*>(&on_add), "assets/StreamShapeAdd")) return false;
    g_row_site.at = edits->at;
    std::memcpy(g_row_site.game.data(), edits->before.data(), g_row_site.game.size());
    for (auto& e : edits) {
        auto bytes = e.before;
        bool in;
        if (&e == edits) {
            in = put_rows(writer, g_rows.count);
            e.handle = g_row_site.handle;
        } else {
            bytes[bytes[0] == 0x0f ? 1 : 2] = 0xb7;
            bytes[e.size - 4] = kWideIndex;
            in = writer->patch_code(g_self, e.at, bytes.data(), e.size, &e.handle) == KILN_OK;
        }
        if (!in) {
            // Leave the hook in stock mode if even one widened read has to stay.
            bool restored = true;
            for (auto* prior = &e; prior != edits; )
                if (writer->unpatch_code((--prior)->handle) != KILN_OK) restored = false;
            if (restored) g_add.revoke();
            return false;
        }
    }
    return true;
}
}  // namespace

// Before the renderer is made, on its thread: the next one allocates this many rows.
bool stream_rows(uint32_t rows) {
    const auto* writer = code_writer();
    return writer && resize(
        g_rows, rows, [&] { return writer->unpatch_code(g_row_site.handle) == KILN_OK; }, [&](uint32_t n) { return put_rows(writer, n); });
}
bool stream_rows_wide() { return g_rows.wide; }

void install_stream_shapes() {
    g_rows.wide = expand();
    uintptr_t list = 0;
    if (!g_api->feature(str("assets.stream_shape_count")) || !measured("assets/stream.ranges", shapes::kRanges) ||
        !resolve("assets/StreamTextureList", list) ||
        !g_list.install(g_api, g_self, list, &on_list, "assets/StreamTextureList"))
        LOGW("streamed texture shapes: count and mod names unavailable on this build, %u rows", g_rows.wide ? g_rows.count : shapes::kPage);
}
}  // namespace ka
