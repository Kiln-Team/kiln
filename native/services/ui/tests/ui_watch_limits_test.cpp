// SPDX-License-Identifier: MIT
// The game's five fixed UI tables (ui_watch_limits.h, LIMITS.md row 131) read from a laid-out UI system.
#include "../ui_watch_limits.h"
#include "limits_watch_check.h"

using namespace kui::watch;
using watchtest::Constants;
using watchtest::Memory;

namespace {

constexpr uintptr_t kSystem = 0x100000, kContext = 0x200000, kStyles = 0x300000;
constexpr uintptr_t kFrameArg = kSystem + 0x10;
const Constants kConstants{{"ui/sys.frame_arg", 0x10},       {"ui/sys.context", 0x40},        {"ui/ctx.styles_obj", 0x20},
                           {"ui/hmap.max", 0x18},            {"ui/hmap.count", 0x1c},         {"ui/ctx.map_records", 0x100},
                           {"ui/ctx.map_hit", 0x140},        {"ui/ctx.map_press", 0x180},     {"ui/ctx.map_layout", 0x1c0},
                           {"ui/styles.map", 0x80},          {"ui/widgets.cap_records", 256}, {"ui/widgets.cap_hit", 256},
                           {"ui/widgets.cap_press", 128},    {"ui/widgets.cap_layout", 1024}, {"ui/widgets.cap_styles", 1025}};

uintptr_t table(size_t i) {
    return (i == kUiTables - 1 ? kStyles : kContext) + static_cast<uintptr_t>(kConstants.at(kUiTableNames[i].offset));
}

Memory ui_system() {
    Memory m;
    m.block(kSystem, 0x100);
    m.block(kContext, 0x400);
    m.block(kStyles, 0x100);
    m.put<uint64_t>(kSystem + 0x40, kContext);
    m.put<uint64_t>(kContext + 0x20, kStyles);
    for (size_t i = 0; i < kUiTables; ++i) {
        m.put<uint32_t>(table(i) + 0x18, static_cast<uint32_t>(kConstants.at(kUiTableNames[i].stock)));
        m.put<uint32_t>(table(i) + 0x1c, static_cast<uint32_t>(50 + i));
    }
    return m;
}

}  // namespace

int main() {
    UiTablesLayout l;
    watchtest::every_constant_is_needed(kConstants, [&](const Constants& c) { return ui_tables_layout(watchtest::lookup(c), &l); });
    CHECK(ui_tables_layout(watchtest::lookup(kConstants), &l));

    Memory m = ui_system();
    auto n = read_ui_tables(m, kFrameArg, l);
    for (size_t i = 0; i < kUiTables; ++i)
        CHECK(n[i].used == 50 + i && n[i].capacity == static_cast<uint64_t>(kConstants.at(kUiTableNames[i].stock)));

    // Another size, or more entries than places: not this table. The others still count.
    m.put<uint32_t>(table(0) + 0x18, 512);
    m.put<uint32_t>(table(1) + 0x1c, 257);
    n = read_ui_tables(m, kFrameArg, l);
    CHECK(!n[0].capacity && !n[1].capacity && n[2].used == 52 && n[3].used == 53 && n[4].used == 54);

    m = ui_system();
    m.put<uint64_t>(kContext + 0x20, 0);  // no styles yet
    n = read_ui_tables(m, kFrameArg, l);
    CHECK(n[3].used == 53 && !n[4].capacity);
    m = ui_system();
    m.put<uint64_t>(kSystem + 0x40, 0);  // no UI yet
    for (const auto& s : read_ui_tables(m, kFrameArg, l)) CHECK(!s.capacity);
    m = ui_system();
    m.blocks.erase(kContext);
    for (const auto& s : read_ui_tables(m, kFrameArg, l)) CHECK(!s.capacity);

    // The engine takes all five: they belong to the running game, not to a world.
    watchtest::Host h;
    m = ui_system();
    n = read_ui_tables(m, kFrameArg, l);
    for (size_t i = 0; i < kUiTables; ++i)
        CHECK(kiln::limits::Watch(kUiTableNames[i].key, KILN_LIMIT_SCOPE_INSTANCE, KILN_CAPACITY_NO_WORLD_KIND)
                  .note(h, 1, n[i], 1000));
    CHECK(h.refused == 0 && h.has("\"ui.widgets.hit\"") && h.has("\"peakUsed\":51"));
    return watchtest::done("ui_watch_limits_test");
}
