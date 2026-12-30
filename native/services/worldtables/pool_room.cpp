// SPDX-License-Identifier: MIT
// gate: binder materials (reads sigdb material-pool room captures, checks server player_ui descriptor in PE image, and verifies code_state of pool consumers; writes nothing)
// See pool_room.h. Runs on Windows at boot once kiln.worldtables' reflected layouts are ready.
#include "pool_room.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

#include "game_functions/build.g.h"
#include "game_functions/tools.g.h"
#include "services/kiln_hooks.h"

namespace kwt::pool_room {
namespace {

namespace gf = kiln::gate::functions;

KilnStr ks(const char* s) noexcept { return KilnStr{s, std::strlen(s)}; }

template <class T>
T rd(const uint8_t* p) {
    T v{};
    std::memcpy(&v, p, sizeof v);
    return v;
}

// Verifies on dedicated servers that the PE image's "player_ui" program descriptor leaves create, destroy and update
// null, proving MaterialPoolCacheFill never executes on the server executable. Mirrors reflect.cpp's PE section walk.
bool server_player_ui_inactive_impl(const uint8_t* base, size_t size) {
    if (!base || size < 0x400 || base[0] != 'M' || base[1] != 'Z') return false;
    // kiln-game-value: not a game value: PE DOS header e_lfanew field offset
    const uint32_t pe = rd<uint32_t>(base + 0x3c);
    // kiln-game-value: not a game value: minimum PE COFF header bytes remaining in image
    if (pe > size - 0x40) return false;
    // kiln-game-value: not a game value: PE COFF NumberOfSections offset
    const uint16_t count = rd<uint16_t>(base + pe + 6);
    // kiln-game-value: not a game value: PE COFF SizeOfOptionalHeader and section table offsets
    const uint16_t opt = rd<uint16_t>(base + pe + 0x14);
    // kiln-game-value: not a game value: PE COFF optional header offset
    const size_t table_off = size_t{pe} + 0x18 + opt;
    if (table_off + size_t{count} * 40 > size) return false;

    std::vector<std::pair<uint32_t, uint32_t>> sections;
    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t* s = base + table_off + size_t{i} * 40;
        if (std::memcmp(s, ".rdata\0", 7) == 0 || std::memcmp(s, ".data\0", 6) == 0) {
            // kiln-game-value: not a game value: PE section header VirtualAddress (+12) and VirtualSize (+8)
            sections.emplace_back(rd<uint32_t>(s + 12), rd<uint32_t>(s + 8));
        }
    }
    if (sections.empty()) return false;

    constexpr char kName[] = "player_ui";
    constexpr size_t kNameLen = sizeof(kName) - 1;  // 9
    std::vector<uint64_t> name_vas;
    for (const auto& [va, sz] : sections) {
        const size_t end = std::min<size_t>(size_t{va} + sz, size);
        for (size_t o = va; o + kNameLen + 1 <= end; ++o) {
            if (std::memcmp(base + o, kName, kNameLen + 1) == 0) {
                name_vas.push_back(reinterpret_cast<uint64_t>(base) + o);
            }
        }
    }
    if (name_vas.empty()) return false;

    size_t descriptors = 0;
    bool all_inactive = true;
    for (const auto& [va, sz] : sections) {
        const size_t end = std::min<size_t>(size_t{va} + sz, size);
        for (size_t o = (va + 7) & ~size_t{7}; o + 40 <= end; o += 8) {
            const uint64_t ptr = rd<uint64_t>(base + o);
            if (std::find(name_vas.begin(), name_vas.end(), ptr) == name_vas.end()) continue;
            // kiln-game-value: not a game value: engine ProgramDescriptor fields (name_ptr, name_len, create, destroy, update)
            const uint64_t len = rd<uint64_t>(base + o + 8);
            if (len != kNameLen) continue;
            // kiln-game-value: not a game value: engine ProgramDescriptor callback pointers (create +16, destroy +24, update +32)
            const uint64_t fn_create = rd<uint64_t>(base + o + 16);
            // kiln-game-value: not a game value: engine ProgramDescriptor destroy callback pointer (+24)
            const uint64_t fn_destroy = rd<uint64_t>(base + o + 24);
            // kiln-game-value: not a game value: engine ProgramDescriptor update callback pointer (+32)
            const uint64_t fn_update = rd<uint64_t>(base + o + 32);
            ++descriptors;
            if (fn_create != 0 || fn_destroy != 0 || fn_update != 0) all_inactive = false;
        }
    }
    return descriptors == 1 && all_inactive;
}

bool server_player_ui_inactive() {
    const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    if (!base) return false;
    __try {
        // kiln-game-value: not a game value: PE DOS header e_lfanew and OptionalHeader.SizeOfImage
        const uint32_t pe = rd<uint32_t>(base + 0x3c);
        // kiln-game-value: not a game value: PE OptionalHeader.SizeOfImage offset (+0x50 from PE signature)
        const uint32_t img_size = rd<uint32_t>(base + pe + 0x50);
        return server_player_ui_inactive_impl(base, img_size);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool code_clean(const KilnHooksApi* hooks, uintptr_t addr, size_t span) {
    if (!hooks || !hooks->code_state || !addr) return false;
    uint32_t state = KILN_CODE_UNKNOWN;
    uint64_t gen = 0;
    if (hooks->code_state(addr, span, &state, &gen) != KILN_OK) return false;
    return state == KILN_CODE_ORIGINAL || state == KILN_CODE_MANAGED;
}

}  // namespace

Probe probe(const KilnApi* api, uint32_t expected_item_pool_ref) {
    Probe out;
    if (!api || !api->feature || !api->constant || !api->side) {
        out.resolved.reason = "KilnApi feature/constant query is unavailable";
        return out;
    }
    const bool is_client = api->side() == KILN_SIDE_CLIENT;
    if (!api->feature(ks("worldtables.material_pool_room"))) {
        out.resolved.reason = "sigdb feature worldtables.material_pool_room did not resolve on this build";
        return out;
    }

    const auto cst = [&](const char* name, int64_t& dst) { return api->constant(ks(name), &dst) == KILN_OK; };
    Layout& l = out.layout;
    if (!cst("build/pool.stack_max", l.stack_max) || !cst("build/pool.cache_count", l.cache_count) ||
        !cst("build/pool.cache_cells", l.cache_cells) || !cst("build/pool.cache_stride", l.cache_stride) ||
        !cst("build/pool.item_pool_ref", l.item_pool_ref)) {
        out.resolved.reason = "material pool cache sigdb constants are incomplete on this build";
        return out;
    }

    if (is_client) {
        if (!cst("build/pool.selector_cap", l.selector_cap) || !cst("build/pool.selector_inline", l.selector_inline) ||
            !cst("build/pool.selector_selected", l.selector_selected) ||
            !cst("build/pool.selector_valid", l.selector_valid) || !cst("build/pool.selector_mode", l.selector_mode) ||
            !cst("build/pool.selector_stride", l.selector_stride) || !cst("build/pool.preview_cap", l.preview_cap) ||
            !cst("build/pool.preview_guard_lo", l.preview_guard_lo) ||
            !cst("build/pool.preview_guard_hi", l.preview_guard_hi)) {
            out.resolved.reason = "client material selector/preview sigdb constants are incomplete on this build";
            return out;
        }
        int64_t ammo_stride = 0;
        if (cst("ui/ammo.group_stride", ammo_stride)) l.ammo_group_stride = ammo_stride;
    } else {
        l.server_player_ui_inactive = server_player_ui_inactive();
    }

    out.resolved = resolve(l, is_client, expected_item_pool_ref);
    if (!out.resolved.qualified) return out;

    // On clients, verify consumer code has not been altered by an unknown foreign module before widening past 64.
    if (is_client && api->service) {
        const auto* hooks = static_cast<const KilnHooksApi*>(
            api->service(ks(KILN_HOOKS_SERVICE), KILN_HOOKS_VERSION));
        const KilnGateFunctionsApi* gf_api = gf::bound() ? gf::bound() : gf::bind_from(api);
        out.lookup_addr = gf_api ? gf::build::materialPoolLookup::address(gf_api) : 0;
        out.cache_fill_addr = gf_api ? gf::build::materialPoolCacheFill::address(gf_api) : 0;
        out.selector_append_addr = gf_api ? gf::build::clientMaterialRowAdd::address(gf_api) : 0;
        out.preview_entry_addr = gf_api ? gf::tools::materialPreview::address(gf_api) : 0;
        if (hooks && hooks->header.size >= offsetof(KilnHooksApi, code_state) + sizeof(hooks->code_state) &&
            hooks->code_state) {
            if ((out.lookup_addr && !code_clean(hooks, out.lookup_addr, 32)) ||
                (out.cache_fill_addr && !code_clean(hooks, out.cache_fill_addr, 32)) ||
                (out.selector_append_addr && !code_clean(hooks, out.selector_append_addr, 308)) ||
                (out.preview_entry_addr && !code_clean(hooks, out.preview_entry_addr, 64))) {
                out.foreign_code = true;
                out.resolved.qualified = false;
                out.resolved.native_width = kFallbackCapacity;
                out.resolved.reason = "foreign code detected on material pool consumer; keeping 64-entry baseline";
                return out;
            }
        }
    }

    return out;
}

}  // namespace kwt::pool_room
