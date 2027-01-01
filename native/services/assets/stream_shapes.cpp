// SPDX-License-Identifier: MIT
// gate: binder assets (the renderer's streamed texture rows and content map, docs/re/texture-shapes.md)
// gate: raw-function the sorted boot list and the shape insertion's continuation. No calls into the renderer elsewhere.
#include "assets.h"

#include "../../core/src/hooks_protect_internal.h"
#include "kiln_hook.hpp"
#include "stream_limit.h"
#include "stream_limit_colour.h"
#include "stream_limit_original.h"
#include "stream_shapes.h"

namespace ka {
namespace {
using namespace shapes;

kiln::RawHook g_add;
kiln::MidHook2 g_list;
bool g_wide = false;  // set at service install, before the renderer is constructed
bool g_limit = false;  // the renderer's content map is the one Kiln knows: a list over the limit can be helped (kiln#536)
int64_t g_renderer = 0;  // assets/stream.renderer: where the boot loop's frame keeps the renderer

KilnStr str(const char* s) { return {s, std::strlen(s)}; }
bool measured(const char* name, int64_t expected) {
    int64_t value = 0;
    return g_api->constant(str(name), &value) == KILN_OK && value == expected;
}
bool resolve(const char* name, uintptr_t& address) {
    return g_api->symbol(str(name), &address) == KILN_OK && address;
}

// The texture's colour on the whole: the last block of its mip tail, from what Kiln serves or from the game's files.
bool texture_colour(const Hash&, uint8_t format, const uint8_t* descriptor, uint8_t rgba[4]) {
    KilnContentHash hash{};
    std::memcpy(&hash, descriptor + limit::kTail, sizeof hash);  // the mip tail's content
    if (!hash.size) std::memcpy(&hash, descriptor + limit::kContent, sizeof hash);
    if (!hash.size || hash.size > (4u << 20)) return false;
    std::vector<uint8_t> bytes(hash.size);
    size_t got = 0;
    return op_blob_read(&hash, bytes.data(), bytes.size(), &got, false) == KILN_OK && got == bytes.size() &&
           limit::last_pixel(format, bytes.data(), bytes.size(), rgba);
}

// Near or over the game's limit (stream_limit.h). renderer: null when this build's map is not the one Kiln knows, and then
// only the lines are written. Runs before the game's first registration, and never again.
template <class Source>
void limit_textures(uint8_t* renderer, const uint8_t* const* list, size_t count, const ShapeSources& mods, Source source) {
    const auto key = [](const Hash& h) { return HashK{h[0], h[1], h[2], h[3]}; };
    // The game's files as they were before a loader wrote mods into them: its copy, or the file itself when there is none.
    const std::filesystem::path game = widen(api_path(KILN_PATH_GAME));
    std::error_code ec;
    const bool copy = std::filesystem::exists(game / L"enshrouded.kfc.bak", ec);
    limit::Originals originals(game / (copy ? L"enshrouded.kfc.bak" : L"enshrouded.kfc"));
    const auto owner = [&](const Hash& h, const uint8_t* p) {
        if (mods.created.count(key(h)) && originals.has(h)) return std::string{};  // the game's own bytes, made again by a mod
        std::string name = source(h, p);
        if (!name.empty()) return name;
        const auto served = mods.served.find(key(h));  // a replacement with content of its own
        return served != mods.served.end() && game_blob_known(key(h)) == 0 ? served->second : name;
    };
    // New content a mod brought: served by Kiln and not among the game's, or written into the game's files by a loader
    // and not among what the game ships.
    const auto added = [&](const Hash& h) {
        const auto installed = [&] { return game_blob_known(key(h)); };
        return limit::brought(h, mods.served.count(key(h)) > 0, installed, mods.created.count(key(h)) > 0, originals);
    };
    const limit::Result result = limit::relieve(renderer, list, count, owner, added, texture_colour);
    if (originals.failed())
        LOGW("streamed textures: the game's %s could not be read, so what loaders wrote into the game is not left out",
             copy ? "enshrouded.kfc.bak" : "enshrouded.kfc");
    if (!result.fill.empty()) g_api->log(g_self, KILN_LOG_INFO, {result.fill.data(), result.fill.size()});
    if (!result.warning.empty()) g_api->log(g_self, KILN_LOG_WARN, {result.warning.data(), result.warning.size()});
}

// One pass over the pointers the renderer just sorted. No changes to descriptors. Only a list near the texture limit is
// looked at further, and only one over it reads any texture. This hook stands alone so a build without either repair still
// gets the warnings.
void on_list(KilnRegisters& r) {
    try {
        if (r.rax > (1u << 20) || (r.rax && !r.rbx)) {
            LOGW("streamed texture shapes: cannot count this client's texture list, %u rows", g_wide ? kTextures : kPage);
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
        uint8_t* renderer = nullptr;
        if (g_limit) std::memcpy(&renderer, reinterpret_cast<const void*>(r.rbp + static_cast<uintptr_t>(g_renderer)), sizeof renderer);
        const limit::Table table = limit::table_of(renderer);
        Census totals(table.places);
        const auto* list = reinterpret_cast<const uint8_t* const*>(r.rbx);
        for (size_t i = 0; i < r.rax; ++i) totals.note(list[i], source);
        const std::string line = totals.line(g_wide);
        g_api->log(g_self, (g_wide && !totals.saturated()) ? KILN_LOG_INFO : KILN_LOG_WARN, {line.data(), line.size()});
        if (totals.textures + limit::kNearly > usable_textures(table.places)) limit_textures(renderer, list, r.rax, mods, source);
    } catch (...) {
        LOGW("streamed texture shapes: count unavailable, %u rows", g_wide ? kTextures : kPage);
    }
}

uint8_t on_add(uint8_t* table, void* device, uint8_t* texture) {
    return insert(table, texture, g_wide, [&](uint8_t* view) { return g_add.call<uint8_t>(view, device, texture); });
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

bool expand() {
    if (!g_api->feature(str("assets.stream_shapes")) || !g_api->feature(str("qualified/assets.stream_shapes"))) return false;
    if (!measured("assets/shape.header", kHeader) || !measured("assets/shape.rows", kRows) ||
        !measured("assets/shape.bits", kBits) || !measured("assets/shape.count", kCount) ||
        !measured("assets/shape.stride", kStride) || !measured("assets/shape.page", kPage) ||
        !measured("assets/shape.slots", kTextures)) return false;
    const auto* hooks = kiln::hooks_v2(g_api);
    const auto* writer = static_cast<const KilnHooksInternalApi*>(g_api->service(str(KILN_HOOKS_INTERNAL_SERVICE), 2));
    if (!hooks || !hooks->read || hooks->header.size < offsetof(KilnHooksApi, read_original) + sizeof hooks->read_original ||
        !hooks->read_original || !writer || writer->header.size < offsetof(KilnHooksInternalApi, unpatch_code) + sizeof writer->unpatch_code ||
        !writer->patch_code || !writer->unpatch_code) return false;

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
    for (auto& e : edits) {
        auto bytes = e.before;
        if (&e == edits) {
            constexpr uint32_t allocation = kBytes + sizeof(Page);
            std::memcpy(bytes.data() + 1, &allocation, sizeof allocation);
        } else {
            bytes[bytes[0] == 0x0f ? 1 : 2] = 0xb7;
            bytes[e.size - 4] = kWideIndex;
        }
        if (writer->patch_code(g_self, e.at, bytes.data(), e.size, &e.handle) != KILN_OK) {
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
bool limit_checked() {
    if (!g_api->feature(str("assets.stream_limit")) || !g_api->feature(str("qualified/assets.stream_limit"))) return false;
    if (g_api->constant(str("assets/stream.renderer"), &g_renderer) != KILN_OK || g_renderer <= 0 || g_renderer > 0x1000) return false;
    using namespace limit;
    const auto at = [](size_t field) { return static_cast<int64_t>(kMap + field); };
    return measured("assets/stream.map", at(0)) && measured("assets/stream.count", at(kMapCount)) &&
           measured("assets/stream.capacity", at(kMapCapacity)) && measured("assets/stream.bits", at(kMapBits)) &&
           measured("assets/stream.keys", at(kMapKeys)) && measured("assets/stream.values", at(kMapValues));
}
}  // namespace

void install_stream_shapes() {
    g_wide = expand();
    g_limit = limit_checked();
    uintptr_t list = 0;
    if (!g_api->feature(str("assets.stream_shape_count")) || !measured("assets/stream.ranges", shapes::kRanges) ||
        !resolve("assets/StreamTextureList", list) ||
        !g_list.install(g_api, g_self, list, &on_list, "assets/StreamTextureList"))
        LOGW("streamed texture shapes: count and mod names unavailable on this build, %u rows", g_wide ? shapes::kTextures : shapes::kPage);
}
}  // namespace ka
