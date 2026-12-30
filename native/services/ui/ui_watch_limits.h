// SPDX-License-Identifier: MIT
// gate: exempt kiln record (reads through the caller's guarded copy, offsets from sigdb; writes no game memory)
// How full the game's five fixed UI tables are (LIMITS.md row 131, docs/re/game-ui.md "The widget limit"). Nobody knows
// their usual counts in a clean game yet, so only the two whose full table is known to lose clicks have a log line, and
// only when they are full. `read(dst, address, bytes)` is a guarded copy; a failed or odd read is no count.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#include "../../core/src/limits_watch.h"

namespace kui::watch {

inline constexpr size_t kUiTables = 5;

struct UiTableNames {
    const char* key;      // ui.widgets.*
    const char* offset;   // sigdb: from the UiContext, the last one from its styles object
    const char* stock;    // sigdb: the game's own size
};
inline constexpr std::array<UiTableNames, kUiTables> kUiTableNames{{
    {"ui.widgets.records", "ui/ctx.map_records", "ui/widgets.cap_records"},
    {"ui.widgets.hit", "ui/ctx.map_hit", "ui/widgets.cap_hit"},
    {"ui.widgets.press", "ui/ctx.map_press", "ui/widgets.cap_press"},
    {"ui.widgets.layout", "ui/ctx.map_layout", "ui/widgets.cap_layout"},
    {"ui.widgets.styles", "ui/styles.map", "ui/widgets.cap_styles"},
}};

struct UiTablesLayout {
    int64_t frame_arg = 0;  // from the game's UI system to what the frame's callback gets
    int64_t context = 0;    // UI system: its UiContext
    int64_t styles = 0;     // UiContext: its styles object
    int64_t max = 0;        // table: the entries it takes
    int64_t count = 0;      // table: the entries in it
    std::array<int64_t, kUiTables> table{};
    std::array<int64_t, kUiTables> stock{};
};

// False on a build without them; then nothing is ever read.
template <typename Constant>
bool ui_tables_layout(Constant&& constant, UiTablesLayout* out) {
    UiTablesLayout l;
    bool ok = constant("ui/sys.frame_arg", &l.frame_arg) && constant("ui/sys.context", &l.context) &&
              constant("ui/ctx.styles_obj", &l.styles) && constant("ui/hmap.max", &l.max) && constant("ui/hmap.count", &l.count);
    for (size_t i = 0; ok && i < kUiTables; ++i)
        ok = constant(kUiTableNames[i].offset, &l.table[i]) && constant(kUiTableNames[i].stock, &l.stock[i]) && l.stock[i] > 0;
    if (ok) *out = l;
    return ok;
}

// One count per table; capacity 0 where a table did not read as its own.
template <typename Read>
std::array<kiln::limits::WatchSample, kUiTables> read_ui_tables(Read&& read, uintptr_t frame_arg, const UiTablesLayout& l) {
    std::array<kiln::limits::WatchSample, kUiTables> out{};
    uintptr_t context = 0, styles = 0;
    if (!read(&context, frame_arg - static_cast<uintptr_t>(l.frame_arg) + static_cast<uintptr_t>(l.context), sizeof context) ||
        !context)
        return out;
    if (!read(&styles, context + static_cast<uintptr_t>(l.styles), sizeof styles)) styles = 0;
    for (size_t i = 0; i < kUiTables; ++i) {
        const uintptr_t object = i + 1 == kUiTables ? styles : context;
        const uintptr_t table = object + static_cast<uintptr_t>(l.table[i]);
        uint32_t max = 0, count = 0;
        if (!object || !read(&max, table + static_cast<uintptr_t>(l.max), sizeof max) ||
            !read(&count, table + static_cast<uintptr_t>(l.count), sizeof count) || max != l.stock[i] || count > max)
            continue;
        out[i].capacity = max;
        out[i].used = count;
    }
    return out;
}

}  // namespace kui::watch
