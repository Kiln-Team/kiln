// SPDX-License-Identifier: MIT
#include "../world_save_identity.h"

#include "../new_world.h"
#include "../save_budget.h"
#include "services/kiln_saves.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <fstream>
#include <mutex>
#include <vector>

using Header = kiln::saves::WorldFileHeader;
namespace fs = std::filesystem;
namespace gf::saves::loadSavegameStep { struct Event { void* out; void* instance; }; }
struct { uintptr_t inst_slot_valid = 0x102; } O;
std::atomic<bool> g_loaded{};
std::atomic<uintptr_t> g_inst{}, g_save2{};
std::mutex g_mu;
struct LoadSeen {} g_load_seen;
KilnSavesStatus g_st{};
bool g_can_buffer = true;   // the size line reads the file too: a header without a body has no size
ksaves::WorldSize g_fit{};
KilnSaveEvent loaded{};
bool g_client = true;
fs::path g_world_file, g_save_dir, g_local_dir = "local";
std::vector<fs::path> g_steam_dirs{"first", "second"};
uint16_t active_slot = 1;
uint8_t active_guid = 1;
uint32_t active_rev = 42;
uint8_t inst_slot_valid_val = 0;
uint16_t inst_slot_val = 0;
template<class T> bool rd(uintptr_t addr, T* dest) {
    if (addr == O.inst_slot_valid) { *dest = static_cast<T>(inst_slot_valid_val); return true; }
    if (addr == O.inst_slot_valid - 2) { *dest = static_cast<T>(inst_slot_val); return true; }
    *dest = 0;
    return true;
}
uintptr_t save2_of(uintptr_t) { return 1; }
bool read_save2(uintptr_t, uint8_t* guid, uint32_t* revision, uint16_t* slot) {
    std::memset(guid, 0, 16);
    guid[0] = active_guid;
    *revision = active_rev;
    *slot = active_slot;
    return true;
}
void push_event(const KilnSaveEvent& e) { loaded = e; }
void put(const fs::path& dir, Header h, const char* name = "world0.ksd") {
    fs::create_directories(dir);
    char bytes[0x24] = "SV2C";
    std::memcpy(bytes + 0x0c, h.guid, 16);
    std::memcpy(bytes + 0x1c, &h.revision, 4);
    std::memcpy(bytes + 0x20, &h.unix_s, 4);
    assert(std::ofstream(dir / name, std::ios::binary).write(bytes, sizeof bytes));
}
#define logf(...) ((void)0)
#include "load.inc"
#undef logf

void load(uint16_t slot) {
    active_slot = slot;
    g_loaded = false;
    loaded = {};
    on_load_observe({});
    assert(loaded.world_guid[0] == active_guid && loaded.revision == 42 && loaded.world_unix == g_st.world_unix);
}

int main() {
    uint8_t saved[16]{1};
    kiln::saves::WorldFileHeader file{{2}, 42, 1600000001};
    assert(kiln::saves::exact_world_time(file, saved, 42) == 0);
    file.guid[0] = 1;
    assert(kiln::saves::exact_world_time(file, saved, 43) == 0);
    assert(kiln::saves::exact_world_time(file, saved, 42) == 1600000001);

    put(g_local_dir, {{2}, 42, 900});
    load(1);
    assert(!loaded.world_unix);
    put(g_local_dir, {{1}, 40, 901});
    load(1);
    assert(!loaded.world_unix);
    put(g_local_dir, file);
    load(1);
    assert(loaded.world_unix == file.unix_s);

    put("first", file);
    put("second", {{2}, 42, 902});
    fs::last_write_time("second/world0.ksd", fs::last_write_time("first/world0.ksd") + std::chrono::seconds(1));
    load(0x101);
    assert(loaded.world_unix == file.unix_s && g_save_dir == "first");
    g_steam_dirs.push_back("first/.");
    deduplicate_steam_dirs(g_steam_dirs);
    load(0x101);
    assert(loaded.world_unix == file.unix_s && g_save_dir == "first");
    assert(g_steam_dirs.size() == 2);
    put("second", {{1}, 42, 904});
    load(0x101);
    assert(!loaded.world_unix && g_world_file.empty() && g_save_dir.empty());
    put("second", {{2}, 42, 902});
    put("first", {{3}, 42, 903});
    load(0x101);
    assert(!loaded.world_unix && g_world_file.empty());
    uint8_t empty[16]{};
    assert(world_file_for(0x102, empty, 0, true).empty());
    assert(world_file_for(0x101, saved, 42, false).empty());
    g_steam_dirs.resize(1);
    const auto new_slot = world_file_for(0x102, empty, 0, true);
    assert(new_slot == "first/world1.ksd" && kiln::saves::new_world_file(new_slot, false));
    // Proton and the registry can point to the same account even before a new slot has a file.
    g_steam_dirs.push_back("first/.");
    deduplicate_steam_dirs(g_steam_dirs);
    assert(world_file_for(0x102, empty, 0, true) == new_slot);
    assert(world_file_for(0x101, empty, 0, false) == "first/world0.ksd");
    g_steam_dirs.push_back("second");
    deduplicate_steam_dirs(g_steam_dirs);
    assert(world_file_for(0x102, empty, 0, true).empty());
    g_client = false;
    g_save_dir = "dedicated";
    put(g_save_dir, file);
    load(1);
    assert(loaded.world_unix == file.unix_s && g_world_file == "dedicated/world0.ksd");
    // Seeded status is what the newest header reports before loading a different, still unnamed world.
    assert(g_st.has_guid && g_st.world_guid[0] == 1);
    active_guid = 0;
    load(2);
    assert(!(loaded.flags & KILN_SAVE_EVENT_HAS_GUID));
    assert(!g_st.has_guid && zero16(g_st.world_guid) && g_world_file == "dedicated/world1.ksd");

    // Hosting a brand-new world in slot 0x0102 after leaving slot 0x0101 in the same client process:
    // Save2System still holds slot 0x0101's GUID and revision, while GameServerInstance names slot 0x0102.
    g_client = true;
    g_steam_dirs = {"first"};
    fs::remove("first/world1.ksd");
    inst_slot_valid_val = 1;
    inst_slot_val = 0x0102;
    active_slot = 0x0101;
    active_guid = 1;
    active_rev = 42;
    g_loaded = false;
    loaded = {};
    on_load_observe({});
    assert(loaded.slot == 0x0102);
    assert((loaded.flags & KILN_SAVE_EVENT_NEW_WORLD) != 0);
    assert((loaded.flags & KILN_SAVE_EVENT_HAS_GUID) == 0);
    assert(zero16(loaded.world_guid) && loaded.revision == 0);
    assert(!g_st.has_guid && zero16(g_st.world_guid) && g_st.slot == 0x0102);

    // Loading an existing world in slot 0x0102 while Save2System still names slot 0x0101 reads slot 0x0102's header.
    put("first", {{9}, 7, 1234}, "world1.ksd");
    g_loaded = false;
    loaded = {};
    on_load_observe({});
    assert(loaded.slot == 0x0102);
    assert((loaded.flags & KILN_SAVE_EVENT_NEW_WORLD) == 0);
    assert((loaded.flags & KILN_SAVE_EVENT_HAS_GUID) != 0);
    assert(loaded.world_guid[0] == 9 && loaded.revision == 7 && loaded.world_unix == 1234);
}
