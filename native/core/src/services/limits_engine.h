// SPDX-License-Identifier: MIT
// gate: exempt kiln record (limit catalogue, checked accounting transactions and snapshot serialization; touches no game memory)
// Portable core implementation of kiln.limits v1 and kiln.internal.limits v1 (since 0.2.0-dev.33.45).
// No Windows headers here so host tests (native/core/tests/test-limits.sh) exercise the real engine under ASan/UBSan.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../limits_internal.h"
#include "kiln_api.h"
#include "services/kiln_capacity.h"
#include "services/kiln_capacity_util.hpp"
#include "services/kiln_limits.h"
#include "services/kiln_limits_util.hpp"

namespace kiln::limits {

// ---- Compile-time catalogue compiled from limits.def ----

enum class Side : uint32_t {
    Server = KILN_LIMIT_SIDE_SERVER,
    Client = KILN_LIMIT_SIDE_CLIENT,
    Both = KILN_LIMIT_SIDE_BOTH,
};

enum class ScopeKind : uint32_t {
    Process = KILN_LIMIT_SCOPE_PROCESS,
    World = KILN_LIMIT_SCOPE_WORLD,
    Instance = KILN_LIMIT_SCOPE_INSTANCE,
};

enum class ResetPoint : uint32_t {
    Process = KILN_LIMIT_RESET_PROCESS,
    Renderer = KILN_LIMIT_RESET_RENDERER,
    World = KILN_LIMIT_RESET_WORLD,
    Menu = KILN_LIMIT_RESET_MENU,
    Frame = KILN_LIMIT_RESET_FRAME,
    Save = KILN_LIMIT_RESET_SAVE,
    Message = KILN_LIMIT_RESET_MESSAGE,
};

enum class Unit : uint32_t {
    Invalid = KILN_LIMIT_UNIT_INVALID,
    Entries = KILN_LIMIT_UNIT_ENTRIES,
    Bytes = KILN_LIMIT_UNIT_BYTES,
    Colours = KILN_LIMIT_UNIT_COLOURS,
    Rows = KILN_LIMIT_UNIT_ROWS,
    Meshes = KILN_LIMIT_UNIT_MESHES,
    Curves = KILN_LIMIT_UNIT_CURVES,
    Sounds = KILN_LIMIT_UNIT_SOUNDS,
    Recipes = KILN_LIMIT_UNIT_RECIPES,
    Workshops = KILN_LIMIT_UNIT_WORKSHOPS,
    Programs = KILN_LIMIT_UNIT_PROGRAMS,
    Callbacks = KILN_LIMIT_UNIT_CALLBACKS,
    Shapes = KILN_LIMIT_UNIT_SHAPES,
    Hashes = KILN_LIMIT_UNIT_HASHES,
    Lists = KILN_LIMIT_UNIT_LISTS,
    Materials = KILN_LIMIT_UNIT_MATERIALS,
    Models = KILN_LIMIT_UNIT_MODELS,
    Decals = KILN_LIMIT_UNIT_DECALS,
    Clusters = KILN_LIMIT_UNIT_CLUSTERS,
    Textures = KILN_LIMIT_UNIT_TEXTURES,
    Queues = KILN_LIMIT_UNIT_QUEUES,
    Tiles = KILN_LIMIT_UNIT_TILES,
    Markers = KILN_LIMIT_UNIT_MARKERS,
    Widgets = KILN_LIMIT_UNIT_WIDGETS,
    Tabs = KILN_LIMIT_UNIT_TABS,
    Steps = KILN_LIMIT_UNIT_STEPS,
    Areas = KILN_LIMIT_UNIT_AREAS,
    Items = KILN_LIMIT_UNIT_ITEMS,
    States = KILN_LIMIT_UNIT_STATES,
    Triggers = KILN_LIMIT_UNIT_TRIGGERS,
    Stores = KILN_LIMIT_UNIT_STORES,
    Bodies = KILN_LIMIT_UNIT_BODIES,
    Messages = KILN_LIMIT_UNIT_MESSAGES,
    Records = KILN_LIMIT_UNIT_RECORDS,
    Slots = KILN_LIMIT_UNIT_SLOTS,
    Bits = KILN_LIMIT_UNIT_BITS,
    Chunks = KILN_LIMIT_UNIT_CHUNKS,
    Pages = KILN_LIMIT_UNIT_PAGES,
    Boxes = KILN_LIMIT_UNIT_BOXES,
    Jobs = KILN_LIMIT_UNIT_JOBS,
    Lines = KILN_LIMIT_UNIT_LINES,
    Timers = KILN_LIMIT_UNIT_TIMERS,
    Devices = KILN_LIMIT_UNIT_DEVICES,
    Strings = KILN_LIMIT_UNIT_STRINGS,
    Events = KILN_LIMIT_UNIT_EVENTS,
    Queries = KILN_LIMIT_UNIT_QUERIES,
    Links = KILN_LIMIT_UNIT_LINKS,
    Targets = KILN_LIMIT_UNIT_TARGETS,
    Vertices = KILN_LIMIT_UNIT_VERTICES,
    Layers = KILN_LIMIT_UNIT_LAYERS,
    Packs = KILN_LIMIT_UNIT_PACKS,
    Milliseconds = KILN_LIMIT_UNIT_MILLISECONDS,
    Buckets = KILN_LIMIT_UNIT_BUCKETS,
    Count = KILN_LIMIT_UNIT_COUNT,
};

enum class Decision : uint32_t {
    Extend1 = KILN_LIMIT_DECISION_EXTEND_1,
    Extend2 = KILN_LIMIT_DECISION_EXTEND_2,
    Extend3 = KILN_LIMIT_DECISION_EXTEND_3,
    Extend4 = KILN_LIMIT_DECISION_EXTEND_4,
    AlreadyGood = KILN_LIMIT_DECISION_ALREADY_GOOD,
    NameOnly = KILN_LIMIT_DECISION_NAME_ONLY,
    CannotExtend = KILN_LIMIT_DECISION_CANNOT_EXTEND,
};

enum class BindingMethod : uint32_t {
    None = KILN_LIMIT_BIND_NONE,
    SizeAtCreation = KILN_LIMIT_BIND_SIZE_AT_CREATION,
    GrowOwnedStorage = KILN_LIMIT_BIND_GROW_OWNED_STORAGE,
    ReplaceFixedLayout = KILN_LIMIT_BIND_REPLACE_FIXED_LAYOUT,
};

enum class MeasureKind : uint32_t {
    Live = 0,
    Peak = 1,
    Unsampled = 2,
};

inline constexpr uint32_t ClassA = KILN_LIMIT_CLASS_A;
inline constexpr uint32_t ClassB = KILN_LIMIT_CLASS_B;
inline constexpr uint32_t ClassC = KILN_LIMIT_CLASS_C;
inline constexpr uint32_t ClassD = KILN_LIMIT_CLASS_D;
inline constexpr uint32_t ClassE = KILN_LIMIT_CLASS_E;

inline constexpr uint32_t DescNone = 0u;
inline constexpr uint32_t DescFamily = KILN_LIMIT_DESC_FAMILY;
inline constexpr uint32_t DescActiveWriter = KILN_LIMIT_DESC_ACTIVE_WRITER;
inline constexpr uint32_t DescUnsampled = KILN_LIMIT_DESC_UNSAMPLED;
inline constexpr uint32_t DescByteHeap = KILN_LIMIT_DESC_BYTE_HEAP;
inline constexpr uint32_t DescPow2 = KILN_LIMIT_DESC_POW2;
inline constexpr uint32_t DescLeaveOneEmpty = KILN_LIMIT_DESC_LEAVE_ONE_EMPTY;
inline constexpr uint32_t DescExcludesNullSlot = KILN_LIMIT_DESC_EXCLUDES_NULL_SLOT;
inline constexpr uint32_t DescPeakOnly = KILN_LIMIT_DESC_PEAK_ONLY;
inline constexpr uint32_t DescDoubleOnGrow = KILN_LIMIT_DESC_DOUBLE_ON_GROW;

inline constexpr const char* unit_name(Unit u) noexcept {
    switch (u) {
        case Unit::Entries: return "entries";
        case Unit::Bytes: return "B";
        case Unit::Colours: return "colours";
        case Unit::Rows: return "rows";
        case Unit::Meshes: return "meshes";
        case Unit::Curves: return "curves";
        case Unit::Sounds: return "sounds";
        case Unit::Recipes: return "recipes";
        case Unit::Workshops: return "workshops";
        case Unit::Programs: return "programs";
        case Unit::Callbacks: return "callbacks";
        case Unit::Shapes: return "shapes";
        case Unit::Hashes: return "hashes";
        case Unit::Lists: return "lists";
        case Unit::Materials: return "materials";
        case Unit::Models: return "models";
        case Unit::Decals: return "decals";
        case Unit::Clusters: return "clusters";
        case Unit::Textures: return "textures";
        case Unit::Queues: return "queues";
        case Unit::Tiles: return "tiles";
        case Unit::Markers: return "markers";
        case Unit::Widgets: return "widgets";
        case Unit::Tabs: return "tabs";
        case Unit::Steps: return "steps";
        case Unit::Areas: return "areas";
        case Unit::Items: return "items";
        case Unit::States: return "states";
        case Unit::Triggers: return "triggers";
        case Unit::Stores: return "stores";
        case Unit::Bodies: return "bodies";
        case Unit::Messages: return "messages";
        case Unit::Records: return "records";
        case Unit::Slots: return "slots";
        case Unit::Bits: return "bits";
        case Unit::Chunks: return "chunks";
        case Unit::Pages: return "pages";
        case Unit::Boxes: return "boxes";
        case Unit::Jobs: return "jobs";
        case Unit::Lines: return "lines";
        case Unit::Timers: return "timers";
        case Unit::Devices: return "devices";
        case Unit::Strings: return "strings";
        case Unit::Events: return "events";
        case Unit::Queries: return "queries";
        case Unit::Links: return "links";
        case Unit::Targets: return "targets";
        case Unit::Vertices: return "vertices";
        case Unit::Layers: return "layers";
        case Unit::Packs: return "packs";
        case Unit::Milliseconds: return "ms";
        case Unit::Buckets: return "buckets";
        default: return "";
    }
}

struct LimitDescriptor {
    uint16_t register_row;
    std::string_view key;
    std::string_view display_name;
    Side side;
    ScopeKind scope;
    ResetPoint reset_point;
    Unit unit;
    uint32_t element_size;
    uint32_t class_mask;
    Decision decision;
    BindingMethod binding;
    std::string_view owner;
    std::string_view identity_rule;
    MeasureKind measure_kind;
    std::string_view measure_source;
    std::string_view stock_source;
    std::string_view site_group;
    uint64_t stock_default;
    uint64_t reserve;
    uint64_t quantum;
    uint64_t max_value;
    uint16_t load_num;
    uint16_t load_den;
    uint32_t flags;
    std::string_view prereq_key;
    std::string_view sibling_key;
    std::string_view refusal_unit;
};

// Static census metadata kept strictly separate from live state (DESIGN.md: never promoted to a live count).
struct LimitCensus {
    uint16_t register_row;
    std::string_view key;
    int64_t measured_fill;  // -1 = unknown (?)
    std::string_view provenance;
};

inline constexpr LimitDescriptor kLimitDescriptors[] = {
#define KILN_LIMIT(row, key, display, side, scope, reset, unit, elem, cls, dec, bind, owner, idrule, mkind, msrc, \
                   ssrc, sgrp, stock, res, quant, maxv, lnum, lden, flg, pre, sib, refu, cfill, cprov)            \
    LimitDescriptor{row, key, display, Side::side, ScopeKind::scope, ResetPoint::reset, Unit::unit, elem, cls,     \
                    Decision::dec, BindingMethod::bind, owner, idrule, MeasureKind::mkind, msrc, ssrc, sgrp,       \
                    stock, res, quant, maxv, lnum, lden, flg, pre, sib, refu},
#include "limits.def"
#undef KILN_LIMIT
};

inline constexpr LimitCensus kLimitCensus[] = {
#define KILN_LIMIT(row, key, display, side, scope, reset, unit, elem, cls, dec, bind, owner, idrule, mkind, msrc, \
                   ssrc, sgrp, stock, res, quant, maxv, lnum, lden, flg, pre, sib, refu, cfill, cprov)            \
    LimitCensus{row, key, cfill, cprov},
#include "limits.def"
#undef KILN_LIMIT
};

inline constexpr size_t kLimitCount = sizeof(kLimitDescriptors) / sizeof(kLimitDescriptors[0]);
static_assert(kLimitCount == sizeof(kLimitCensus) / sizeof(kLimitCensus[0]), "census count matches descriptor count");
inline constexpr uint16_t kRegisterRowCount = 250;

// ---- Build-time (consteval / constexpr) catalogue validation ----

enum class CatalogueError : uint8_t {
    Ok = 0,
    InvalidKey = 1,
    DuplicateKey = 2,
    EmptyField = 3,
    UnsupportedUnit = 4,
    InvalidClass = 5,
    GrowableClassE = 6,
    InactivePlaceholder = 7,
    InvalidLoadRule = 8,
    MissingReference = 9,
    PrerequisiteCycle = 10,
    MissingRegisterRow = 11,
};

struct CatalogueValidation {
    bool ok = true;
    CatalogueError error = CatalogueError::Ok;
    size_t index = 0;
};

namespace detail {
inline constexpr uint64_t fnv1a(std::string_view s) noexcept {
    uint64_t h = 14695981039346656037ULL;
    for (char c : s) {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

inline constexpr bool sv_eq(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i] != b[i]) return false;
    return true;
}

inline constexpr bool valid_catalogue_key(std::string_view k, bool is_family) noexcept {
    if (k.empty() || k.size() > KILN_LIMIT_KEY_MAX) return false;
    if (is_family) {
        if (k.size() < 4 || k[k.size() - 1] != '*' || k[k.size() - 2] != '.') return false;
        k = k.substr(0, k.size() - 2);
    }
    if (k.empty() || k.front() == '.' || k.back() == '.') return false;
    bool prev_dot = false;
    bool has_dot = false;
    for (char c : k) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.';
        if (!ok) return false;
        if (c == '.') {
            if (prev_dot) return false;
            prev_dot = true;
            has_dot = true;
        } else {
            prev_dot = false;
        }
    }
    return has_dot;
}

inline constexpr bool valid_runtime_key(std::string_view k) noexcept {
    if (k.empty() || k.size() > KILN_LIMIT_KEY_MAX) return false;
    if (k.front() == '.' || k.back() == '.') return false;
    bool prev_dot = false;
    for (char c : k) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.';
        if (!ok) return false;
        if (c == '.') {
            if (prev_dot) return false;
            prev_dot = true;
        } else {
            prev_dot = false;
        }
    }
    return k.find('.') != std::string_view::npos;
}

inline constexpr size_t find_key_index_hashed(const LimitDescriptor* list, const uint64_t* hashes, size_t count,
                                              std::string_view target) noexcept {
    const uint64_t h = fnv1a(target);
    for (size_t i = 0; i < count; ++i)
        if (hashes[i] == h && sv_eq(list[i].key, target)) return i;
    return count;
}
}  // namespace detail

inline constexpr CatalogueValidation validate_catalogue(const LimitDescriptor* list, size_t count,
                                                        bool require_all_rows) noexcept {
    constexpr size_t kMaxStaticCheck = 512;
    if ((!std::is_constant_evaluated() && !list) || count == 0 || count > kMaxStaticCheck)
        return {false, CatalogueError::EmptyField, 0};
    bool seen_row[kRegisterRowCount + 1]{};
    uint64_t hashes[kMaxStaticCheck]{};

    for (size_t i = 0; i < count; ++i) {
        const LimitDescriptor& d = list[i];
        const bool is_family = (d.flags & DescFamily) != 0;
        if (d.key.empty() || !detail::valid_catalogue_key(d.key, is_family))
            return {false, CatalogueError::InvalidKey, i};
        if (d.display_name.empty() || d.owner.empty() || d.identity_rule.empty() || d.measure_source.empty() ||
            d.stock_source.empty() || d.refusal_unit.empty())
            return {false, CatalogueError::EmptyField, i};
        const uint32_t u = static_cast<uint32_t>(d.unit);
        if (u <= KILN_LIMIT_UNIT_INVALID || u >= KILN_LIMIT_UNIT_COUNT)
            return {false, CatalogueError::UnsupportedUnit, i};
        if (d.class_mask == 0 || (d.class_mask & ~0x1Fu) != 0)
            return {false, CatalogueError::InvalidClass, i};
        // Reject growable E rows at build time: E is an agreed network or save contract, never growable silently.
        if ((d.class_mask & ClassE) != 0) {
            if (d.binding != BindingMethod::None || (d.flags & DescActiveWriter) != 0 ||
                d.decision == Decision::Extend1 || d.decision == Decision::Extend2 ||
                d.decision == Decision::Extend3 || d.decision == Decision::Extend4)
                return {false, CatalogueError::GrowableClassE, i};
        }
        // Only the two implemented menu writers, the three local caches and a
        // world's two id lists can opt in from batches 3 and 4. Other descriptors remain inactive.
        const bool local_menu = d.decision == Decision::Extend3 &&
            ((d.register_row == 39 && d.key == "ui.difficulty.steps") ||
             (d.register_row == 96 && d.key == "ui.altar.rows"));
        const bool local_list = d.decision == Decision::Extend4 &&
            ((d.register_row == 127 && d.key == "knowledge.items") ||
             (d.register_row == 249 && d.key == "recipes.ui.state") ||
             (d.register_row == 250 && d.key == "recipes.ui.seen") ||
             (d.register_row == 192 && d.key == "content.items") ||
             (d.register_row == 193 && d.key == "content.recipes"));
        if ((d.flags & DescActiveWriter) != 0 &&
            ((d.decision != Decision::Extend1 && d.decision != Decision::Extend2 &&
              !local_menu && !local_list) ||
             d.binding == BindingMethod::None))
            return {false, CatalogueError::InactivePlaceholder, i};
        if ((d.load_num == 0) != (d.load_den == 0) || d.load_num > d.load_den)
            return {false, CatalogueError::InvalidLoadRule, i};
        // Duplicate key check (hash-accelerated to keep constexpr evaluation fast).
        const uint64_t hi = detail::fnv1a(d.key);
        hashes[i] = hi;
        for (size_t j = 0; j < i; ++j)
            if (hashes[j] == hi && detail::sv_eq(list[j].key, d.key))
                return {false, CatalogueError::DuplicateKey, i};
        if (d.register_row >= 1 && d.register_row <= kRegisterRowCount) seen_row[d.register_row] = true;
    }

    // Validate prerequisite / sibling references and reject prerequisite cycles.
    for (size_t i = 0; i < count; ++i) {
        const LimitDescriptor& d = list[i];
        if (!d.prereq_key.empty()) {
            if (detail::sv_eq(d.prereq_key, d.key)) return {false, CatalogueError::PrerequisiteCycle, i};
            if (detail::find_key_index_hashed(list, hashes, count, d.prereq_key) == count)
                return {false, CatalogueError::MissingReference, i};
        }
        if (!d.sibling_key.empty()) {
            if (detail::sv_eq(d.sibling_key, d.key)) return {false, CatalogueError::PrerequisiteCycle, i};
            if (detail::find_key_index_hashed(list, hashes, count, d.sibling_key) == count)
                return {false, CatalogueError::MissingReference, i};
        }
        // Cycle detection by bounded walk through prereq_key chain.
        size_t cur = i;
        for (size_t step = 0; step <= count; ++step) {
            if (list[cur].prereq_key.empty()) break;
            const size_t next = detail::find_key_index_hashed(list, hashes, count, list[cur].prereq_key);
            if (next == count) return {false, CatalogueError::MissingReference, i};
            if (next == i || step == count) return {false, CatalogueError::PrerequisiteCycle, i};
            cur = next;
        }
    }

    if (require_all_rows) {
        for (uint16_t r = 1; r <= kRegisterRowCount; ++r)
            if (!seen_row[r]) return {false, CatalogueError::MissingRegisterRow, r};
    }
    return {true, CatalogueError::Ok, 0};
}

inline constexpr CatalogueValidation kCatalogueCheck = validate_catalogue(kLimitDescriptors, kLimitCount, true);
static_assert(kCatalogueCheck.ok, "native/core/src/services/limits.def failed build-time catalogue validation");

// ---- Catalogue lookup helper (exact match wins over family prefix wildcard) ----

inline size_t lookup_descriptor(std::string_view key) noexcept {
    if (!detail::valid_runtime_key(key)) return kLimitCount;
    for (size_t i = 0; i < kLimitCount; ++i) {
        const LimitDescriptor& d = kLimitDescriptors[i];
        if ((d.flags & DescFamily) == 0 && std::string_view(d.key) == key) return i;
    }
    // Family prefix match (e.g. "recipes.workshop.*" matches "recipes.workshop.42").
    for (size_t i = 0; i < kLimitCount; ++i) {
        const LimitDescriptor& d = kLimitDescriptors[i];
        if ((d.flags & DescFamily) == 0) continue;
        const std::string_view pat(d.key);
        const std::string_view prefix = pat.substr(0, pat.size() - 1);  // keeps trailing '.'
        if (key.size() > prefix.size() && key.starts_with(prefix)) {
            const std::string_view suffix = key.substr(prefix.size());
            // Reject pointer-like 0x... hex addresses as keys.
            if (suffix.size() >= 10 && suffix.starts_with("0x")) return kLimitCount;
            return i;
        }
    }
    return kLimitCount;
}

// ---- Sanitization helpers (no raw paths, addresses, control chars, or unbounded text) ----

inline std::string sanitize_text(std::string_view in, size_t max_bytes) {
    std::string out;
    out.reserve(std::min(in.size(), max_bytes));
    // A prefix or a space in a user directory defeats token-by-token path removal.
    // Drop the whole field. Only service-provided mod IDs belong in contributor labels.
    if (in.find_first_of("/\\") != std::string_view::npos || in.find("Player '") != std::string_view::npos ||
        in.find("players: ") != std::string_view::npos)
        return "<redacted>";
    size_t digits = 0;
    for (size_t pos = 0; pos < in.size(); ++pos) {
        const auto c = static_cast<unsigned char>(in[pos]);
        digits = c >= '0' && c <= '9' ? digits + 1 : 0;
        if (digits >= 17) return "<redacted>";
        if (c == '0' && pos + 10 <= in.size() && (in[pos + 1] == 'x' || in[pos + 1] == 'X') &&
            std::all_of(in.begin() + pos + 2, in.begin() + pos + 10,
                        [](unsigned char ch) { return std::isxdigit(ch); }))
            return "<redacted>";
    }

    size_t i = 0;
    while (i < in.size()) {
        while (i < in.size() && (static_cast<unsigned char>(in[i]) <= 0x20 || in[i] == 0x7F)) ++i;
        if (i >= in.size()) break;
        const size_t start = i;
        while (i < in.size() && static_cast<unsigned char>(in[i]) > 0x20 && in[i] != 0x7F) ++i;
        const std::string_view emit = in.substr(start, i - start);
        if (!out.empty()) {
            if (out.size() + 1 > max_bytes) break;
            out.push_back(' ');
        }
        if (out.size() + emit.size() <= max_bytes) {
            out.append(emit);
        } else {
            size_t take = max_bytes - out.size();
            while (take > 0 && (static_cast<unsigned char>(emit[take]) & 0xC0) == 0x80) --take;
            out.append(emit.substr(0, take));
            break;
        }
    }
    return out;
}

inline std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

inline const char* readiness_name(uint32_t r) noexcept {
    switch (r) {
        case KILN_CAPACITY_NOT_READY: return "not_ready";
        case KILN_CAPACITY_VALID: return "ready";
        case KILN_CAPACITY_NO_WORLD: return "no_world";
        case KILN_CAPACITY_WORLD_ENDED: return "world_ended";
        case KILN_CAPACITY_UNKNOWN_EXTERNAL: return "unknown_external";
        case KILN_CAPACITY_ACCOUNTING_MISMATCH: return "accounting_mismatch";
        case KILN_CAPACITY_NOT_FOUND: return "not_found";
        default: return "unknown";
    }
}

inline const char* refusal_code_name(uint32_t code) noexcept {
    switch (code) {
        case KILN_LIMIT_REFUSAL_NONE: return "none";
        case KILN_LIMIT_REFUSAL_INVALID_KEY: return "invalid_key";
        case KILN_LIMIT_REFUSAL_WRONG_OWNER: return "wrong_owner";
        case KILN_LIMIT_REFUSAL_OWNER_REVOKED: return "owner_revoked";
        case KILN_LIMIT_REFUSAL_STALE_GENERATION: return "stale_generation";
        case KILN_LIMIT_REFUSAL_INSTANCE_ENDED: return "instance_ended";
        case KILN_LIMIT_REFUSAL_NOT_EXTENDABLE: return "not_extendable";
        case KILN_LIMIT_REFUSAL_EXCEEDS_MAX: return "exceeds_max";
        case KILN_LIMIT_REFUSAL_OVERFLOW: return "overflow";
        case KILN_LIMIT_REFUSAL_PREREQUISITE_FAILED: return "prerequisite_failed";
        case KILN_LIMIT_REFUSAL_EXTERNAL_UNKNOWN: return "external_unknown";
        case KILN_LIMIT_REFUSAL_BUSY: return "busy";
        case KILN_LIMIT_REFUSAL_BACKING_FAILED: return "backing_failed";
        case KILN_LIMIT_REFUSAL_UNQUALIFIED: return "unqualified";
        default: return "unknown";
    }
}

inline const char* scope_name(uint32_t s) noexcept {
    switch (s) {
        case KILN_LIMIT_SCOPE_PROCESS: return "process";
        case KILN_LIMIT_SCOPE_WORLD: return "world";
        case KILN_LIMIT_SCOPE_INSTANCE: return "instance";
        default: return "unknown";
    }
}

// ---- Core accounting engine ----

struct EngineMeta {
    std::string kiln_version;
    uint32_t pid = 0;
    uint32_t side = KILN_SIDE_CLIENT;
    std::string boot_id;
    std::string boot_started;
    std::string exe_sha256;
    bool verified = false;
    bool hooks = false;
    bool closed = false;
};

class LimitsEngine {
public:
    using OwnerAliveFn = std::function<bool(KilnOwner)>;
    using ReportSinkFn = std::function<void(std::string)>;
    using UtcNowFn = std::function<std::string()>;

    static constexpr size_t kMaxContributorsShown = 16;
    static constexpr size_t kMaxRefusals = 256;
    static constexpr size_t kMaxDependencies = 16;
    static constexpr size_t kMaxContributorName = 64;

    LimitsEngine(OwnerAliveFn owner_alive, ReportSinkFn sink = {}, UtcNowFn utc_now = {})
        : owner_alive_(std::move(owner_alive)),
          sink_(std::move(sink)),
          utc_now_(std::move(utc_now)) {}

    void set_meta(const EngineMeta& meta) {
        std::lock_guard lock(mu_);
        meta_ = meta;
    }
    void set_boot(std::string boot_id, std::string boot_started, uint32_t side = KILN_SIDE_CLIENT) {
        std::lock_guard lock(mu_);
        ++boot_epoch_;
        meta_ = {};
        meta_.side = side;
        reporting_enabled_ = dirty_ = false;
        entries_.clear();
        tickets_.clear();  // ticket numbers never repeat, including across a boot rollback
        refusals_.clear();
        snapshot_revision_ = 0;
        meta_.boot_id = std::move(boot_id);
        meta_.boot_started = std::move(boot_started);
    }
    void set_runtime(std::string kiln_version, uint32_t pid, uint32_t side, std::string exe_sha256, bool verified,
                     bool hooks) {
        std::lock_guard lock(mu_);
        meta_.kiln_version = std::move(kiln_version);
        meta_.pid = pid;
        meta_.side = side;
        meta_.exe_sha256 = std::move(exe_sha256);
        meta_.verified = verified;
        meta_.hooks = hooks;
    }
    void set_sink(ReportSinkFn sink) {
        std::lock_guard lock(mu_);
        sink_ = std::move(sink);
    }
    void enable_reporting() {
        {
            std::lock_guard lock(mu_);
            reporting_enabled_ = true;
        }
        flush_reports();
    }
    void shutdown() {
        {
            std::lock_guard lock(mu_);
            meta_.closed = true;
            while (!tickets_.empty()) cancel_ticket_locked(tickets_.begin()->first);
        }
        flush_reports();
    }

    // ---- lookup ----
    KilnResult lookup(KilnStr key_s, KilnLimitDescriptor* out) const {
        if (!out || out->size < sizeof(KilnLimitDescriptor) || !key_s.ptr || key_s.len == 0)
            return KILN_ERR_INVALID_ARGUMENT;
        const std::string_view key(key_s.ptr, key_s.len);
        const size_t idx = lookup_descriptor(key);
        if (idx == kLimitCount) return KILN_ERR_NOT_FOUND;
        const LimitDescriptor& d = kLimitDescriptors[idx];
        const uint32_t sz = out->size;
        std::memset(out, 0, sizeof *out);
        out->size = sz;
        out->index = static_cast<uint32_t>(idx);
        out->flags = d.flags;
        out->side_mask = static_cast<uint32_t>(d.side);
        out->scope_kind = static_cast<uint32_t>(d.scope);
        out->reset_point = static_cast<uint32_t>(d.reset_point);
        out->unit = static_cast<uint32_t>(d.unit);
        out->class_mask = d.class_mask;
        out->binding = static_cast<uint32_t>(d.binding);
        out->decision = static_cast<uint32_t>(d.decision);
        out->element_size = d.element_size;
        out->register_row = d.register_row;
        out->load_num = d.load_num;
        out->load_den = d.load_den;
        out->stock_default = d.stock_default;
        out->reserve = d.reserve;
        out->quantum = d.quantum;
        out->max_representable = d.max_value ? d.max_value : UINT64_MAX;
        out->canonical_key = make_kstr(d.key);
        out->display_name = make_kstr(d.display_name);
        out->owner_name = make_kstr(d.owner);
        out->unit_name = make_kstr(unit_name(d.unit));
        out->site_group = make_kstr(d.site_group);
        out->stock_source = make_kstr(d.stock_source);
        out->prerequisite_key = make_kstr(d.prereq_key);
        out->sibling_bound_key = make_kstr(d.sibling_key);
        out->refusal_unit = make_kstr(d.refusal_unit);
        return KILN_OK;
    }

    // ---- prepare ----
    KilnResult prepare(const KilnLimitPrepareRequest* req, KilnLimitPrepareReply* out) {
        if (!req || req->size < sizeof(KilnLimitPrepareRequest) || !out || out->size < sizeof(KilnLimitPrepareReply))
            return KILN_ERR_INVALID_ARGUMENT;
        init_reply(out);
        if (!req->key.ptr || req->key.len == 0) {
            set_refusal(out, KILN_LIMIT_REFUSAL_INVALID_KEY, "limit key is empty");
            return KILN_ERR_INVALID_ARGUMENT;
        }
        const std::string_view key(req->key.ptr, req->key.len);
        const size_t desc_idx = lookup_descriptor(key);
        if (desc_idx == kLimitCount) {
            set_refusal(out, KILN_LIMIT_REFUSAL_INVALID_KEY, "unknown or malformed limit key");
            return KILN_ERR_NOT_FOUND;
        }
        const LimitDescriptor& desc = kLimitDescriptors[desc_idx];
        if (!valid_scope_for(desc, req->scope)) {
            set_refusal(out, KILN_LIMIT_REFUSAL_INVALID_KEY, "scope or world selector does not match descriptor");
            return KILN_ERR_INVALID_ARGUMENT;
        }
        if (req->contribution_count > 0 && !req->contributions) return KILN_ERR_INVALID_ARGUMENT;
        if (req->dependency_count > kMaxDependencies || (req->dependency_count > 0 && !req->dependencies))
            return KILN_ERR_INVALID_ARGUMENT;
        {
            std::unique_lock lock(mu_);
            if (!lock_owner(lock, req->owner)) {
                set_refusal(out, KILN_LIMIT_REFUSAL_OWNER_REVOKED, "calling owner is revoked or zero");
                return KILN_ERR_REVOKED;
            }
            if (!applicable(desc) || (meta_.side == KILN_SIDE_SERVER && req->scope.world_kind == KILN_WORLD_CLIENT))
                return KILN_ERR_UNAVAILABLE;
            const EntryKey ek = make_entry_key(key, req->scope);
            EntryState& entry = entries_[ek];
            if (entry.desc_index == kLimitCount) entry.desc_index = desc_idx;

            // Owner / generation / ended checks.
            if (entry.owner != 0 && entry.owner != req->owner && !entry.ended) {
                set_refusal(out, KILN_LIMIT_REFUSAL_WRONG_OWNER, "limit entry belongs to another live owner");
                return KILN_ERR_INVALID_ARGUMENT;
            }
            if (entry.has_generation && req->scope.generation < entry.generation) {
                set_refusal(out, KILN_LIMIT_REFUSAL_STALE_GENERATION, "generation is older than active entry");
                return KILN_ERR_INVALID_ARGUMENT;
            }
            if (entry.ended && entry.has_generation && req->scope.generation == entry.generation) {
                set_refusal(out, KILN_LIMIT_REFUSAL_INSTANCE_ENDED, "instance or world generation already ended");
                return KILN_ERR_INVALID_ARGUMENT;
            }
            // Cancel stale tickets from strictly older generations on this entry; reject active same-gen conflict.
            std::vector<uint64_t> stale_tickets;
            for (const auto& [tid, t] : tickets_) {
                if (t.entry_key != ek) continue;
                if (t.owner != req->owner) {
                    set_refusal(out, KILN_LIMIT_REFUSAL_WRONG_OWNER, "another owner is preparing this limit");
                    return KILN_ERR_INVALID_ARGUMENT;
                }
                if (t.generation < req->scope.generation) {
                    stale_tickets.push_back(tid);
                } else {
                    set_refusal(out, KILN_LIMIT_REFUSAL_BUSY, "another prepare transaction is already in flight");
                    return KILN_OK;
                }
            }
            for (uint64_t tid : stale_tickets) cancel_ticket_locked(tid);

            // Prepare candidate refusal helper so refusals always record diagnostics and coalesce dirty snapshots.
            const auto record_refusal = [&](uint32_t code, std::string msg) {
                set_refusal(out, code, msg);
                const bool should_flush =
                    add_refusal_locked(req->owner, std::string(key), req->scope, code, msg, req->requested_add,
                                       candidate_contributors(req->contributions, req->contribution_count));
                ++snapshot_revision_;
                lock.unlock();
                if (should_flush) flush_reports();
            };

            // External unknown prevents positive admission.
            if ((req->flags & KILN_LIMIT_PREPARE_EXTERNAL_UNKNOWN) != 0) {
                record_refusal(KILN_LIMIT_REFUSAL_EXTERNAL_UNKNOWN,
                               "external usage is unknown; refusing admission without proven room");
                return KILN_OK;
            }

            // Checked demand arithmetic: U = game_used + kiln_used + requested_add; N = U + R.
            uint64_t total_kiln = 0, total_occ = 0, total_demand = 0;
            const uint64_t eff_reserved =
                (req->flags & KILN_LIMIT_PREPARE_OVERRIDE_RESERVE) ? req->reserved : std::max(req->reserved, desc.reserve);
            uint64_t sizing_reserve = eff_reserved;
            if ((entry.generation == req->scope.generation &&
                 !limits_util::checked_add3(eff_reserved, entry.committed_prereq_reserved,
                                            entry.pending_prereq_reserved, &sizing_reserve)) ||
                !limits_util::checked_add(req->kiln_used, req->requested_add, &total_kiln) ||
                !limits_util::checked_add(req->game_used, total_kiln, &total_occ) ||
                !limits_util::checked_add(total_occ, sizing_reserve, &total_demand)) {
                record_refusal(KILN_LIMIT_REFUSAL_OVERFLOW, "checked 64-bit demand arithmetic overflow");
                return KILN_OK;
            }

            const uint64_t stock = req->stock_capacity ? req->stock_capacity : desc.stock_default;
            const uint64_t current = req->current_capacity ? req->current_capacity : stock;
            const uint64_t floor = req->floor_capacity ? req->floor_capacity : stock;
            const uint64_t cat_max = desc.max_value ? desc.max_value : UINT64_MAX;
            const uint64_t req_max = req->max_capacity ? req->max_capacity : UINT64_MAX;
            uint64_t eff_max = std::min(cat_max, req_max);

            const bool desc_active = (desc.flags & DescActiveWriter) != 0 && desc.binding != BindingMethod::None &&
                                     (desc.class_mask & ClassE) == 0;
            const bool caller_no_extend = (req->flags & KILN_LIMIT_PREPARE_NO_EXTEND) != 0;
            const bool allow_extend = desc_active && !caller_no_extend;

            uint64_t proposed_cap = 0;
            uint64_t proposed_buckets = 0;
            bool needs_ext = false;

            const uint64_t base_cap = std::max(current, floor);
            if (!allow_extend) {
                if (total_demand > base_cap || total_demand > eff_max) {
                    const uint32_t code = caller_no_extend ? KILN_LIMIT_REFUSAL_UNQUALIFIED : KILN_LIMIT_REFUSAL_NOT_EXTENDABLE;
                    std::string hint = req->reason_hint.ptr && req->reason_hint.len
                                           ? sanitize_text(std::string_view(req->reason_hint.ptr, req->reason_hint.len), 180)
                                           : std::string();
                    std::string msg = hint.empty()
                                          ? (std::string(key) + ": demand " + std::to_string(total_demand) + " exceeds fixed limit " +
                                             std::to_string(std::min(base_cap, eff_max)) + " " + unit_name(desc.unit))
                                          : hint;
                    record_refusal(code, std::move(msg));
                    return KILN_OK;
                }
                eff_max = std::min(base_cap, eff_max);
                proposed_cap = eff_max;
                needs_ext = false;
            } else {
                limits_util::SizePolicy pol{};
                pol.stock = stock;
                pol.current = current;
                pol.floor = floor;
                pol.max_representable = eff_max;
                pol.quantum = desc.quantum ? desc.quantum : 1;
                pol.added_bytes = req->requested_add;
                pol.changed = (total_kiln > 0 || req->requested_add > 0);
                pol.live_table = (req->flags & KILN_LIMIT_PREPARE_KEEP_EXISTING) != 0;
                pol.byte_heap_margin =
                    ((desc.flags & DescByteHeap) != 0) || ((req->flags & KILN_LIMIT_PREPARE_BYTE_HEAP) != 0);
                pol.double_on_grow =
                    !pol.byte_heap_margin &&
                    (((desc.flags & DescDoubleOnGrow) != 0) || ((req->flags & KILN_LIMIT_PREPARE_GROW_DOUBLE) != 0));
                pol.pow2_result = (desc.flags & DescPow2) != 0;

                const bool is_hash = desc.load_num > 0 || (desc.flags & DescLeaveOneEmpty) != 0;
                if (is_hash) {
                    limits_util::HashMapRule rule{};
                    rule.load_num = desc.load_num ? desc.load_num : 1;
                    rule.load_den = desc.load_den ? desc.load_den : 2;
                    rule.unavailable_slots = (desc.flags & DescExcludesNullSlot) ? 1u : 0u;
                    rule.leave_one_empty = (desc.flags & DescLeaveOneEmpty) != 0;
                    rule.request_is_half_buckets = (rule.load_num == 1 && rule.load_den == 2);
                    const auto hr = limits_util::compute_hash_size(total_occ, sizing_reserve, pol, rule);
                    if (hr.status != limits_util::SizeStatus::Ok) {
                        record_refusal(hr.status == limits_util::SizeStatus::Overflow ? KILN_LIMIT_REFUSAL_OVERFLOW
                                                                                      : KILN_LIMIT_REFUSAL_EXCEEDS_MAX,
                                       std::string(key) + ": demand " + std::to_string(total_demand) +
                                           " cannot fit within maximum " + std::to_string(eff_max));
                        return KILN_OK;
                    }
                    proposed_cap = hr.admissible;
                    proposed_buckets = hr.buckets;
                    needs_ext = hr.expanded;
                } else {
                    const auto sr = limits_util::compute_size(total_occ, sizing_reserve, pol);
                    if (sr.status != limits_util::SizeStatus::Ok) {
                        record_refusal(sr.status == limits_util::SizeStatus::Overflow ? KILN_LIMIT_REFUSAL_OVERFLOW
                                                                                      : KILN_LIMIT_REFUSAL_EXCEEDS_MAX,
                                       std::string(key) + ": demand " + std::to_string(total_demand) +
                                           " cannot fit within maximum " + std::to_string(eff_max));
                        return KILN_OK;
                    }
                    proposed_cap = sr.capacity;
                    needs_ext = sr.expanded;
                }
            }

            // Acquire prerequisites in stable key order; release in reverse on any failure.
            std::vector<AcquiredPrereq> acquired;
            if (req->dependency_count > 0) {
                std::vector<AcquiredPrereq> sorted;
                sorted.reserve(req->dependency_count);
                for (size_t i = 0; i < req->dependency_count; ++i) {
                    const KilnLimitDependency& dep = req->dependencies[i];
                    if (!dep.key.ptr || dep.key.len == 0) {
                        record_refusal(KILN_LIMIT_REFUSAL_PREREQUISITE_FAILED, "empty prerequisite key");
                        return KILN_OK;
                    }
                    const std::string_view dk(dep.key.ptr, dep.key.len);
                    const size_t didx = lookup_descriptor(dk);
                    if (didx == kLimitCount || !valid_scope_for(kLimitDescriptors[didx], dep.scope)) {
                        record_refusal(KILN_LIMIT_REFUSAL_PREREQUISITE_FAILED,
                                       "invalid prerequisite key or scope: " + sanitize_text(dk, 64));
                        return KILN_OK;
                    }
                    const EntryKey pek = make_entry_key(dk, dep.scope);
                    if (pek == ek) {
                        record_refusal(KILN_LIMIT_REFUSAL_PREREQUISITE_FAILED, "self-referential prerequisite");
                        return KILN_OK;
                    }
                    sorted.push_back({pek, dep.scope.generation, dep.needed_additional});
                }
                std::stable_sort(sorted.begin(), sorted.end(), [](const AcquiredPrereq& a, const AcquiredPrereq& b) {
                    return a.key < b.key;
                });
                // Merge duplicate entries in sorted dependency list (checked).
                std::vector<AcquiredPrereq> merged;
                for (const auto& p : sorted) {
                    if (!merged.empty() && merged.back().key == p.key) {
                        if (merged.back().generation != p.generation) {
                            record_refusal(KILN_LIMIT_REFUSAL_PREREQUISITE_FAILED, "conflicting prerequisite generations");
                            return KILN_OK;
                        }
                        uint64_t sum = 0;
                        if (!limits_util::checked_add(merged.back().amount, p.amount, &sum)) {
                            record_refusal(KILN_LIMIT_REFUSAL_OVERFLOW, "prerequisite reservation overflow");
                            return KILN_OK;
                        }
                        merged.back().amount = sum;
                    } else {
                        merged.push_back(p);
                    }
                }
                bool prereq_ok = true;
                std::string prereq_why;
                for (const auto& p : merged) {
                    auto it = entries_.find(p.key);
                    if (it == entries_.end() || it->second.ended || it->second.readiness != KILN_CAPACITY_VALID) {
                        prereq_ok = false;
                        prereq_why = "prerequisite not ready: " + p.key.key;
                        break;
                    }
                    if (!it->second.has_generation || it->second.generation != p.generation) {
                        prereq_ok = false;
                        prereq_why = "prerequisite generation mismatch: " + p.key.key;
                        break;
                    }
                    uint64_t used_now = 0, room = 0;
                    if (!limits_util::checked_add3(it->second.reserved, it->second.committed_prereq_reserved,
                                                    it->second.pending_prereq_reserved, &used_now) ||
                        !limits_util::checked_room(it->second.effective_capacity, it->second.game_used,
                                                   it->second.kiln_used, used_now, &room) ||
                        p.amount > room) {
                        prereq_ok = false;
                        prereq_why = "prerequisite lacks room: " + p.key.key + " (need " + std::to_string(p.amount) +
                                     ", room " + std::to_string(room) + ")";
                        break;
                    }
                }
                if (!prereq_ok) {
                    record_refusal(KILN_LIMIT_REFUSAL_PREREQUISITE_FAILED, std::move(prereq_why));
                    return KILN_OK;
                }
                acquired = std::move(merged);
            }

            // Issue ticket!
            const uint64_t ticket_id = ++next_ticket_;
            Ticket t{};
            t.id = ticket_id;
            t.owner = req->owner;
            t.entry_key = ek;
            t.desc_index = desc_idx;
            t.generation = req->scope.generation;
            t.expected_revision = entry.revision;
            t.stock_capacity = stock;
            t.proposed_capacity = proposed_cap;
            t.proposed_buckets = proposed_buckets;
            t.max_capacity = eff_max;
            t.game_used = req->game_used;
            t.kiln_used = total_kiln;
            t.reserved = eff_reserved;
            t.requested_add = req->requested_add;
            t.peak_only = ((desc.flags & DescPeakOnly) != 0) || ((req->flags & KILN_LIMIT_PREPARE_PEAK_OBSERVATION) != 0);
            t.phase = req->phase.ptr && req->phase.len
                          ? sanitize_text(std::string_view(req->phase.ptr, req->phase.len), 64)
                          : std::string("prepared");
            t.contributors = collect_contributors(req->contributions, req->contribution_count, &t.total_contributors,
                                                  &t.omitted_contributors, &t.omitted_quantity);
            t.prereqs = std::move(acquired);
            // All checks and allocations precede the first pending charge.
            const auto issued = tickets_.emplace(ticket_id, std::move(t)).first;
            for (const auto& p : issued->second.prereqs)
                entries_.at(p.key).pending_prereq_reserved += p.amount;

            out->admitted = 1;
            out->refusal_code = KILN_LIMIT_REFUSAL_NONE;
            out->needs_extension = needs_ext ? 1u : 0u;
            out->ticket = ticket_id;
            out->expected_revision = entry.revision;
            out->proposed_capacity = proposed_cap;
            out->proposed_buckets = proposed_buckets;
            out->total_demand = total_demand;
            out->headroom = proposed_cap >= total_demand ? (proposed_cap - total_demand) : 0;
        }
        return KILN_OK;
    }

    // ---- commit ----
    KilnResult commit(const KilnLimitCommit* req, uint64_t* out_revision) {
        if (!req || req->size < sizeof(KilnLimitCommit) || req->ticket == 0) return KILN_ERR_INVALID_ARGUMENT;

        uint64_t rev = 0;
        {
            std::unique_lock lock(mu_);
            if (!lock_owner(lock, req->owner)) return KILN_ERR_REVOKED;
            auto tit = tickets_.find(req->ticket);
            if (tit == tickets_.end()) return KILN_ERR_NOT_FOUND;
            Ticket& t = tit->second;
            if (t.owner != req->owner) return KILN_ERR_INVALID_ARGUMENT;

            auto eit = entries_.find(t.entry_key);
            if (eit == entries_.end()) {
                cancel_ticket_locked(req->ticket);
                return KILN_ERR_NOT_FOUND;
            }
            EntryState& entry = eit->second;
            if (entry.ended && entry.has_generation && entry.generation == t.generation) {
                cancel_ticket_locked(req->ticket);
                return KILN_ERR_INVALID_ARGUMENT;
            }
            if (entry.has_generation && t.generation < entry.generation) {
                cancel_ticket_locked(req->ticket);
                return KILN_ERR_INVALID_ARGUMENT;
            }
            if (entry.revision != t.expected_revision) {
                cancel_ticket_locked(req->ticket);
                return KILN_ERR_INVALID_ARGUMENT;
            }
            if (entry.owner != 0 && entry.owner != req->owner && !entry.ended) {
                cancel_ticket_locked(req->ticket);
                return KILN_ERR_INVALID_ARGUMENT;
            }

            const uint64_t final_game =
                req->actual_game_used == KILN_LIMIT_KEEP_PREPARED ? t.game_used : req->actual_game_used;
            const uint64_t final_kiln =
                req->actual_kiln_used == KILN_LIMIT_KEEP_PREPARED ? t.kiln_used : req->actual_kiln_used;
            const uint64_t final_res =
                req->actual_reserved == KILN_LIMIT_KEEP_PREPARED ? t.reserved : req->actual_reserved;
            const uint64_t final_cap = req->actual_capacity;
            const bool fresh = entry.has_generation && t.generation > entry.generation;
            uint64_t room = 0, charged = final_res;
            if (final_cap > t.max_capacity ||
                (!fresh && !limits_util::checked_add3(final_res, entry.committed_prereq_reserved,
                                                       entry.pending_prereq_reserved, &charged)) ||
                !limits_util::checked_room(final_cap, final_game, final_kiln, charged, &room))
                return KILN_ERR_INVALID_ARGUMENT;

            // Validate the whole set before transferring even one reservation.
            for (const auto& p : t.prereqs) {
                const auto pit = entries_.find(p.key);
                uint64_t reserved = 0;
                if (pit == entries_.end() || pit->second.generation != p.generation ||
                    pit->second.ended || pit->second.readiness != KILN_CAPACITY_VALID ||
                    pit->second.pending_prereq_reserved < p.amount ||
                    !limits_util::checked_add3(pit->second.reserved, pit->second.committed_prereq_reserved,
                                               pit->second.pending_prereq_reserved, &reserved) ||
                    !limits_util::checked_room(pit->second.effective_capacity, pit->second.game_used,
                                               pit->second.kiln_used, reserved, &room)) {
                    cancel_ticket_locked(req->ticket);
                    return KILN_ERR_INVALID_ARGUMENT;
                }
            }
            auto phase = req->phase.ptr && req->phase.len
                             ? sanitize_text(std::string_view(req->phase.ptr, req->phase.len), 64)
                             : t.phase;
            entry.held_prereqs.reserve(entry.held_prereqs.size() + t.prereqs.size());
            if (fresh) {
                retire_prereqs_locked(t.entry_key, entry);
                entry.peak_used = 0;
            }
            for (auto& p : t.prereqs) {
                auto& dep = entries_.at(p.key);
                dep.pending_prereq_reserved -= p.amount;
                dep.committed_prereq_reserved += p.amount;
                dep.revision = ++snapshot_revision_;
                entry.held_prereqs.push_back(std::move(p));
            }
            // Atomically commit all counters on this entry.
            entry.owner = req->owner;
            entry.desc_index = t.desc_index;
            entry.generation = t.generation;
            entry.has_generation = true;
            entry.ended = false;
            entry.stock_capacity = t.stock_capacity;
            entry.effective_capacity = final_cap;
            entry.game_used = final_game;
            entry.kiln_used = final_kiln;
            entry.reserved = final_res;
            entry.requested_add = t.requested_add;
            entry.expanded = ((req->flags & KILN_LIMIT_COMMIT_EXPANDED) != 0) || (final_cap > t.stock_capacity);
            entry.peak_only = t.peak_only || ((req->flags & KILN_LIMIT_COMMIT_PEAK) != 0);
            entry.peak_used = req->peak_used ? std::max(entry.peak_used, req->peak_used)
                                             : (entry.peak_only ? std::max(entry.peak_used, final_game + final_kiln) : entry.peak_used);
            entry.unknown_usage = false;
            entry.external_unknown = false;
            entry.readiness = entry.peak_only ? KILN_CAPACITY_NOT_READY : KILN_CAPACITY_VALID;
            entry.phase = std::move(phase);
            entry.reason.clear();
            entry.contributors = std::move(t.contributors);
            entry.total_contributors = t.total_contributors;
            entry.omitted_contributors = t.omitted_contributors;
            entry.omitted_quantity = t.omitted_quantity;
            rev = entry.revision = ++snapshot_revision_;
            tickets_.erase(tit);
        }
        if (out_revision) *out_revision = rev;
        flush_reports();
        return KILN_OK;
    }

    // ---- cancel ----
    KilnResult cancel(KilnOwner owner, uint64_t ticket, uint32_t refusal_code, KilnStr reason) {
        if (owner == 0 || ticket == 0) return KILN_ERR_INVALID_ARGUMENT;
        bool should_flush = false;
        {
            std::lock_guard lock(mu_);
            auto tit = tickets_.find(ticket);
            if (tit == tickets_.end()) return KILN_ERR_NOT_FOUND;
            if (tit->second.owner != owner) return KILN_ERR_INVALID_ARGUMENT;

            const bool log_refusal = refusal_code != KILN_LIMIT_REFUSAL_NONE || (reason.ptr && reason.len > 0);
            if (log_refusal) {
                const uint32_t code = refusal_code != uint32_t{KILN_LIMIT_REFUSAL_NONE}
                                          ? refusal_code
                                          : uint32_t{KILN_LIMIT_REFUSAL_BACKING_FAILED};
                const std::string msg = reason.ptr && reason.len
                                            ? sanitize_text(std::string_view(reason.ptr, reason.len), 180)
                                            : std::string(refusal_code_name(code));
                KilnLimitScope sc{tit->second.entry_key.scope_kind, tit->second.entry_key.world_kind,
                                  tit->second.generation, tit->second.entry_key.instance_id};
                should_flush = add_refusal_locked(owner, tit->second.entry_key.key, sc, code, msg,
                                                  tit->second.requested_add, {});
                ++snapshot_revision_;
            }
            cancel_ticket_locked(ticket);
        }
        if (should_flush) flush_reports();
        return KILN_OK;
    }

    // ---- observe ----
    KilnResult observe(const KilnLimitObserve* req, uint64_t* out_revision) {
        if (!req || req->size < sizeof(KilnLimitObserve) || !req->key.ptr || req->key.len == 0)
            return KILN_ERR_INVALID_ARGUMENT;
        if (req->contribution_count > 0 && !req->contributions) return KILN_ERR_INVALID_ARGUMENT;

        const std::string_view key(req->key.ptr, req->key.len);
        const size_t desc_idx = lookup_descriptor(key);
        if (desc_idx == kLimitCount) return KILN_ERR_NOT_FOUND;
        const LimitDescriptor& desc = kLimitDescriptors[desc_idx];
        if (!valid_scope_for(desc, req->scope)) return KILN_ERR_INVALID_ARGUMENT;

        uint64_t rev = 0;
        bool flush_now = false;
        {
            std::unique_lock lock(mu_);
            if (!lock_owner(lock, req->owner)) return KILN_ERR_REVOKED;
            if (!applicable(desc) || (meta_.side == KILN_SIDE_SERVER && req->scope.world_kind == KILN_WORLD_CLIENT))
                return KILN_ERR_UNAVAILABLE;
            const EntryKey ek = make_entry_key(key, req->scope);
            EntryState& entry = entries_[ek];
            if (entry.desc_index == kLimitCount) entry.desc_index = desc_idx;

            if (entry.owner != 0 && entry.owner != req->owner && !entry.ended)
                return KILN_ERR_INVALID_ARGUMENT;
            if (entry.has_generation && req->scope.generation < entry.generation) return KILN_ERR_INVALID_ARGUMENT;
            if (entry.ended && entry.has_generation && req->scope.generation == entry.generation)
                return KILN_ERR_INVALID_ARGUMENT;

            const bool keep_counts = (req->flags & KILN_LIMIT_OBSERVE_KEEP_COUNTS) != 0;
            for (auto it = tickets_.begin(); it != tickets_.end(); ++it) {
                const auto& t = it->second;
                if (t.entry_key != ek) continue;
                if (t.owner != req->owner || t.generation > req->scope.generation)
                    return KILN_ERR_INVALID_ARGUMENT;
                if (!keep_counts) cancel_ticket_locked(t.id);
                break;
            }
            if (!keep_counts) {
                if ((entry.has_generation && req->scope.generation > entry.generation) ||
                    req->readiness == KILN_CAPACITY_WORLD_ENDED) {
                    retire_prereqs_locked(ek, entry);
                    entry.peak_used = 0;
                }
                entry.owner = req->owner;
                entry.desc_index = desc_idx;
                entry.generation = req->scope.generation;
                entry.has_generation = true;
                entry.ended = (req->readiness == KILN_CAPACITY_WORLD_ENDED);
                entry.stock_capacity = req->stock_capacity ? req->stock_capacity : desc.stock_default;
                // Zero is a possible live capacity. Catalogue defaults are not a measurement.
                entry.effective_capacity = req->effective_capacity;
                entry.game_used = req->game_used;
                entry.kiln_used = req->kiln_used;
                entry.reserved = req->reserved;
                entry.requested_add = req->requested_add;
                entry.expanded = ((req->flags & KILN_LIMIT_OBSERVE_EXPANDED) != 0) ||
                                 (entry.effective_capacity > entry.stock_capacity && entry.stock_capacity > 0);
                entry.unknown_usage = (req->flags & KILN_LIMIT_OBSERVE_UNKNOWN_USAGE) != 0;
                entry.external_unknown = ((req->flags & KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN) != 0) ||
                                         req->readiness == KILN_CAPACITY_UNKNOWN_EXTERNAL;
                entry.peak_only = ((req->flags & KILN_LIMIT_OBSERVE_PEAK_ONLY) != 0) || ((desc.flags & DescPeakOnly) != 0);
                if (req->peak_used) entry.peak_used = std::max(entry.peak_used, req->peak_used);

                uint64_t room = 0;
                if (entry.external_unknown) {
                    entry.readiness = KILN_CAPACITY_UNKNOWN_EXTERNAL;
                } else if (entry.unknown_usage || entry.peak_only) {
                    entry.readiness = KILN_CAPACITY_NOT_READY;
                } else if (req->readiness == KILN_CAPACITY_VALID) {
                    uint64_t reserved = 0;
                    entry.readiness = limits_util::checked_add(entry.reserved, entry.committed_prereq_reserved, &reserved) &&
                                              limits_util::checked_room(entry.effective_capacity, entry.game_used,
                                                                        entry.kiln_used, reserved, &room)
                                          ? KILN_CAPACITY_VALID
                                          : KILN_CAPACITY_ACCOUNTING_MISMATCH;
                } else if (req->readiness <= KILN_CAPACITY_NOT_FOUND) {
                    entry.readiness = req->readiness;
                } else {
                    entry.readiness = KILN_CAPACITY_ACCOUNTING_MISMATCH;
                }
                if (entry.readiness != KILN_CAPACITY_VALID || room < entry.pending_prereq_reserved)
                    cancel_dependents_locked(ek);
                entry.phase = req->phase.ptr && req->phase.len
                                  ? sanitize_text(std::string_view(req->phase.ptr, req->phase.len), 64)
                                  : std::string();
                entry.reason = req->reason.ptr && req->reason.len
                                   ? sanitize_text(std::string_view(req->reason.ptr, req->reason.len), 180)
                                   : std::string();
                entry.contributors = collect_contributors(req->contributions, req->contribution_count,
                                                          &entry.total_contributors, &entry.omitted_contributors,
                                                          &entry.omitted_quantity);
            }
            flush_now = !keep_counts;
            if ((req->flags & KILN_LIMIT_OBSERVE_REFUSAL) != 0) {
                const uint32_t code = req->refusal_code != uint32_t{KILN_LIMIT_REFUSAL_NONE}
                                          ? req->refusal_code
                                          : uint32_t{KILN_LIMIT_REFUSAL_NOT_EXTENDABLE};
                const std::string msg = req->reason.ptr && req->reason.len
                                            ? sanitize_text(std::string_view(req->reason.ptr, req->reason.len), 180)
                                            : std::string(refusal_code_name(code));
                if (add_refusal_locked(req->owner, std::string(key), req->scope, code, msg, req->requested_add,
                                       candidate_contributors(req->contributions, req->contribution_count)))
                    flush_now = true;
            }
            ++snapshot_revision_;
            if (!keep_counts) entry.revision = snapshot_revision_;
            rev = entry.revision;
        }
        if (out_revision) *out_revision = rev;
        if (flush_now) flush_reports();
        return KILN_OK;
    }

    // ---- end ----
    KilnResult end(KilnOwner owner, KilnStr key_s, const KilnLimitScope* scope) {
        if (owner == 0 || !scope) return KILN_ERR_INVALID_ARGUMENT;
        const std::string_view key = (key_s.ptr && key_s.len) ? std::string_view(key_s.ptr, key_s.len) : std::string_view();
        if (!key.empty() && lookup_descriptor(key) == kLimitCount) return KILN_ERR_NOT_FOUND;

        bool matched = false;
        {
            std::lock_guard lock(mu_);
            if (meta_.closed) return KILN_ERR_REVOKED;
            // Cancel matching in-flight tickets first.
            std::vector<uint64_t> cancel_ids;
            for (const auto& [id, t] : tickets_) {
                if (t.owner != owner) continue;
                if (!key.empty() && t.entry_key.key != key) continue;
                if (t.entry_key.scope_kind != scope->scope_kind || t.entry_key.world_kind != scope->world_kind ||
                    t.entry_key.instance_id != scope->instance_id)
                    continue;
                if (t.generation != scope->generation) continue;
                cancel_ids.push_back(id);
            }
            for (uint64_t id : cancel_ids) {
                const auto& t = tickets_.at(id);
                // An end during the very first prepare must retire that generation too.
                auto& e = entries_.at(t.entry_key);
                e.owner = owner;
                e.generation = t.generation;
                e.has_generation = true;
                cancel_ticket_locked(id);
                matched = true;
            }

            // Retire matching committed entries.
            for (auto& [ek, e] : entries_) {
                if (e.owner != owner) continue;
                if (!key.empty() && ek.key != key) continue;
                if (ek.scope_kind != scope->scope_kind || ek.world_kind != scope->world_kind ||
                    ek.instance_id != scope->instance_id)
                    continue;
                if (e.generation != scope->generation) continue;
                retire_prereqs_locked(ek, e);
                e.ended = true;
                e.readiness = ek.scope_kind == KILN_LIMIT_SCOPE_WORLD ? KILN_CAPACITY_WORLD_ENDED : KILN_CAPACITY_NOT_READY;
                e.revision = ++snapshot_revision_;
                matched = true;
            }
            if (matched) ++snapshot_revision_;
        }
        if (matched) flush_reports();
        return matched ? KILN_OK : KILN_ERR_NOT_FOUND;
    }

    // ---- owner_gone ----
    void owner_gone(KilnOwner owner) {
        if (owner == 0) return;
        bool changed = false;
        {
            std::lock_guard lock(mu_);
            ++owner_epoch_;
            if (meta_.closed) return;
            for (auto it = tickets_.begin(); it != tickets_.end();) {
                const auto& t = (it++)->second;
                if (t.owner == owner) {
                    cancel_ticket_locked(t.id);
                    changed = true;
                }
            }
            for (auto& [ek, e] : entries_) {
                if (e.owner != owner) continue;
                retire_prereqs_locked(ek, e);
                const auto revision = e.revision + 1;
                e = EntryState{};
                e.revision = revision;
                changed = true;
            }
            if (changed) ++snapshot_revision_;
        }
        if (changed) flush_reports();
    }

    // ---- get_room (public kiln.limits v1 query) ----
    KilnResult get_room(KilnStr name_s, uint32_t world_kind, KilnCapacityInfo* out) const {
        if (!capacity::valid_out(out) || !name_s.ptr || name_s.len == 0) return KILN_ERR_INVALID_ARGUMENT;
        if (world_kind != KILN_CAPACITY_NO_WORLD_KIND && world_kind != KILN_WORLD_SERVER &&
            world_kind != KILN_WORLD_CLIENT)
            return KILN_ERR_INVALID_ARGUMENT;

        const std::string_view name(name_s.ptr, name_s.len);
        if (!detail::valid_runtime_key(name)) return KILN_ERR_INVALID_ARGUMENT;
        const size_t desc_idx = lookup_descriptor(name);
        if (desc_idx == kLimitCount) {
            const capacity::Scope sc = world_kind == KILN_CAPACITY_NO_WORLD_KIND
                                           ? capacity::Scope::process()
                                           : capacity::Scope::world(world_kind, 0);
            capacity::not_ready(out, KILN_CAPACITY_NOT_FOUND, sc, 0, false);
            return KILN_OK;
        }
        const LimitDescriptor& desc = kLimitDescriptors[desc_idx];
        const bool world_scoped = desc.scope == ScopeKind::World;
        if (world_scoped && world_kind == KILN_CAPACITY_NO_WORLD_KIND) return KILN_ERR_INVALID_ARGUMENT;
        if (!world_scoped && world_kind != KILN_CAPACITY_NO_WORLD_KIND) return KILN_ERR_INVALID_ARGUMENT;

        std::lock_guard lock(mu_);
        const auto scope = world_scoped ? capacity::Scope::world(world_kind, 0) : capacity::Scope::process();
        if (!applicable(desc)) {
            capacity::not_ready(out, KILN_CAPACITY_NOT_FOUND, scope, 0);
            return KILN_OK;
        }
        if (meta_.side == KILN_SIDE_SERVER && world_kind == KILN_WORLD_CLIENT) {
            capacity::not_ready(out, KILN_CAPACITY_NO_WORLD, scope, 0);
            return KILN_OK;
        }
        // Search just the requested key. Revisions are comparable across renderer instances.
        const EntryState* best = nullptr;
        const EntryKey* best_key = nullptr;
        for (auto it = entries_.lower_bound(name); it != entries_.end() && it->first.key == name; ++it) {
            const auto& [ek, e] = *it;
            if (!e.has_generation || meta_.closed) continue;
            if (world_scoped) {
                if (ek.scope_kind != KILN_LIMIT_SCOPE_WORLD || ek.world_kind != world_kind) continue;
            } else {
                if (ek.scope_kind == KILN_LIMIT_SCOPE_WORLD) continue;
            }
            if (!best || (!e.ended && best->ended) || (e.ended == best->ended && e.revision > best->revision)) {
                best = &e;
                best_key = &ek;
            }
        }
        if (!best) {
            const capacity::Scope sc =
                world_scoped ? capacity::Scope::world(world_kind, 0) : capacity::Scope::process();
            capacity::not_ready(out, world_scoped ? KILN_CAPACITY_NO_WORLD : KILN_CAPACITY_NOT_READY, sc, 0, false);
            return KILN_OK;
        }
        const capacity::Scope sc =
            world_scoped ? capacity::Scope::world(best_key->world_kind, best->generation) : capacity::Scope::process();
        if (best->ended) {
            capacity::not_ready(out, world_scoped ? KILN_CAPACITY_WORLD_ENDED : KILN_CAPACITY_NOT_READY, sc,
                                best->revision, best->expanded);
            return KILN_OK;
        }
        if (best->external_unknown || best->readiness == KILN_CAPACITY_UNKNOWN_EXTERNAL) {
            capacity::not_ready(out, KILN_CAPACITY_UNKNOWN_EXTERNAL, sc, best->revision, best->expanded);
            return KILN_OK;
        }
        if (best->peak_only || best->unknown_usage || best->readiness != KILN_CAPACITY_VALID) {
            capacity::not_ready(out,
                                best->readiness == uint32_t{KILN_CAPACITY_VALID} ? uint32_t{KILN_CAPACITY_NOT_READY}
                                                                                 : best->readiness,
                                sc, best->revision, best->expanded);
            return KILN_OK;
        }
        // Only committed charges belong to the public revision. Pending ones constrain prepare().
        uint64_t eff_reserved = 0;
        if (!limits_util::checked_add(best->reserved, best->committed_prereq_reserved, &eff_reserved)) {
            capacity::not_ready(out, KILN_CAPACITY_ACCOUNTING_MISMATCH, sc, best->revision, best->expanded);
            return KILN_OK;
        }
        // capacity::publish enforces 64-bit sum <= capacity and u32 narrowing without saturation/wrapping.
        capacity::publish(out, best->effective_capacity, best->game_used, best->kiln_used, eff_reserved, sc,
                          best->revision, best->expanded);
        return KILN_OK;
    }

    // ---- Snapshot JSON (kiln/state/limits.json, format 1) ----
    std::string snapshot_json() const {
        Snapshot snapshot;
        {
            std::lock_guard lock(mu_);
            snapshot = {meta_, snapshot_revision_, entries_, refusals_};
        }
        return serialize(snapshot);
    }

private:
    struct EntryKey {
        std::string key;
        uint32_t scope_kind = 0;
        uint32_t world_kind = KILN_CAPACITY_NO_WORLD_KIND;
        uint32_t instance_id = 0;
        auto operator<=>(const EntryKey&) const = default;
    };

    struct EntryLess {
        using is_transparent = void;
        bool operator()(const EntryKey& a, const EntryKey& b) const { return a < b; }
        bool operator()(const EntryKey& a, std::string_view b) const { return a.key < b; }
        bool operator()(std::string_view a, const EntryKey& b) const { return a < b.key; }
    };

    struct Contributor {
        std::string name;
        uint64_t quantity = 0;
        bool external = false;
    };

    struct AcquiredPrereq {
        EntryKey key;
        uint32_t generation = 0;
        uint64_t amount = 0;
    };

    struct EntryState {
        size_t desc_index = kLimitCount;
        KilnOwner owner = 0;
        uint32_t generation = 0;
        bool has_generation = false;
        bool ended = false;
        uint64_t revision = 0;
        uint64_t stock_capacity = 0;
        uint64_t effective_capacity = 0;
        uint64_t game_used = 0;
        uint64_t kiln_used = 0;
        uint64_t reserved = 0;
        uint64_t pending_prereq_reserved = 0;
        uint64_t committed_prereq_reserved = 0;
        uint64_t peak_used = 0;
        uint64_t requested_add = 0;
        uint32_t readiness = KILN_CAPACITY_NOT_READY;
        bool expanded = false;
        bool peak_only = false;
        bool unknown_usage = false;
        bool external_unknown = false;
        std::string phase;
        std::string reason;
        std::vector<Contributor> contributors;
        size_t total_contributors = 0;
        size_t omitted_contributors = 0;
        uint64_t omitted_quantity = 0;
        std::vector<AcquiredPrereq> held_prereqs;
    };

    struct Ticket {
        uint64_t id = 0;
        KilnOwner owner = 0;
        EntryKey entry_key;
        size_t desc_index = kLimitCount;
        uint32_t generation = 0;
        uint64_t expected_revision = 0;
        uint64_t stock_capacity = 0;
        uint64_t proposed_capacity = 0;
        uint64_t proposed_buckets = 0;
        uint64_t max_capacity = UINT64_MAX;
        uint64_t game_used = 0;
        uint64_t kiln_used = 0;
        uint64_t reserved = 0;
        uint64_t requested_add = 0;
        bool peak_only = false;
        std::string phase;
        std::vector<Contributor> contributors;
        size_t total_contributors = 0;
        size_t omitted_contributors = 0;
        uint64_t omitted_quantity = 0;
        std::vector<AcquiredPrereq> prereqs;
    };

    struct RefusalRecord {
        KilnOwner owner = 0;
        std::string owner_name;
        std::string key;
        uint32_t scope_kind = 0;
        uint32_t world_kind = KILN_CAPACITY_NO_WORLD_KIND;
        uint32_t generation = 0;
        uint32_t instance_id = 0;
        uint32_t code = 0;
        std::string reason;
        uint64_t requested_add = 0;
        uint64_t occurrences = 1;
        std::vector<Contributor> refused_contributors;
    };

    static KilnStr make_kstr(std::string_view s) noexcept {
        return s.empty() ? KilnStr{nullptr, 0} : KilnStr{s.data(), s.size()};
    }

    // Registry calls take their own lock. A revocation may finish before we reacquire
    // ours, so validate again if a retirement overlapped the callback.
    bool lock_owner(std::unique_lock<std::mutex>& lock, KilnOwner owner) const {
        if (!owner || meta_.closed) return false;
        const auto boot = boot_epoch_;
        for (;;) {
            const auto epoch = owner_epoch_;
            lock.unlock();
            const bool alive = !owner_alive_ || owner_alive_(owner);
            lock.lock();
            if (!alive || boot != boot_epoch_ || meta_.closed) return false;
            if (epoch == owner_epoch_) return true;
        }
    }

    struct Snapshot {
        EngineMeta meta;
        uint64_t revision;
        std::map<EntryKey, EntryState, EntryLess> entries;
        std::vector<RefusalRecord> refusals;
    };

    // Exactly one publisher drains changes in revision order. A concurrent or reentrant
    // change requests another pass. Neither formatting nor either callback holds mu_.
    void flush_reports() noexcept {
        std::unique_lock lock(mu_);
        if (!reporting_enabled_ || !sink_) return;
        dirty_ = true;
        if (publishing_) return;
        publishing_ = true;
        while (dirty_ && reporting_enabled_) {
            dirty_ = false;
            try {
                auto sink = sink_;
                lock.unlock();
                sink(snapshot_json());
            } catch (...) {
                // Diagnostics must never change a successful transaction's result.
            }
            if (!lock.owns_lock()) lock.lock();
        }
        publishing_ = false;
    }

    bool applicable(const LimitDescriptor& d) const {
        const uint32_t side = meta_.side == KILN_SIDE_SERVER ? KILN_LIMIT_SIDE_SERVER : KILN_LIMIT_SIDE_CLIENT;
        return (static_cast<uint32_t>(d.side) & side) != 0;
    }

    static bool valid_scope_for(const LimitDescriptor& d, const KilnLimitScope& s) noexcept {
        if (d.scope == ScopeKind::World) {
            return s.scope_kind == KILN_LIMIT_SCOPE_WORLD &&
                   (s.world_kind == KILN_WORLD_SERVER || s.world_kind == KILN_WORLD_CLIENT) && s.generation > 0;
        }
        if (d.scope == ScopeKind::Process) {
            return s.scope_kind == KILN_LIMIT_SCOPE_PROCESS && s.world_kind == KILN_CAPACITY_NO_WORLD_KIND;
        }
        return (s.scope_kind == KILN_LIMIT_SCOPE_INSTANCE || s.scope_kind == KILN_LIMIT_SCOPE_PROCESS) &&
               (s.world_kind == KILN_CAPACITY_NO_WORLD_KIND || s.world_kind == KILN_WORLD_SERVER ||
                s.world_kind == KILN_WORLD_CLIENT);
    }

    static EntryKey make_entry_key(std::string_view key, const KilnLimitScope& s) {
        return {std::string(key), s.scope_kind, s.world_kind, s.instance_id};
    }

    static void init_reply(KilnLimitPrepareReply* out) noexcept {
        const uint32_t sz = out->size;
        std::memset(out, 0, sizeof *out);
        out->size = sz;
    }

    static void set_refusal(KilnLimitPrepareReply* out, uint32_t code, std::string_view msg) noexcept {
        out->admitted = 0;
        out->refusal_code = code;
        out->ticket = 0;
        const size_t n = std::min(msg.size(), sizeof(out->reason) - 1);
        if (n > 0) std::memcpy(out->reason, msg.data(), n);
        out->reason[n] = '\0';
    }

    static std::vector<Contributor> collect_contributors(const KilnLimitContribution* raw, size_t count,
                                                         size_t* out_total, size_t* out_omitted,
                                                         uint64_t* out_omitted_qty) {
        std::map<std::pair<std::string, bool>, uint64_t> merged;
        for (size_t i = 0; i < count; ++i) {
            const auto& c = raw[i];
            if ((c.flags & (KILN_LIMIT_CONTRIB_GAME | KILN_LIMIT_CONTRIB_CLAIMANT)) != 0) continue;
            const bool ext = (c.flags & KILN_LIMIT_CONTRIB_EXTERNAL) != 0;
            std::string nm = c.contributor.ptr && c.contributor.len
                                 ? sanitize_text(std::string_view(c.contributor.ptr, c.contributor.len), kMaxContributorName)
                                 : std::string();
            if (nm.empty()) nm = ext ? "external" : "unknown";
            auto& slot = merged[{std::move(nm), ext}];
            uint64_t sum = 0;
            slot = limits_util::checked_add(slot, c.quantity, &sum) ? sum : UINT64_MAX;
        }
        std::vector<Contributor> list;
        list.reserve(merged.size());
        for (const auto& [k, qty] : merged) list.push_back({k.first, qty, k.second});
        std::sort(list.begin(), list.end(), [](const Contributor& a, const Contributor& b) {
            if (a.quantity != b.quantity) return a.quantity > b.quantity;
            if (a.name != b.name) return a.name < b.name;
            return a.external < b.external;
        });
        *out_total = list.size();
        *out_omitted = 0;
        *out_omitted_qty = 0;
        if (list.size() > kMaxContributorsShown) {
            *out_omitted = list.size() - kMaxContributorsShown;
            for (size_t i = kMaxContributorsShown; i < list.size(); ++i) {
                uint64_t sum = 0;
                *out_omitted_qty = limits_util::checked_add(*out_omitted_qty, list[i].quantity, &sum) ? sum : UINT64_MAX;
            }
            list.resize(kMaxContributorsShown);
        }
        return list;
    }

    static std::vector<Contributor> candidate_contributors(const KilnLimitContribution* raw, size_t count) {
        std::vector<Contributor> out;
        for (size_t i = 0; i < count && out.size() < 4; ++i) {
            if ((raw[i].flags & KILN_LIMIT_CONTRIB_CANDIDATE) == 0) continue;
            std::string nm = raw[i].contributor.ptr && raw[i].contributor.len
                                 ? sanitize_text(std::string_view(raw[i].contributor.ptr, raw[i].contributor.len),
                                                 kMaxContributorName)
                                 : std::string("unknown");
            out.push_back({std::move(nm), raw[i].quantity, (raw[i].flags & KILN_LIMIT_CONTRIB_EXTERNAL) != 0});
        }
        return out;
    }

    void cancel_ticket_locked(uint64_t id) {
        auto it = tickets_.find(id);
        if (it == tickets_.end()) return;
        // Release acquired prerequisite reservations in REVERSE order.
        for (size_t i = it->second.prereqs.size(); i-- > 0;) {
            const auto& p = it->second.prereqs[i];
            auto pit = entries_.find(p.key);
            if (pit != entries_.end() && pit->second.pending_prereq_reserved >= p.amount)
                pit->second.pending_prereq_reserved -= p.amount;
        }
        tickets_.erase(it);
    }

    void cancel_dependents_locked(const EntryKey& key) {
        for (auto it = tickets_.begin(); it != tickets_.end();) {
            const auto& t = (it++)->second;
            if (std::any_of(t.prereqs.begin(), t.prereqs.end(), [&](const auto& p) { return p.key == key; }))
                cancel_ticket_locked(t.id);
        }
    }

    void retire_prereqs_locked(const EntryKey& key, EntryState& e) {
        cancel_dependents_locked(key);
        // A consumer from this generation must never free a later generation's room.
        if (e.committed_prereq_reserved) {
            for (auto& [_, consumer] : entries_) {
                std::erase_if(consumer.held_prereqs, [&](const auto& p) { return p.key == key; });
            }
            e.committed_prereq_reserved = 0;
        }
        for (size_t i = e.held_prereqs.size(); i-- > 0;) {
            const auto& p = e.held_prereqs[i];
            auto pit = entries_.find(p.key);
            if (pit != entries_.end() && pit->second.generation == p.generation &&
                pit->second.committed_prereq_reserved >= p.amount) {
                pit->second.committed_prereq_reserved -= p.amount;
                if (p.amount > 0) pit->second.revision = ++snapshot_revision_;
            }
        }
        e.held_prereqs.clear();
    }

    bool add_refusal_locked(KilnOwner owner, std::string key, const KilnLimitScope& sc, uint32_t code,
                            const std::string& reason, uint64_t requested_add, std::vector<Contributor> refused_c) {
        for (auto& r : refusals_) {
            if (r.owner == owner && r.key == key && r.code == code && r.reason == reason &&
                r.generation == sc.generation && r.world_kind == sc.world_kind && r.instance_id == sc.instance_id) {
                ++r.occurrences;
                r.requested_add = requested_add;
                if (!refused_c.empty()) r.refused_contributors = std::move(refused_c);
                return (r.occurrences & (r.occurrences - 1)) == 0;  // 2, 4, 8, ...
            }
        }
        if (refusals_.size() >= kMaxRefusals) return false;
        RefusalRecord rec{};
        rec.owner = owner;
        rec.owner_name = kLimitDescriptors[lookup_descriptor(key)].owner;
        rec.key = std::move(key);
        rec.scope_kind = sc.scope_kind;
        rec.world_kind = sc.world_kind;
        rec.generation = sc.generation;
        rec.instance_id = sc.instance_id;
        rec.code = code;
        rec.reason = reason;
        rec.requested_add = requested_add;
        rec.occurrences = 1;
        rec.refused_contributors = std::move(refused_c);
        refusals_.push_back(std::move(rec));
        return true;
    }

    std::string serialize(const Snapshot& snapshot) const {
        const auto& [meta, revision, entries, refusals] = snapshot;
        const std::string written = utc_now_ ? utc_now_() : std::string();
        std::string j;
        j.reserve(4096);
        j += "{\n  \"format\": 1,\n";
        j += "  \"kiln\": \"" + json_escape(meta.kiln_version) + "\",\n";
        j += "  \"pid\": " + std::to_string(meta.pid) + ",\n";
        j += "  \"written\": \"" + json_escape(written) + "\",\n";
        if (!meta.boot_id.empty()) j += "  \"bootId\": \"" + json_escape(meta.boot_id) + "\",\n";
        if (!meta.boot_started.empty()) j += "  \"bootStarted\": \"" + json_escape(meta.boot_started) + "\",\n";
        j += "  \"side\": \"" + std::string(meta.side == KILN_SIDE_SERVER ? "server" : "client") + "\",\n";
        j += "  \"exe\": {\"sha256\": \"" + json_escape(meta.exe_sha256) + "\", \"verified\": " +
             (meta.verified ? "true" : "false") + "},\n";
        j += "  \"hooks\": " + std::string(meta.hooks ? "true" : "false") + ",\n";
        j += "  \"closed\": " + std::string(meta.closed ? "true" : "false") + ",\n";
        j += "  \"revision\": " + std::to_string(revision) + ",\n";

        // Emit observed/active entries in deterministic EntryKey order, followed by applicable unobserved tracked limits.
        const uint32_t side_bit =
            meta.side == KILN_SIDE_SERVER ? uint32_t{KILN_LIMIT_SIDE_SERVER} : uint32_t{KILN_LIMIT_SIDE_CLIENT};
        std::array<bool, kLimitCount> observed_desc{};
        j += "  \"limits\": [";
        bool first = true;
        // Leave one MiB of the reader's four for the bounded refusal list and JSON tail.
        // Stop only between complete rows, and make omissions explicit.
        constexpr size_t row_budget = 3 * 1024 * 1024;
        size_t omitted = 0;
        for (const auto& [ek, e] : entries) {
            if (!e.has_generation || e.desc_index >= kLimitCount) continue;
            const LimitDescriptor& d = kLimitDescriptors[e.desc_index];
            if ((static_cast<uint32_t>(d.side) & side_bit) == 0) continue;
            observed_desc[e.desc_index] = true;
            if (j.size() >= row_budget) {
                ++omitted;
                continue;
            }
            if (!first) j += ",";
            first = false;
            const uint64_t eff_res =
                (e.reserved <= UINT64_MAX - e.committed_prereq_reserved) ? (e.reserved + e.committed_prereq_reserved) : UINT64_MAX;
            uint64_t room = 0;
            const bool have_room = !e.ended && !e.unknown_usage && !e.external_unknown && !e.peak_only &&
                                   e.readiness == KILN_CAPACITY_VALID &&
                                   limits_util::checked_room(e.effective_capacity, e.game_used, e.kiln_used, eff_res, &room);
            j += "\n    {";
            j += "\"key\":\"" + json_escape(ek.key) + "\"";
            j += ",\"displayName\":\"" + json_escape(d.display_name) + "\"";
            j += ",\"owner\":\"" + json_escape(d.owner) + "\"";
            j += ",\"unit\":\"" + json_escape(unit_name(d.unit)) + "\"";
            j += ",\"scope\":\"" + std::string(scope_name(ek.scope_kind)) + "\"";
            if (ek.world_kind == KILN_WORLD_SERVER) j += ",\"world\":\"server\"";
            else if (ek.world_kind == KILN_WORLD_CLIENT) j += ",\"world\":\"client\"";
            j += ",\"generation\":" + std::to_string(e.generation);
            j += ",\"instance\":" + std::to_string(ek.instance_id);
            j += ",\"ended\":" + std::string(e.ended ? "true" : "false");
            j += ",\"revision\":" + std::to_string(e.revision);
            j += ",\"readiness\":\"" + std::string(readiness_name(e.readiness)) + "\"";
            j += ",\"expanded\":" + std::string(e.expanded ? "true" : "false");
            j += ",\"peakOnly\":" + std::string(e.peak_only ? "true" : "false");
            j += ",\"unknownUsage\":" + std::string(e.unknown_usage ? "true" : "false");
            j += ",\"stockCapacity\":" + std::to_string(e.stock_capacity);
            j += ",\"effectiveCapacity\":" + std::to_string(e.effective_capacity);
            j += ",\"gameUsed\":" + std::to_string(e.game_used);
            j += ",\"kilnUsed\":" + std::to_string(e.kiln_used);
            j += ",\"reserved\":" + std::to_string(eff_res);
            if (have_room) j += ",\"room\":" + std::to_string(room);
            else j += ",\"room\":null";
            if (e.peak_used > 0 || e.peak_only) j += ",\"peakUsed\":" + std::to_string(e.peak_used);
            if (e.requested_add > 0) j += ",\"requestedAdd\":" + std::to_string(e.requested_add);
            if (!e.phase.empty()) j += ",\"phase\":\"" + json_escape(e.phase) + "\"";
            if (!e.reason.empty()) j += ",\"reason\":\"" + json_escape(e.reason) + "\"";
            j += ",\"contributors\":[";
            for (size_t i = 0; i < e.contributors.size(); ++i) {
                if (i) j += ",";
                j += "{\"name\":\"" + json_escape(e.contributors[i].name) + "\",\"quantity\":" +
                     std::to_string(e.contributors[i].quantity) +
                     (e.contributors[i].external ? ",\"external\":true" : "") + "}";
            }
            j += "]";
            if (e.omitted_contributors > 0) {
                j += ",\"totalContributors\":" + std::to_string(e.total_contributors);
                j += ",\"omittedContributors\":" + std::to_string(e.omitted_contributors);
                j += ",\"omittedQuantity\":" + std::to_string(e.omitted_quantity);
            }
            j += "}";
        }
        // Emit applicable non-family tracked limits not yet observed on this side so offline reports show unknown rows.
        for (size_t i = 0; i < kLimitCount; ++i) {
            if (observed_desc[i]) continue;
            const LimitDescriptor& d = kLimitDescriptors[i];
            if ((d.flags & DescFamily) != 0) continue;
            if ((static_cast<uint32_t>(d.side) & side_bit) == 0) continue;
            if (d.decision == Decision::NameOnly) continue;
            if (j.size() >= row_budget) {
                ++omitted;
                continue;
            }
            if (!first) j += ",";
            first = false;
            j += "\n    {";
            j += "\"key\":\"" + json_escape(d.key) + "\"";
            j += ",\"displayName\":\"" + json_escape(d.display_name) + "\"";
            j += ",\"owner\":\"" + json_escape(d.owner) + "\"";
            j += ",\"unit\":\"" + json_escape(unit_name(d.unit)) + "\"";
            j += ",\"scope\":\"" + std::string(scope_name(static_cast<uint32_t>(d.scope))) + "\"";
            j += ",\"generation\":0,\"instance\":0,\"ended\":false,\"revision\":0";
            j += ",\"readiness\":\"not_ready\",\"expanded\":false";
            j += ",\"peakOnly\":" + std::string((d.flags & DescPeakOnly) ? "true" : "false");
            j += ",\"unknownUsage\":true";
            j += ",\"stockCapacity\":" + std::to_string(d.stock_default);
            j += ",\"effectiveCapacity\":" + std::to_string(d.stock_default);
            j += ",\"gameUsed\":0,\"kilnUsed\":0,\"reserved\":" + std::to_string(d.reserve);
            j += ",\"room\":null,\"phase\":\"waiting for observation\",\"contributors\":[]";
            j += "}";
        }
        j += first ? "],\n" : "\n  ],\n";

        if (omitted) j += "  \"omittedLimits\": " + std::to_string(omitted) + ",\n";
        j += "  \"refusals\": [";
        bool rfirst = true;
        for (const auto& r : refusals) {
            if (!rfirst) j += ",";
            rfirst = false;
            j += "\n    {";
            j += "\"key\":\"" + json_escape(r.key) + "\"";
            j += ",\"owner\":\"" + json_escape(r.owner_name) + "\"";
            j += ",\"scope\":\"" + std::string(scope_name(r.scope_kind)) + "\"";
            if (r.world_kind == KILN_WORLD_SERVER) j += ",\"world\":\"server\"";
            else if (r.world_kind == KILN_WORLD_CLIENT) j += ",\"world\":\"client\"";
            j += ",\"generation\":" + std::to_string(r.generation);
            j += ",\"instance\":" + std::to_string(r.instance_id);
            j += ",\"code\":\"" + std::string(refusal_code_name(r.code)) + "\"";
            j += ",\"reason\":\"" + json_escape(r.reason) + "\"";
            j += ",\"requestedAdd\":" + std::to_string(r.requested_add);
            j += ",\"occurrences\":" + std::to_string(r.occurrences);
            if (!r.refused_contributors.empty()) {
                j += ",\"contributors\":[";
                for (size_t i = 0; i < r.refused_contributors.size(); ++i) {
                    if (i) j += ",";
                    j += "{\"name\":\"" + json_escape(r.refused_contributors[i].name) + "\",\"quantity\":" +
                         std::to_string(r.refused_contributors[i].quantity) + "}";
                }
                j += "]";
            }
            j += "}";
        }
        j += rfirst ? "]\n}\n" : "\n  ]\n}\n";
        return j;
    }

    mutable std::mutex mu_;
    OwnerAliveFn owner_alive_;
    ReportSinkFn sink_;
    UtcNowFn utc_now_;
    EngineMeta meta_;
    bool reporting_enabled_ = false;
    bool dirty_ = false;
    bool publishing_ = false;
    uint64_t boot_epoch_ = 0;
    uint64_t owner_epoch_ = 0;
    uint64_t snapshot_revision_ = 0;
    uint64_t next_ticket_ = 0;
    std::map<EntryKey, EntryState, EntryLess> entries_;
    std::map<uint64_t, Ticket> tickets_;
    std::vector<RefusalRecord> refusals_;
};

}  // namespace kiln::limits
