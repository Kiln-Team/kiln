// Fault recovery and bounded client waits in the Lua host (kiln#519).
#include <windows.h>

#include <doctest.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "lua_host/host.h"
#include "lua_host/lua_seh.h"

using emf::lua::Host;

#include "lua_test_fake.h"

namespace {

// Mirrors kiln-emf's guarded() (native/plugins/emf/src/seh.cpp): POD-only frame with __try / __except.
using FaultThunk = void (*)(void*);

int seh_filter(EXCEPTION_POINTERS* ep, unsigned long* out_code) {
    const unsigned long code = ep->ExceptionRecord->ExceptionCode;
    if (out_code) *out_code = code;
    if (code == EXCEPTION_STACK_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;
    return EXCEPTION_EXECUTE_HANDLER;
}

bool seh_guarded(FaultThunk fn, void* ctx, unsigned long* out_code = nullptr) {
    if (out_code) *out_code = 0;
    __try {
        fn(ctx);
        return true;
    } __except (seh_filter(GetExceptionInformation(), out_code)) {
        return false;
    }
}

template <class Fn>
bool run_guarded(Fn&& fn, unsigned long* out_code = nullptr) {
    auto* p = &fn;
    return seh_guarded([](void* ctx) { (*static_cast<Fn*>(ctx))(); }, p, out_code);
}

// One-shot trigger that hands lua_pushstring (inside emf-lua54/lapi.c -> luaS_new -> strlen) an unmapped pointer,
// causing a hardware access violation (0xC0000005) directly inside Lua's own code during lua_pcall.
std::atomic<bool> g_arm_lua_fault{false};

bool fault_ws_info(uint32_t index, EmfWorldSettingInfo* out) {
    if (g_arm_lua_fault.load(std::memory_order_acquire) && index == 0 && out) {
        g_arm_lua_fault.store(false, std::memory_order_release);
        *out = EmfWorldSettingInfo{};
        out->size = sizeof *out;
        out->key = reinterpret_cast<const char*>(0x10);
        out->alias = "x";
        out->group = "x";
        return true;
    }
    return f_ws_info(index, out);
}

// Synchronous hooks used by nested-callback tests (reset at the end of each test).
std::function<bool(const char*, const char*, const char*)> g_setting_set_hook;
bool hooked_setting_set(const char* mod, const char* key, const char* value) {
    if (g_setting_set_hook) return g_setting_set_hook(mod, key, value);
    return f_setting_set(mod, key, value);
}

std::function<bool(const char*, double, uint32_t)> g_ws_set_hook;
bool hooked_ws_set(const char* key, double value, uint32_t flags) {
    if (g_ws_set_hook) return g_ws_set_hook(key, value, flags);
    return f_ws_set(key, value, flags);
}

struct HookReset {
    ~HookReset() {
        g_arm_lua_fault.store(false, std::memory_order_release);
        g_setting_set_hook = nullptr;
        g_ws_set_hook = nullptr;
    }
};

// Runs `fn` on a dedicated Win32 thread with a hard timeout so a deadlocked mutex fails the test cleanly instead of
// hanging the suite. If `out_thread` is given and the thread timed out, the handle is returned so the caller can wait
// for it after unblocking it; otherwise the thread/job are left alive on timeout.
struct ThreadJob {
    std::function<void()> fn;
    static DWORD WINAPI entry(LPVOID p) {
        auto* job = static_cast<ThreadJob*>(p);
        job->fn();
        return 0;
    }
};

bool run_on_other_thread(std::function<void()> fn, DWORD timeout_ms, uint64_t* elapsed_ms = nullptr,
                         HANDLE* out_pending_thread = nullptr) {
    if (out_pending_thread) *out_pending_thread = nullptr;
    auto* job = new ThreadJob{std::move(fn)};
    const uint64_t start = GetTickCount64();
    HANDLE th = CreateThread(nullptr, 0, &ThreadJob::entry, job, 0, nullptr);
    if (!th) {
        delete job;
        return false;
    }
    const DWORD wait = WaitForSingleObject(th, timeout_ms);
    if (elapsed_ms) *elapsed_ms = GetTickCount64() - start;
    if (wait == WAIT_OBJECT_0) {
        CloseHandle(th);
        delete job;
        return true;
    }
    if (out_pending_thread) {
        *out_pending_thread = th;
    } else {
        CloseHandle(th);
    }
    // Thread is still blocked (expected before the fix): leave `job` alive so it never touches freed memory.
    return false;
}

void rewrite_main_bump(const std::wstring& dir, const char* id, const std::string& code, uint64_t bump) {
    const std::wstring path = dir + L"\\" + std::wstring(id, id + std::strlen(id)) + L"\\main.lua";
    write(path, code);
    HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        FILETIME ft{};
        GetSystemTimeAsFileTime(&ft);
        ULARGE_INTEGER u{};
        u.LowPart = ft.dwLowDateTime;
        u.HighPart = ft.dwHighDateTime;
        u.QuadPart += bump * 20000000ULL;
        ft.dwLowDateTime = u.LowPart;
        ft.dwHighDateTime = u.HighPart;
        SetFileTime(h, nullptr, nullptr, &ft);
        CloseHandle(h);
    }
}

std::string read_text(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

size_t count_log(const std::vector<std::string>& lines, const char* needle) {
    size_t n = 0;
    for (const auto& l : lines) n += l.find(needle) != std::string::npos;
    return n;
}

struct SyncLog {
    std::mutex m;
    std::vector<std::string> lines;
    std::function<void(const std::string&)> hook;
    size_t count(const char* needle) {
        std::lock_guard<std::mutex> l(m);
        return count_log(lines, needle);
    }
    size_t count_both(const char* a, const char* b) {
        std::lock_guard<std::mutex> l(m);
        size_t n = 0;
        for (const auto& line : lines)
            n += line.find(a) != std::string::npos && line.find(b) != std::string::npos;
        return n;
    }
};
SyncLog* g_sync_log = nullptr;

void f_sync_log(const char* mod, const char* fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    std::function<void(const std::string&)> hook;
    {
        std::lock_guard<std::mutex> l(g_sync_log->m);
        g_sync_log->lines.push_back(std::string("[") + mod + "] " + b);
        hook = g_sync_log->hook;
    }
    if (hook) hook(b);
}

// Holds a script's server tick inside emf.log('hold') until let_go() is called.
struct SyncHeldStep {
    SyncLog& slog;
    Host& host;
    HANDLE held = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::thread server;
    bool ok = false;
    SyncHeldStep(SyncLog& log, Host& h, const char* marker = "hold") : slog(log), host(h) {
        {
            std::lock_guard<std::mutex> l(slog.m);
            slog.hook = [this, m = std::string(marker)](const std::string& line) {
                if (line.find(m) == std::string::npos) return;
                SetEvent(held);
                WaitForSingleObject(release, 15000);
            };
        }
        server = std::thread([this] { host.tick(kServer); });
        ok = WaitForSingleObject(held, 5000) == WAIT_OBJECT_0;
    }
    void let_go() {
        SetEvent(release);
        if (server.joinable()) server.join();
        std::lock_guard<std::mutex> l(slog.m);
        slog.hook = nullptr;
    }
    ~SyncHeldStep() {
        let_go();
        CloseHandle(held);
        CloseHandle(release);
    }
};

}  // namespace

TEST_CASE("lua host fault: command fault inside Lua leaves no stale running state, false timeout, or locked mutex (kiln#519)") {
    HookReset reset;
    auto rig = std::make_unique<Rig>(L"fault_cmd_519");
    with_world_settings(rig->api);
    rig->api.world_setting_info = fault_ws_info;

    add_script(rig->dir, "faulty",
               "calls, ticks = 0, 0\n"
               "emf.command('crash', '', function(w, args)\n"
               "  emf.world_settings.list()\n"
               "  emf.log('faulty after crash')\n"
               "end)\n"
               "emf.command('work', '', function(w, args)\n"
               "  local acc = 0\n"
               "  for i = 1, 2000 do acc = acc + i end\n"
               "  calls = calls + 1\n"
               "  emf.hud('calls', tostring(calls))\n"
               "end)\n"
               "emf.on_tick(function(w)\n"
               "  if w:is_server() then ticks = ticks + 1; emf.hud('ticks', tostring(ticks))\n"
               "  else emf.hud('client', 'ran') end\n"
               "end)\n");
    add_script(rig->dir, "sibling",
               "s, c = 0, 0\n"
               "emf.on_tick(function(w)\n"
               "  if w:is_server() then s = s + 1; emf.hud('s', tostring(s))\n"
               "  else c = c + 1; emf.hud('c', tostring(c)) end\n"
               "end)\n");

    auto host = std::make_unique<Host>(&rig->api, rig->dir);
    uint64_t now = 1000;
    host->set_clock([&now] { return now; });
    host->load_all();
    REQUIRE(host->status("faulty") == "running");
    REQUIRE(host->status("sibling") == "running");

    // 1. Server thread runs a command that faults inside Lua (lua_pushstring -> luaS_new) while s->m is held.
    g_arm_lua_fault.store(true, std::memory_order_release);
    unsigned long escaped_code = 0;
    const bool escaped_ok = run_guarded([&] { rig->run_command("faulty.crash"); }, &escaped_code);

    CHECK(escaped_ok);
    CHECK(escaped_code == 0);
    CHECK(host->status("faulty").find("paused") == 0);
    CHECK_FALSE(logged("faulty after crash"));
    CHECK(host->status("sibling") == "running");

    // 2. Run > 2 s of ordinary command callbacks on the same thread (reproduces kiln#519's bogus 1000 ms timeout
    // because s.running stayed true and s->m is recursively re-entered on the server thread).
    for (int i = 0; i < 40; ++i) {
        now += 60;
        CHECK(run_guarded([&] { rig->run_command("faulty.work"); }));
    }
    CHECK_FALSE(logged("longer than 1000 ms"));
    CHECK(rig->fake.hud.count("faulty.calls") == 0);

    // 3. Another thread (the client thread) runs 35 client steps (past kMaxBusySkips = 30) and checks status (which
    // unconditionally locks s->m). If the server thread leaked s->m across the SEH unwind, this deadlocks.
    Host* host_ptr = host.get();
    std::string remote_status;
    uint64_t client_ms = 0;
    const bool client_done = run_on_other_thread(
        [host_ptr, &remote_status] {
            for (int i = 0; i < 35; ++i) host_ptr->tick(kClient);
            remote_status = host_ptr->status("faulty");
        },
        3000, &client_ms);

    CHECK(client_done);
    if (!client_done) {
        g = nullptr;
        host.release();
        rig.release();
        return;
    }
    CHECK(client_ms < 1000);
    CHECK(remote_status.find("paused") == 0);
    CHECK(rig->fake.hud["sibling.c"] == "35");
    CHECK(rig->fake.hud.count("faulty.client") == 0);

    // 4. Subsequent server ticks keep running healthy sibling mods and never touch the faulted Lua state.
    for (int i = 0; i < 5; ++i) {
        now += 60;
        CHECK(run_guarded([&] { host->tick(kServer); }));
    }
    CHECK(rig->fake.hud.count("faulty.ticks") == 0);
    CHECK(rig->fake.hud["sibling.s"] == "5");
}

TEST_CASE("lua host fault: nested callback fault unwinds outer call without re-entering broken Lua or leaking recursive lock") {
    HookReset reset;
    auto rig = std::make_unique<Rig>(L"fault_nested");
    with_world_settings(rig->api);
    rig->api.world_setting_info = fault_ws_info;
    rig->api.setting_set = hooked_setting_set;
    rig->api.world_setting_set = hooked_ws_set;

    // 1. Same script re-entered through emf.set_setting -> on_setting_changed (depth 2 on s->m, s.running == true).
    add_script(rig->dir, "nest",
               "emf.on_setting_changed(function(key, w)\n"
               "  emf.world_settings.list()\n"
               "  emf.log('inner after fault')\n"
               "end)\n"
               "emf.command('outer', '', function(w)\n"
               "  local co = coroutine.create(function()\n"
               "    pcall(emf.set_setting, 'k', '1')\n"
               "    emf.log('coroutine resumed after fault')\n"
               "  end)\n"
               "  coroutine.resume(co)\n"
               "  emf.log('outer after fault')\n"
               "end)\n"
               "emf.command('work', '', function(w)\n"
               "  local acc = 0\n"
               "  for i = 1, 2000 do acc = acc + i end\n"
               "  emf.hud('t', 'ran')\n"
               "end)\n",
               R"([{"key":"k","type":"text","default":"0"}])");

    // 2. Same script re-entered through print() (direct l_log, not wrapped by l_timed).
    add_script(rig->dir, "nestprint",
               "emf.on_setting_changed(function(key, w)\n"
               "  emf.world_settings.list()\n"
               "  emf.log('print inner after')\n"
               "end)\n"
               "emf.command('go', '', function(w)\n"
               "  print('FIRE_PRINT_NEST')\n"
               "  emf.log('print outer after')\n"
               "end)\n");

    // 3. Same script re-entered through emf.world_settings.set() (sub-table, not wrapped by l_timed).
    add_script(rig->dir, "nestws",
               "emf.on_world_setting_changed(function(key, val)\n"
               "  emf.world_settings.list()\n"
               "  emf.log('ws inner after')\n"
               "end)\n"
               "emf.command('go', '', function(w)\n"
               "  emf.world_settings.set('loot', 1.5)\n"
               "  emf.log('ws outer after')\n"
               "end)\n");

    // 4. Outer script triggers inner callback on a DIFFERENT script which faults: outer keeps running.
    add_script(rig->dir, "caller",
               "emf.command('go', '', function(w)\n"
               "  emf.log('FIRE_OTHER_VICTIM')\n"
               "  emf.log('caller finished cleanly')\n"
               "end)\n");
    add_script(rig->dir, "victim",
               "emf.command('boom', '', function(w)\n"
               "  emf.world_settings.list()\n"
               "  emf.log('victim after')\n"
               "end)\n");

    auto host = std::make_unique<Host>(&rig->api, rig->dir);
    uint64_t now = 1000;
    host->set_clock([&now] { return now; });
    host->load_all();
    REQUIRE(host->status("nest") == "running");
    REQUIRE(host->status("nestprint") == "running");
    REQUIRE(host->status("nestws") == "running");
    REQUIRE(host->status("caller") == "running");
    REQUIRE(host->status("victim") == "running");

    Rig* rig_ptr = rig.get();
    g_setting_set_hook = [rig_ptr](const char* mod, const char* key, const char* value) {
        const bool ok = f_setting_set(mod, key, value);
        for (const auto& [m, cb] : rig_ptr->fake.setting_watchers) {
            if (m == mod) run_guarded([&] { cb.first(kServer, mod, key, cb.second); });
        }
        return ok;
    };
    g_ws_set_hook = [rig_ptr](const char* key, double value, uint32_t flags) {
        const bool ok = f_ws_set(key, value, flags);
        for (const auto& [cb, user] : rig_ptr->fake.ws_cbs) {
            run_guarded([&] { cb(key, value, user); });
        }
        return ok;
    };
    rig->fake.log_hook = [rig_ptr](const std::string& line) {
        if (line == "FIRE_PRINT_NEST") {
            for (const auto& [m, cb] : rig_ptr->fake.setting_watchers) {
                if (m == "nestprint") run_guarded([&] { cb.first(kServer, "nestprint", "k", cb.second); });
            }
        } else if (line == "FIRE_OTHER_VICTIM") {
            run_guarded([&] { rig_ptr->run_command("victim.boom"); });
        }
    };

    // Case 1: emf.set_setting nested fault
    g_arm_lua_fault.store(true, std::memory_order_release);
    CHECK(run_guarded([&] { rig->run_command("nest.outer"); }));
    CHECK_FALSE(logged("inner after fault"));
    CHECK_FALSE(logged("coroutine resumed after fault"));
    CHECK_FALSE(logged("outer after fault"));
    CHECK(host->status("nest").find("paused") == 0);
    CHECK(count_log(rig->fake.log, "the mod is paused until one of its files changes") == 1u);

    // Case 2: print() nested fault
    g_arm_lua_fault.store(true, std::memory_order_release);
    CHECK(run_guarded([&] { rig->run_command("nestprint.go"); }));
    CHECK_FALSE(logged("print inner after"));
    CHECK_FALSE(logged("print outer after"));
    CHECK(host->status("nestprint").find("paused") == 0);

    // Case 3: emf.world_settings.set() nested fault
    g_arm_lua_fault.store(true, std::memory_order_release);
    CHECK(run_guarded([&] { rig->run_command("nestws.go"); }));
    CHECK_FALSE(logged("ws inner after"));
    CHECK_FALSE(logged("ws outer after"));
    CHECK(host->status("nestws").find("paused") == 0);

    // Case 4: cross-script nested fault
    g_arm_lua_fault.store(true, std::memory_order_release);
    CHECK(run_guarded([&] { rig->run_command("caller.go"); }));
    CHECK_FALSE(logged("victim after"));
    CHECK(host->status("victim").find("paused") == 0);
    CHECK(logged("caller finished cleanly"));
    CHECK(host->status("caller") == "running");

    // 2 s of ordinary callbacks: no false timeout, no dead Lua entered
    for (int i = 0; i < 40; ++i) {
        now += 60;
        CHECK(run_guarded([&] { rig->run_command("nest.work"); }));
    }
    CHECK_FALSE(logged("longer than 1000 ms"));
    CHECK(rig->fake.hud.count("nest.t") == 0);

    // Verify all recursive lock levels on every faulted script are completely free from another thread.
    Host* host_ptr = host.get();
    std::string st_nest, st_print, st_ws, st_victim;
    const bool other_ok = run_on_other_thread(
        [host_ptr, &st_nest, &st_print, &st_ws, &st_victim] {
            for (int i = 0; i < 35; ++i) host_ptr->tick(kClient);
            st_nest = host_ptr->status("nest");
            st_print = host_ptr->status("nestprint");
            st_ws = host_ptr->status("nestws");
            st_victim = host_ptr->status("victim");
        },
        3000);

    CHECK(other_ok);
    if (!other_ok) {
        rig->fake.log_hook = nullptr;
        g = nullptr;
        host.release();
        rig.release();
        return;
    }
    CHECK(st_nest.find("paused") == 0);
    CHECK(st_print.find("paused") == 0);
    CHECK(st_ws.find("paused") == 0);
    CHECK(st_victim.find("paused") == 0);
}

TEST_CASE("lua host fault: on_tick and bindings callbacks (on_chat, take) free locks, pause mod, and return taken items") {
    HookReset reset;
    auto rig = std::make_unique<Rig>(L"fault_tick_bind");
    with_world_settings(rig->api);
    rig->api.world_setting_info = fault_ws_info;

    add_script(rig->dir, "ticker",
               "emf.on_tick(function(w)\n"
               "  if w:is_server() then emf.world_settings.list(); emf.log('ticker after') end\n"
               "end)\n");
    add_script(rig->dir, "healthy",
               "n = 0\n"
               "emf.on_tick(function(w)\n"
               "  if w:is_server() then n = n + 1; emf.hud('n', tostring(n)) end\n"
               "end)\n");
    add_script(rig->dir, "chatter",
               "emf.on_chat(function(w, who, text)\n"
               "  emf.world_settings.list()\n"
               "  emf.log('chatter after')\n"
               "end)\n");
    add_script(rig->dir, "taker",
               "emf.command('go', '', function(w)\n"
               "  emf.take(w, 7, 0x11, 5, function(w2, got)\n"
               "    emf.world_settings.list()\n"
               "    emf.log('taker after')\n"
               "  end)\n"
               "end)\n");

    auto host = std::make_unique<Host>(&rig->api, rig->dir);
    uint64_t now = 1000;
    host->set_clock([&now] { return now; });
    host->load_all();
    REQUIRE(host->status("ticker") == "running");
    REQUIRE(host->status("healthy") == "running");
    REQUIRE(host->status("chatter") == "running");
    REQUIRE(host->status("taker") == "running");

    // 1. Fault inside on_chat (bindings.cpp: before the fix, /EHa catch(...) silently swallows the AV!)
    g_arm_lua_fault.store(true, std::memory_order_release);
    CHECK(run_guarded([&] { fire_chat(kServer, 0x1111, 42, "hi"); }));
    CHECK(host->status("chatter").find("paused") == 0);
    CHECK_FALSE(logged("chatter after"));

    // 2. Fault inside emf.take callback (bindings.cpp): mod pauses AND taken items are returned by take_back.
    rig->run_command("taker.go");
    REQUIRE(rig->fake.takes.size() == 1);
    const auto take_req = rig->fake.takes[0];
    g_arm_lua_fault.store(true, std::memory_order_release);
    CHECK(run_guarded([&] { take_req.cb(kServer, take_req.entity, take_req.item, take_req.count, 5, take_req.user); }));
    CHECK(host->status("taker").find("paused") == 0);
    CHECK_FALSE(logged("taker after"));
    CHECK(rig->fake.puts.size() == 1);
    if (!rig->fake.puts.empty()) {
        CHECK(rig->fake.puts[0].entity == 7);
        CHECK(rig->fake.puts[0].item == 0x11);
        CHECK(rig->fake.puts[0].count == 5);
    }

    // 3. Fault inside on_tick on this thread, then verify a second thread can acquire world_step_m and s->m cleanly.
    g_arm_lua_fault.store(true, std::memory_order_release);
    CHECK(run_guarded([&] { host->tick(kServer); }));
    CHECK(host->status("ticker").find("paused") == 0);
    CHECK_FALSE(logged("ticker after"));

    Host* host_ptr = host.get();
    bool tick2_ok = false;
    std::string st_t, st_c, st_k;
    const bool other_done = run_on_other_thread(
        [host_ptr, &now, &tick2_ok, &st_t, &st_c, &st_k] {
            now += 60;
            tick2_ok = run_guarded([&] { host_ptr->tick(kServer); });
            for (int i = 0; i < 35; ++i) host_ptr->tick(kClient);
            st_t = host_ptr->status("ticker");
            st_c = host_ptr->status("chatter");
            st_k = host_ptr->status("taker");
        },
        3000);
    CHECK(other_done);
    if (!other_done) {
        g = nullptr;
        host.release();
        rig.release();
        return;
    }
    CHECK(tick2_ok);
    CHECK(rig->fake.hud["healthy.n"] == "2");
    CHECK(st_t.find("paused") == 0);
    CHECK(st_c.find("paused") == 0);
    CHECK(st_k.find("paused") == 0);
}

TEST_CASE("lua host fault: saved mod data is preserved across fault and script reloads with a fresh Lua state") {
    HookReset reset;
    SyncLog slog;
    g_sync_log = &slog;
    auto rig = std::make_unique<Rig>(L"fault_saves_reload");
    rig->api.log = f_sync_log;
    with_world_settings(rig->api);
    rig->api.world_setting_info = fault_ws_info;

    const std::wstring config = rig->dir + L"\\..\\config";
    const std::wstring world_file = config + L"\\keeper\\0001.txt";
    const std::wstring players_file = config + L"\\keeper\\0001.players.txt";
    DeleteFileW(world_file.c_str());
    DeleteFileW(players_file.c_str());

    add_script(rig->dir, "keeper",
               "old_state_marker = 'from_faulted_state'\n"
               "emf.hud('stale', 'old_hud')\n"
               "emf.on_world_data(function(w, text) emf.hud('got', '[' .. text .. ']') end)\n"
               "emf.command('save_and_crash', '', function(w)\n"
               "  emf.save_world_data('world-saved-before-fault')\n"
               "  emf.save_player_data('0xaa', 'player-saved-before-fault')\n"
               "  emf.world_settings.list()\n"
               "  emf.save_world_data('corrupted-after-fault')\n"
               "end)\n");

    auto host = std::make_unique<Host>(&rig->api, rig->dir);
    REQUIRE(host->start_saves());
    host->load_all();
    REQUIRE(host->status("keeper") == "running");
    fire_load(1);
    host->tick(kServer);
    REQUIRE(rig->fake.hud["keeper.got"] == "[]");
    REQUIRE(rig->fake.hud["keeper.stale"] == "old_hud");

    // Fault right after queuing valid world & player saves.
    g_arm_lua_fault.store(true, std::memory_order_release);
    CHECK(run_guarded([&] { rig->run_command("keeper.save_and_crash"); }));
    CHECK(host->status("keeper").find("paused") == 0);

    // Flush the save writer and verify the complete pre-fault data is intact on disk (never lost or half-written).
    CHECK(host->flush_saves(5000, false) == 0);
    CHECK(read_text(world_file) == "world-saved-before-fault");
    const std::string players_raw = read_text(players_file);
    CHECK(players_raw.find("player-saved-before-fault") != std::string::npos);

    // Verify lock is free on another thread before proceeding to reload.
    Host* host_ptr = host.get();
    std::string paused_remote;
    const bool lock_free_after_fault =
        run_on_other_thread([host_ptr, &paused_remote] { paused_remote = host_ptr->status("keeper"); }, 3000);
    CHECK(lock_free_after_fault);
    if (!lock_free_after_fault) {
        host->stop_saves(5000);
        g = nullptr;
        g_sync_log = nullptr;
        host.release();
        rig.release();
        return;
    }
    CHECK(paused_remote.find("paused") == 0);

    // Further server ticks while paused must not overwrite the saved data.
    host->tick(kServer);
    CHECK(host->flush_saves(5000, false) == 0);
    CHECK(read_text(world_file) == "world-saved-before-fault");

    // Rewrite main.lua (as the user fixing the mod) and reload: gets a NEW Lua state, clears stale HUD, and receives
    // the intact saved world and player data on the next server tick.
    rewrite_main_bump(rig->dir, "keeper",
                      "emf.on_world_data(function(w, text)\n"
                      "  emf.hud('got', '[' .. text .. ']')\n"
                      "  emf.hud('old_global', tostring(old_state_marker))\n"
                      "  emf.hud('pdata', tostring(emf.player_data('0xaa')))\n"
                      "end)\n"
                      "emf.command('ping', '', function(w) emf.reply('pong_new') end)\n",
                      1);

    CHECK(run_guarded([&] { host->check_reload_now(); }));
    CHECK(host->status("keeper") == "running");
    CHECK(rig->fake.hud.count("keeper.stale") == 0);  // old HUD cleared even though the faulted Lua state was detached

    CHECK(run_guarded([&] { host->tick(kServer); }));
    CHECK(rig->fake.hud["keeper.got"] == "[world-saved-before-fault]");
    CHECK(rig->fake.hud["keeper.old_global"] == "nil");  // brand-new lua_State
    CHECK(rig->fake.hud["keeper.pdata"] == "player-saved-before-fault");

    rig->run_command("keeper.ping");
    REQUIRE_FALSE(rig->fake.replies.empty());
    CHECK(rig->fake.replies.back() == "pong_new");

    host->stop_saves(5000);
    DeleteFileW(world_file.c_str());
    DeleteFileW(players_file.c_str());
    g_sync_log = nullptr;
}

TEST_CASE("lua host: a client step never waits without a limit for a busy script, skips it, logs once, and keeps bus order") {
    HookReset reset;
    SyncLog slog;
    g_sync_log = &slog;
    Rig r(L"bounded_client_wait");
    r.api.log = f_sync_log;

    add_script(r.dir, "stuck",
               "n = 0\n"
               "emf.on_tick(function(w)\n"
               "  if w:is_server() then emf.log('hold_stuck')\n"
               "  else n = n + 1; emf.hud('n', tostring(n)) end\n"
               "end)\n");
    add_script(r.dir, "healthy",
               "c = 0\n"
               "emf.on_tick(function(w)\n"
               "  if w:is_client() then c = c + 1; emf.hud('c', tostring(c)) end\n"
               "end)\n");

    Host host(&r.api, r.dir);
    host.set_clock([] { return uint64_t{1000}; });
    host.load_all();

    {
        SyncHeldStep hold(slog, host, "hold_stuck");
        REQUIRE(hold.ok);

        // First 30 client steps skip immediately without logging.
        for (int i = 0; i < 30; ++i) host.tick(kClient);
        CHECK(r.fake.hud["healthy.c"] == "30");
        CHECK(r.fake.hud.count("stuck.n") == 0);

        // 31st client step waits up to the bounded limit, then gives up, skips "stuck", logs ONCE naming "stuck",
        // and still runs "healthy".
        uint64_t step31_ms = 0;
        HANDLE pending = nullptr;
        const bool step31_done = run_on_other_thread([&] { host.tick(kClient); }, 2000, &step31_ms, &pending);
        CHECK(step31_done);
        if (!step31_done) {
            hold.let_go();
            if (pending) {
                WaitForSingleObject(pending, 5000);
                CloseHandle(pending);
            }
            g_sync_log = nullptr;
            return;
        }
        CHECK(step31_ms >= 250);  // waited past normal brief overlap (preserves busy_elsewhere_long)
        CHECK(step31_ms < 2000);  // bounded wait
        CHECK(r.fake.hud["healthy.c"] == "31");
        CHECK(r.fake.hud.count("stuck.n") == 0);
        CHECK(slog.count_both("gave up waiting", "stuck") == 1u);

        // Steps 32..65 while "stuck" remains held: stay responsive, do NOT spam logs, and keep running "healthy".
        const uint64_t more_start = GetTickCount64();
        for (int i = 0; i < 34; ++i) host.tick(kClient);
        const uint64_t more_ms = GetTickCount64() - more_start;
        CHECK(more_ms < 1000);
        CHECK(r.fake.hud["healthy.c"] == "65");
        CHECK(slog.count_both("gave up waiting", "stuck") == 1u);  // logged only once for the streak

        hold.let_go();
    }

    // Once released, "stuck" runs again on the very next client step.
    host.tick(kClient);
    CHECK(r.fake.hud["stuck.n"] == "1");
    CHECK(r.fake.hud["healthy.c"] == "66");
    g_sync_log = nullptr;
}

TEST_CASE("lua host: bounded client wait with bus messages keeps FIFO order for waiting and sibling listeners") {
    HookReset reset;
    SyncLog slog;
    g_sync_log = &slog;
    Rig r(L"bounded_bus_order");
    r.api.log = f_sync_log;

    add_script(r.dir, "pub",
               "seq = 0\n"
               "emf.on_tick(function(w)\n"
               "  if w:is_server() then\n"
               "    seq = seq + 1\n"
               "    emf.bus.publish('ev', 'a' .. seq, 'client')\n"
               "    emf.bus.publish('ev', 'b' .. seq, 'client')\n"
               "  end\n"
               "end)\n");
    add_script(r.dir, "slow_sub",
               "got = ''\n"
               "emf.bus.subscribe('ev', function(w, src, p)\n"
               "  got = got .. (got == '' and '' or ',') .. p\n"
               "  emf.hud('got', got)\n"
               "end, 'client')\n"
               "emf.on_tick(function(w) if w:is_server() then emf.log('hold_sub') end end)\n");
    add_script(r.dir, "fast_sub",
               "got = ''\n"
               "emf.bus.subscribe('ev', function(w, src, p)\n"
               "  got = got .. (got == '' and '' or ',') .. p\n"
               "  emf.hud('got', got)\n"
               "end, 'client')\n");

    Host host(&r.api, r.dir);
    host.set_clock([] { return uint64_t{1000}; });
    host.load_all();

    // 1. Brief overlap (~100 ms): client step waits for slow_sub and delivers bus messages in FIFO order to both.
    {
        SyncHeldStep hold(slog, host, "hold_sub");
        REQUIRE(hold.ok);
        std::thread releaser([&] {
            Sleep(100);
            SetEvent(hold.release);
        });
        host.tick(kClient);
        releaser.join();
        hold.let_go();
    }
    CHECK(r.fake.hud["slow_sub.got"] == "a1,b1");
    CHECK(r.fake.hud["fast_sub.got"] == "a1,b1");

    // 2. Stuck listener (> 2 s): client step gives up after bounded time, logs once naming slow_sub, skips slow_sub,
    // and still delivers a2,b2 in exact FIFO order to fast_sub.
    {
        SyncHeldStep hold(slog, host, "hold_sub");
        REQUIRE(hold.ok);
        uint64_t wait_ms = 0;
        HANDLE pending = nullptr;
        const bool done = run_on_other_thread([&] { host.tick(kClient); }, 2000, &wait_ms, &pending);
        CHECK(done);
        if (!done) {
            hold.let_go();
            if (pending) {
                WaitForSingleObject(pending, 5000);
                CloseHandle(pending);
            }
            g_sync_log = nullptr;
            return;
        }
        CHECK(wait_ms < 2000);
        CHECK(r.fake.hud["slow_sub.got"] == "a1,b1");
        CHECK(r.fake.hud["fast_sub.got"] == "a1,b1,a2,b2");
        CHECK(slog.count_both("gave up waiting", "slow_sub") == 1u);
        hold.let_go();
    }
    // The missed messages precede the next batch for slow_sub. No replay for fast_sub.
    {
        SyncHeldStep hold(slog, host, "hold_sub");
        REQUIRE(hold.ok);
        hold.let_go();
    }
    host.tick(kClient);
    CHECK(r.fake.hud["slow_sub.got"] == "a1,b1,a2,b2,a3,b3");
    CHECK(r.fake.hud["fast_sub.got"] == "a1,b1,a2,b2,a3,b3");
    host.tick(kClient);
    CHECK(r.fake.hud["slow_sub.got"] == "a1,b1,a2,b2,a3,b3");
    CHECK(r.fake.hud["fast_sub.got"] == "a1,b1,a2,b2,a3,b3");
    g_sync_log = nullptr;
}

TEST_CASE("lua host: automatic reload checks cannot block a client step after the server heartbeat expires") {
    SyncLog slog;
    g_sync_log = &slog;
    Rig r(L"busy_reload");
    r.api.log = f_sync_log;
    add_script(r.dir, "held", "emf.on_tick(function(w) if w:is_server() then emf.log('hold_reload') end end)");
    add_script(r.dir, "other", "emf.on_tick(function(w) if w:is_client() then emf.log('other_step') end end)");
    Host host(&r.api, r.dir);
    SUBCASE("save worker checks the files") { REQUIRE(host.start_saves()); }
    SUBCASE("inline file check") {}
    host.load_all();
    SyncHeldStep hold(slog, host, "hold_reload");
    REQUIRE(hold.ok);
    Sleep(1100);  // client now owns the once-a-second reload check, even though the server is still in its tick
    HANDLE pending = nullptr;
    const bool done = run_on_other_thread([&] { host.tick(kClient); }, 1500, nullptr, &pending);
    CHECK(done);
    CHECK(slog.count("other_step") == 1);
    hold.let_go();
    if (pending) {
        WaitForSingleObject(pending, 5000);
        CloseHandle(pending);
    }
    host.stop_saves(5000);
    g_sync_log = nullptr;
}

TEST_CASE("lua host: missed client messages respect the publisher and subscriber load boundaries") {
    SyncLog slog;
    g_sync_log = &slog;
    Rig r(L"busy_bus_reload");
    r.api.log = f_sync_log;
    add_script(r.dir, "sender",
               "emf.command('send', '', function(w, args) emf.bus.publish('x', args[1], 'client') end)\n"
               "emf.command('fill', '', function() for i=1,256 do assert(emf.bus.publish('x', 'fill', 'client')) end end)");
    add_script(r.dir, "reader", R"(
        emf.bus.subscribe('x', function(w, src, p) emf.log('read ' .. p) end, 'client')
        emf.on_tick(function(w) if w:is_server() then emf.log('hold_reader') end end)
    )");
    Host host(&r.api, r.dir);
    host.load_all();
    {
        SyncHeldStep hold(slog, host, "hold_reader");
        REQUIRE(hold.ok);
        r.run_command("sender.send one");
        host.tick(kClient);
        r.run_command("sender.send two");
        host.tick(kClient);
        CHECK(slog.count("gave up waiting") == 1);
        CHECK(slog.count("read ") == 0);
        SUBCASE("a stalled listener cannot grow its history forever") {
            for (int i = 0; i < 17; ++i) {
                r.run_command("sender.fill");
                host.tick(kClient);
            }
            CHECK(slog.count("backlog for reader is full") == 1);
            hold.let_go();
            host.tick(kClient);
            CHECK(slog.count("read fill") == 4096);
            CHECK(slog.count("read one") == 0);
            g_sync_log = nullptr;
            return;
        }
    }
    SUBCASE("no new publication required for delivery") {
        host.tick(kClient);
        CHECK(slog.count("read one") == 1);
        CHECK(slog.count("read two") == 1);
    }
    SUBCASE("publisher reloaded") {
        rewrite_main_bump(r.dir, "sender", "emf.bus.publish('x', 'new', 'client')", 1);
        host.check_reload_now();
        host.tick(kClient);
        CHECK(slog.count("read ") == 1);
        CHECK(slog.count("read new") == 1);
    }
    SUBCASE("subscriber reloaded") {
        rewrite_main_bump(r.dir, "reader",
                          "emf.bus.subscribe('x', function(w, src, p) emf.log('read ' .. p) end, 'client')", 1);
        host.check_reload_now();
        r.run_command("sender.send new");
        host.tick(kClient);
        CHECK(slog.count("read ") == 1);
        CHECK(slog.count("read new") == 1);
    }
    g_sync_log = nullptr;
}

TEST_CASE("lua host: a fault releases the script's HUD, window and offers without waiting for a file edit") {
    HookReset reset;
    Rig r(L"fault_ui");
    with_world_settings(r.api);
    with_windows(r.api);
    with_offers(r.api);
    r.api.world_setting_info = fault_ws_info;
    add_script(r.dir, "owner", R"(
        emf.command('go', '', function(w)
            emf.hud('line', 'busy')
            emf.window('panel', {rows={{text='ready'}}}, function() emf.log('old window') end)
            emf.offer(w, 42, function() emf.log('old offer') end)
            emf.world_settings.list()
        end)
    )");
    Host host(&r.api, r.dir);
    host.load_all();
    g_arm_lua_fault = true;
    REQUIRE(run_guarded([&] { r.run_command("owner.go"); }));
    REQUIRE(host.status("owner").find("paused: hardware fault") == 0);
    REQUIRE(r.fake.windows.size() == 1);
    REQUIRE(r.fake.offers.size() == 1);
    CHECK_FALSE(r.fake.hud.count("owner.line"));
    CHECK(r.fake.windows_closed == std::vector<std::string>{"owner.panel"});
    const auto& win = r.fake.windows.front();
    EmfUiEvent closed{};
    closed.size = sizeof closed;
    closed.kind = EMF_UI_CLOSED;
    win.cb(kClient, &closed, win.user);
    const auto& offer = r.fake.offers.front();
    offer.cb(kServer, 1, 42, offer.user);
    CHECK_FALSE(logged("old window"));
    CHECK_FALSE(logged("old offer"));
    host.tick(kServer);
    CHECK(r.fake.offers_removed == std::vector<uint32_t>{42});
    rewrite_main_bump(r.dir, "owner", "emf.hud('line', 'back')", 1);
    host.check_reload_now();
    host.tick(kServer);
    CHECK(r.fake.hud["owner.line"] == "back");
    CHECK(r.fake.windows_closed.size() == 1);
    CHECK(r.fake.offers_removed.size() == 1);
}

TEST_CASE("lua host: a fault during command registration releases the host lock before pause") {
    auto r = std::make_unique<Rig>(L"fault_register");
    r->api.register_command_ex = [](const EmfCommandDef* d) {
        if (std::strcmp(d->name, "bad.boom") == 0) RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
        return f_register_command_ex(d);
    };
    add_script(r->dir, "bad", "emf.command('boom', '', function() end)");
    add_script(r->dir, "good", "emf.command('ping', '', function() emf.reply('pong') end)");
    auto host = std::make_unique<Host>(&r->api, r->dir);
    bool loaded = false;
    const bool done = run_on_other_thread([h = host.get(), &loaded] { loaded = run_guarded([&] { h->load_all(); }); }, 3000);
    CHECK((done && loaded));
    if (!done || !loaded) {
        host.release();
        r.release();
        return;
    }
    CHECK(host->status("bad").find("paused: hardware fault") == 0);
    CHECK(host->status("good") == "running");
    r->run_command("good.ping");
    REQUIRE_FALSE(r->fake.replies.empty());
    CHECK(r->fake.replies.back() == "pong");
}

TEST_CASE("lua host: C++ exceptions stay distinct from hardware faults at the callback boundary") {
    unsigned long code = 0;
    CHECK(run_guarded([] { emf::lua::run_callback([] { throw 42; }); }, &code));
    CHECK(code == 0);
    CHECK_FALSE(run_guarded([] {
        emf::lua::run_callback([] { RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr); });
    }, &code));
    CHECK(code == EXCEPTION_ACCESS_VIOLATION);

    Rig r(L"fault_errors");
    with_world_settings(r.api);
    r.api.world_setting_info = [](uint32_t, EmfWorldSettingInfo*) -> bool { throw 42; };
    add_script(r.dir, "errors", R"(
        assert(not pcall(function() error('ordinary error') end))
        assert(not pcall(emf.world_settings.list))
        emf.command('fail', '', function() error('expected Lua error') end)
    )");
    Host host(&r.api, r.dir);
    host.load_all();
    REQUIRE(host.status("errors") == "running");
    r.run_command("errors.fail");
    CHECK(host.status("errors").find("expected Lua error") != std::string::npos);
    CHECK_FALSE(logged("hardware fault"));
}
