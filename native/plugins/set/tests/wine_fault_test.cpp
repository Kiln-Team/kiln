// SPDX-License-Identifier: MIT
// Under Wine, built as kiln-set is (clang-cl, /EHa for SET C++ and /EHsc for Lua):
// verifies that a non-AV hardware fault (EXCEPTION_INT_DIVIDE_BY_ZERO) inside a SET mod's Lua callback
// runs the same cleanup as the access-violation path (restores write-log resource edits, flushes and
// drops mod settings, clears current-mod state, unlocks gLuaMx, and keeps subsequent host calls safe).
#include "../src/lua_api.cpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "services/kiln_assets.h"
#include "services/kiln_types.h"

namespace kset {
void bindHooks(const KilnApi* api, KilnOwner owner);
}

void rt::openImGui(lua_State* L) {
    for (const char* n : {"ImGui", "ImGuiCond", "ImGuiWindowFlags"}) {
        lua_newtable(L);
        lua_setglobal(L, n);
    }
}
void rt::imguiMark() {}
void rt::imguiRecover() {}

namespace {

int gChecks = 0, gFailures = 0;
void check(bool ok, const char* what, const std::string& detail = {}) {
    ++gChecks;
    if (!ok) ++gFailures;
    std::printf("%s: %s%s%s\n", ok ? "ok  " : "FAIL", what, detail.empty() ? "" : " -- ", detail.c_str());
    std::fflush(stdout);
}

std::vector<std::string> gLogs;
void sink(const char* s) { gLogs.emplace_back(s ? s : ""); }
bool logged(const char* needle) {
    for (const auto& l : gLogs)
        if (l.find(needle) != std::string::npos) return true;
    return false;
}

std::string slurp(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}

struct TypeFixture {
    std::string name, qn;
    uint32_t size;
    uint8_t kind;
    std::vector<std::tuple<std::string, int, uint64_t>> fields;
};
std::vector<TypeFixture> gTypes = {
    {"uint32", "keen::uint32", 4, KILN_TYPE_U32, {}},
    {"Health", "keen::ecs::Health", 4, KILN_TYPE_STRUCT, {{"value", 0, 0}}},
};
const KilnType* typeHandle(size_t i) { return reinterpret_cast<const KilnType*>(i + 1); }
size_t typeIdx(const KilnType* p) { return reinterpret_cast<size_t>(p) - 1; }
KilnStr kstr(const std::string& s) { return {s.data(), s.size()}; }

KilnTypesApi gTypesApi{};
KilnWorldApi gWorldApi{};
KilnAssetsApi gAssetsApi{};
KilnApi gCore{};

bool gTickThread = true;
bool gFaultSystem = false;
uint32_t gResValue = 11;
uint32_t gCompValue = 11;
const uint8_t kResGuid[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
uint64_t gNextOwner = 10;

void initServices() {
    gTypesApi = {};
    gTypesApi.header = {sizeof(gTypesApi), 1};
    gTypesApi.type_count = []() -> uint32_t { return static_cast<uint32_t>(gTypes.size()); };
    gTypesApi.type_at = [](uint32_t i) -> const KilnType* { return i < gTypes.size() ? typeHandle(i) : nullptr; };
    gTypesApi.type_by_hash = [](uint32_t h) -> const KilnType* {
        for (size_t i = 0; i < gTypes.size(); ++i)
            if (refl::fnv(gTypes[i].qn) == h) return typeHandle(i);
        return nullptr;
    };
    gTypesApi.type_by_name = [](KilnStr name) -> const KilnType* {
        std::string_view n(name.ptr, name.len);
        for (size_t i = 0; i < gTypes.size(); ++i)
            if (gTypes[i].qn == n || gTypes[i].name == n) return typeHandle(i);
        return nullptr;
    };
    gTypesApi.type_info = [](const KilnType* p, KilnTypeInfo* o) -> KilnResult {
        if (!p || typeIdx(p) >= gTypes.size()) return KILN_ERR_NOT_FOUND;
        const auto& t = gTypes[typeIdx(p)];
        o->name = kstr(t.name);
        o->qualified_name = kstr(t.qn);
        o->type_size = t.size;
        o->kind = t.kind;
        o->hash = refl::fnv(t.qn);
        o->field_count = static_cast<uint32_t>(t.fields.size());
        o->inner = nullptr;
        return KILN_OK;
    };
    gTypesApi.type_field = [](const KilnType* p, uint32_t i, KilnTypeField* o) -> KilnResult {
        const auto& fields = gTypes.at(typeIdx(p)).fields;
        if (i >= fields.size()) return KILN_ERR_NOT_FOUND;
        const auto& [n, t, off] = fields[i];
        o->name = kstr(n);
        o->type = typeHandle(t);
        o->offset = off;
        return KILN_OK;
    };
    gTypesApi.component_type_count = []() -> uint32_t { return 1; };
    gTypesApi.component_type_at = [](uint32_t) -> const KilnType* { return typeHandle(1); };
    gTypesApi.system_count = []() -> uint32_t { return 1; };
    gTypesApi.status = [](KilnTypesStatus* o) -> KilnResult {
        o->systems = 1;
        return KILN_OK;
    };
    gTypesApi.system_info = [](uint32_t i, KilnSystemInfo* o) -> KilnResult {
        static std::string n = "stamina_depletion_sprint";
        if (i) return KILN_ERR_NOT_FOUND;
        o->name = kstr(n);
        o->enabled = 1;
        return KILN_OK;
    };
    gTypesApi.system_set_enabled = [](KilnOwner, uint32_t, bool) -> KilnResult {
        if (gFaultSystem) RaiseException(EXCEPTION_INT_DIVIDE_BY_ZERO, 0, 0, nullptr);
        return KILN_OK;
    };
    gTypesApi.system_release_owner = [](KilnOwner) -> KilnResult { return KILN_OK; };

    gWorldApi = {};
    gWorldApi.header = {sizeof(gWorldApi), 1};
    gWorldApi.component = [](KilnEntity, uint32_t, uint32_t* size) -> const void* {
        *size = sizeof(gCompValue);
        return &gCompValue;
    };
    gWorldApi.entity_count = []() -> uint32_t { return 1; };

    gAssetsApi = {};
    gAssetsApi.header = {sizeof(gAssetsApi), 1};
    gAssetsApi.resource_list = [](uint32_t type, KilnAssetKey* out, size_t cap, size_t* n) -> KilnResult {
        if (type != refl::fnv("keen::ecs::Health")) {
            *n = 0;
            return KILN_OK;
        }
        *n = 1;
        if (!out || cap < 1) return KILN_ERR_BUFFER_TOO_SMALL;
        std::memcpy(out[0].guid, kResGuid, 16);
        out[0].type = type;
        out[0].part = 0;
        return KILN_OK;
    };
    gAssetsApi.resource_data = [](const KilnAssetKey* key, const void** p, size_t* n) -> KilnResult {
        if (!key || key->type != refl::fnv("keen::ecs::Health")) return KILN_ERR_NOT_FOUND;
        *p = &gResValue;
        *n = sizeof(gResValue);
        return KILN_OK;
    };

    gCore = {};
    gCore.size = sizeof(gCore);
    gCore.service = [](KilnStr n, uint32_t) -> const void* {
        std::string_view s(n.ptr, n.len);
        if (s == "kiln.types") return &gTypesApi;
        if (s == "kiln.world") return &gWorldApi;
        if (s == "kiln.assets") return &gAssetsApi;
        return nullptr;
    };
    gCore.symbol = [](KilnStr, uintptr_t*) -> KilnResult { return KILN_ERR_NOT_FOUND; };
    gCore.log = [](KilnOwner, int32_t, KilnStr) {};
    gCore.on_tick_thread = []() -> bool { return gTickThread; };
    gCore.server_world = []() -> uintptr_t { return 1; };
    gCore.owner_create = [](KilnStr) -> KilnOwner { return ++gNextOwner; };
    gCore.owner_revoke = [](KilnOwner) {};

    kset::bind(&gCore);
    kset::bindHooks(&gCore, 1);
    rt::bindKiln(&gCore, 1);
    rt::setSystemsAvailable(true);
}

bool mutexFreeFromOtherThread() {
    bool free = false;
    std::thread t([&] {
        std::unique_lock lock(gLuaMx, std::try_to_lock);
        free = lock.owns_lock();
    });
    t.join();
    return free;
}

void resetRuntimeForNextCase() {
    if (gL) {
        lua_close(std::exchange(gL, nullptr));
    }
    gBroken = false;
    gClosing = false;
    gLoaded = false;
    gHasDraw = false;
    gInWorld = false;
    gNewWorld = false;
    gWorld = 0;
    gReady = 0;
    gCurrentMod.clear();
    gCurrentIsMod = false;
    gSystemOwners.clear();
    gLogs.clear();
    wlog::forget();
    mset::dropAll(sink);
    gLogs.clear();
}

}  // namespace

int main() {
    initServices();
    const auto root = std::filesystem::temp_directory_path() / ("kiln-set-fault-" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    const auto modDir = root / "faulty";
    std::filesystem::create_directories(modDir, ec);

    // ---- Scenario 1: non-AV hardware fault (EXCEPTION_INT_DIVIDE_BY_ZERO) during a mod's Lua tick ----
    {
        std::ofstream(modDir / "init.lua") << R"lua(
            local s = Settings.define({{ key = "flag", type = "bool", default = false }})
            local ticked = false
            Tick.add(function()
                if ticked then return end
                ticked = true
                local found = 0
                for _, r in Res.each("Health") do
                    found = found + 1
                    r.value = 99
                end
                assert(found == 1)
                s.flag = true
                Systems.enable("stamina_depletion_sprint", false)
            end)
        )lua";
        gResValue = 11;
        gTickThread = true;
        gFaultSystem = true;
        rt::configure(root.string(), sink);
        rt::tick(1);
        gFaultSystem = false;

        check(logged("Internal error in the Lua tick; mods off until the game restarts"),
              "non-AV hardware fault entered guarded()'s catch(...) path");
        check(!logged("Access violation"), "non-AV hardware fault did not take the AV path");
        check(gBroken.load() && !rt::modsLoaded() && !rt::hasDraw(), "runtime marked broken and unloaded");
        check(gCurrentMod.empty() && !gCurrentIsMod, "current-mod tracking cleared after non-AV fault");
        check(wlog::records() == 0, "write log cleared after non-AV fault",
              "records=" + std::to_string(wlog::records()));
        check(gResValue == 11, "resource edit restored to original value after non-AV fault",
              "value=" + std::to_string(gResValue));
        check(mset::pages().empty(), "mod settings pages dropped after non-AV fault",
              "pages=" + std::to_string(mset::pages().size()));
        const std::string saved = slurp(modDir / "settings.json");
        check(saved.find("\"flag\": true") != std::string::npos,
              "dirty mod settings flushed to settings.json before dropping", saved);
        check(mutexFreeFromOtherThread(), "gLuaMx unlocked after non-AV fault");
        // Subsequent host calls return cleanly without hanging or re-entering broken Lua.
        const size_t logCount = gLogs.size();
        rt::tick(1);
        rt::frame();
        rt::draw();
        check(gLogs.size() == logCount && mutexFreeFromOtherThread(),
              "subsequent tick/frame/draw calls succeed cleanly without re-entering Lua");
    }

    // ---- Scenario 2: non-AV fault off the tick thread queues write-log restoration for rt::settleWrites() ----
    {
        resetRuntimeForNextCase();
        std::filesystem::remove(modDir / "settings.json", ec);
        std::ofstream(modDir / "init.lua") << R"lua(
            local s = Settings.define({{ key = "flag", type = "bool", default = false }})
            local stage = 0
            Tick.add(function()
                stage = stage + 1
                if stage == 1 then
                    local found = 0
                    for _, r in Res.each("Health") do
                        found = found + 1
                        r.value = 77
                    end
                    assert(found == 1)
                elseif stage == 2 then
                    s.flag = true
                    Systems.enable("stamina_depletion_sprint", false)
                end
            end)
        )lua";
        gResValue = 11;
        gTickThread = true;
        gFaultSystem = false;
        rt::configure(root.string(), sink);
        rt::tick(2);  // stage 1: modifies resource to 77 on tick thread, marks setting dirty
        check(gResValue == 77 && wlog::records() == 1 && !mset::pages().empty(),
              "stage 1 recorded resource write and dirty settings");
        gInWorld = false;
        gTickThread = false;
        gFaultSystem = true;
        rt::frame();  // stage 2: non-AV fault off tick thread
        gFaultSystem = false;

        check(logged("Internal error in the Lua frame; mods off until the game restarts"),
              "off-tick non-AV fault entered guarded()'s catch(...) path");
        check(mset::pages().empty(), "off-tick non-AV fault dropped mod settings pages");
        check(slurp(modDir / "settings.json").find("\"flag\": true") != std::string::npos,
              "off-tick non-AV fault flushed dirty settings.json");
        check(wlog::waiting(), "off-tick non-AV fault queued write-log records for settleWrites");
        gTickThread = true;
        rt::settleWrites();
        check(!wlog::waiting() && wlog::records() == 0 && gResValue == 11,
              "rt::settleWrites restored resource write after off-tick non-AV fault",
              "value=" + std::to_string(gResValue) + ", records=" + std::to_string(wlog::records()));
    }

    // ---- Scenario 3: direct non-AV fault inside guarded() clears stale gCurrentMod / gCurrentIsMod ----
    {
        resetRuntimeForNextCase();
        gCurrentMod = "stale";
        gCurrentIsMod = true;
        guarded([](uintptr_t) { RaiseException(EXCEPTION_INT_DIVIDE_BY_ZERO, 0, 0, nullptr); }, 0, "direct check");
        check(gBroken.load() && gCurrentMod.empty() && !gCurrentIsMod,
              "guarded() catch(...) clears gCurrentMod and gCurrentIsMod even without ModScope");
    }

    resetRuntimeForNextCase();
    std::filesystem::remove_all(root, ec);
    std::printf(gFailures ? "wine fault test: FAIL (%d/%d failed)\n" : "wine fault test: PASS (%d checks)\n",
                gFailures ? gFailures : gChecks, gChecks);
    return gFailures ? 1 : 0;
}
