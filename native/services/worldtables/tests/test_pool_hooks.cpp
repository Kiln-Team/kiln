// SPDX-License-Identifier: MIT
// Run the production callbacks on synthetic selector groups and typed gate events.
// The host uses ordinary memory copies in place of Windows SEH. No game code runs.
#define KWT_PAGER_HOST_TEST
#include "../pool_pager.cpp"
#include <cassert>
#include <numeric>
#include <thread>

namespace kwt::pool_pager {
namespace {
struct Sub { void* user; KilnGameFuncDestroyFn destroy; };
std::vector<Sub> installed;
size_t refuse;
KilnResult subscribe(void* user, KilnGameFuncDestroyFn destroy, KilnHandle* out) {
    if (installed.size() == refuse) return KILN_ERR_UNAVAILABLE;
    installed.push_back({user, destroy});
    *out = installed.size();
    return KILN_OK;
}
void subscriptions() {
    KilnGateFunctionsApi gate{};
    gate.header = {sizeof gate, KILN_GATE_FUNCTIONS_VERSION};
    gate.subscribe = +[](KilnOwner, const KilnGameFuncSubDesc* d, KilnGameFuncFn, void* user, KilnHandle* out) {
        assert(d->func_id != gf::tools::materialSelector::kStableId);
        return subscribe(user, d->destroy_user, out);
    };
    gate.subscribe_tap = +[](KilnOwner, const KilnGameFuncTapDesc* d, KilnGameTapFn, void* user, KilnHandle* out) {
        assert(d->func_id == gf::tools::materialSelector::kStableId);
        assert((d->flags & KILN_GF_SUB_CHECKED) && d->priority > 0);
        assert(d->tap_index == (installed.size() == 5 ? 1u : 0u));
        return subscribe(user, d->destroy_user, out);
    };
    gate.unsubscribe = +[](KilnHandle h) -> KilnResult {
        assert(h == installed.size());
        auto s = installed.back();
        if (s.destroy) s.destroy(s.user);
        installed.pop_back();
        return KILN_OK;
    };
    gf::bind(&gate);
    KilnApi api{};
    api.service = +[](KilnStr, uint32_t) -> const void* { return nullptr; };
    for (auto width : {64u, 105u}) {
        pool_room::Probe room;
        room.resolved.qualified = true;
        room.resolved.native_width = room.resolved.preview_width = width;
        HookProbe probe;
        probe.ready = true;
        PagedPoolConfig list{1, 3, "walls", std::vector<uint32_t>(width)};
        std::iota(list.items.begin(), list.items.end(), 1);
        std::string why;
        refuse = SIZE_MAX;
        assert(arm(&api, 1, room, probe, {list}, &why) && !armed() && installed.empty());
        list.items.push_back(width + 1);
        for (refuse = 0; refuse < 8; ++refuse) {
            assert(!arm(&api, 1, room, probe, {list}, &why));
            assert(!armed() && !why.empty() && installed.empty());
        }
        assert(arm(&api, 1, room, probe, {list}, &why) && armed() && installed.size() == 8);
        disarm();
        assert(!armed() && installed.empty());
    }
    gf::bind(nullptr);
    g_api = nullptr;
    std::puts("material subscriptions: clean widths, checked taps and rollback at all eight sites passed");
}

struct Call {
    KilnCallFrame frame{};
    KilnGameFuncCall call{};
    Call(void* a, void* b = nullptr, uint64_t c = 0, uint64_t d = 0) {
        frame.gpr[0] = reinterpret_cast<uintptr_t>(a);
        frame.gpr[1] = reinterpret_cast<uintptr_t>(b);
        frame.gpr[2] = c;
        frame.gpr[3] = d;
        call.frame = &frame;
    }
};

template<size_t N> struct Group {
    GroupHeader h{storage, 0, N};
    uintptr_t grow{1}, allocator{};
    SelectorRow storage[N];
    uint64_t selected{};
    uint8_t valid{}, pad[7]{}, mode{3}, tail[15]{};
};
template<size_t N> struct Hud {
    Group<N> groups[7];
    uint8_t active{3};
};

uint32_t generation;
KilnResult KILN_CALL state(KilnClientState* out) {
    out->generation = generation;
    return KILN_OK;
}

template<size_t N> void run() {
    using G = Group<N>;
    static_assert(offsetof(G, storage) == 40);
    static_assert(offsetof(G, selected) == 40 + 24*N);
    static_assert(sizeof(G) == 40 + 24*N + 32);
    std::vector<uint32_t> ids(2*N+5);
    std::iota(ids.begin(), ids.end(), 1000);
    assert(g_pager.configure(N, N, {{1, 3, "walls", ids}, {2, 2, "terrain", ids}}));
    g_current = g_pager;
    g_bases = {};
    g_layout.selector_stride = sizeof(G);
    g_layout.selector_mode = offsetof(G, mode);
    g_layout.selector_selected = offsetof(G, selected);
    g_layout.selector_valid = offsetof(G, valid);
    g_group_active_off = sizeof(G) * 7;
    g_native_width = N;
    KilnClientApi client{};
    client.state = state;
    g_client = &client;
    g_armed = true;

    Hud<N> full, second;
    auto& wall = full.groups[3];
    auto* rsp = reinterpret_cast<void*>(0x1000);
    auto enter = [&](Hud<N>& hud, uint8_t current) {
        on_selector_body({hud.groups, nullptr, current, rsp, 0});
    };
    auto leave = [&](Hud<N>& hud) { on_selector_done({rsp, hud.groups, 0}); };
    auto pick = [&](uint32_t item, bool cancelled = false) {
        Call c(full.groups, nullptr, 3, item);
        if (cancelled) c.call.flags |= KILN_GF_CALL_CANCELLED;
        on_pick_observe(gf::ui::ammoPick::Event(&c.call));
    };
    auto cycle = [&](int8_t step) {
        CycleResult result{};
        Call c(&result, &wall, uint8_t(step));
        gf::ui::ammoCycle::BeforeEvent event(&c.call);
        on_cycle_before(event);
        assert(event.cancelled() && c.frame.rax == uintptr_t(&result));
        assert(result.status == kCycleStatusOk && wall.valid && wall.selected < wall.h.count);
        assert(wall.h.data[wall.selected].item == result.item);
        return result.item;
    };
    auto lookup = [&](bool cancelled, uint32_t wanted) {
        PoolSpan span{ids.data(), ids.size()};
        Call c(&span);
        PoolSpan other{ids.data(), ids.size()};
        c.frame.rax = uintptr_t(cancelled ? &other : &span);
        if (cancelled) c.call.flags |= KILN_GF_CALL_CANCELLED;
        gf::build::materialPoolLookup::AfterEvent ev(&c.call);
        on_lookup_after(ev);
        assert(other.count == ids.size());
        assert(span.count <= N && span.count > 0);
        assert(std::find(span.data, span.data + span.count, wanted) != span.data + span.count);
    };
    // A game or Building Tools seed survives the body. Its finalizer sees every
    // row and can change both order and selected ID before the bounded copy.
    wall.storage[0].item = ids[0];
    wall.h.count = 1;
    enter(full, 0);
    assert(wall.h.data != wall.storage && wall.h.count == 1 && wall.h.data[0].item == ids[0]);
    assert(wall.h.capacity >= ids.size() && full.groups[0].h.data == full.groups[0].storage);
    for (size_t i = 0; i < ids.size(); ++i) {
        wall.h.data[i].item = ids[i];
        wall.h.data[i].stock = i;
    }
    wall.h.count = ids.size();
    std::swap(wall.h.data[N+1], wall.h.data[N+2]);
    wall.selected = 2*N+3;
    wall.valid = 1;
    leave(full);
    assert(wall.h.data == wall.storage && wall.h.capacity == N && wall.h.count == 5);
    assert(wall.valid && wall.selected == 3 && wall.storage[3].item == ids[2*N+3]);
    lookup(false, ids[2*N+3]);

    second.groups[3].mode = 4;
    enter(second, 1);
    second.groups[3].h.count = 1;
    second.groups[3].h.data[0].item = ids[4];
    leave(second);
    assert(second.groups[3].h.count == 1 && g_pager.group(3).backing.size() == ids.size());
    pick(ids[N+2]);
    assert(wall.valid && wall.selected == 1 && wall.storage[1].item == ids[N+2]);
    pick(ids[0], true);
    pick(42);
    assert(cycle(1) == ids[N+1]);
    assert(cycle(-3) == ids[N-1]);
    assert(cycle(1) == ids[N]);
    assert(cycle(-1) == ids[N-1]);
    assert(cycle(2) == ids[N+2]);
    enter(full, 0);
    assert(wall.h.count == ids.size() && wall.h.data[0].stock == 0);
    auto add = [&](uint64_t slot, uintptr_t caller) {
        Call c(&wall, &wall.h.data[0].item, 51, slot);
        c.call.caller = caller;
        gf::build::clientMaterialRowAdd::BeforeEvent event(&c.call);
        on_row_add_before(event);
        return !event.cancelled();
    };
    assert(add(3, 777) && !add(3, 777) && add(4, 777) && add(259, 777) && add(3, 778));
    // Reorder without a mode change, simulating a redirected finalizer.
    std::swap(wall.h.data[N+1], wall.h.data[0]);
    leave(full);
    assert(wall.valid && wall.selected == 0 && wall.storage[0].item == ids[N+2]);
    // A current tool permits only one item from beyond the first page.
    kiln::tools::MaterialPaging tools{};
    tools.header = {offsetof(kiln::tools::MaterialPaging, filter_terrain) + sizeof(tools.filter_terrain), 1};
    tools.filter_terrain = +[](uintptr_t, void* groups) -> bool {
        auto& terrain = static_cast<G*>(groups)[2];
        assert(terrain.h.count == N+1);
        terrain.h.data[0] = terrain.h.data[N];
        terrain.h.count = 1;
        terrain.selected = 0;
        terrain.valid = 1;
        return true;
    };
    g_tools = &tools;
    enter(full, 0);
    auto& terrain = full.groups[2];
    terrain.h.count = N+1;
    terrain.h.data[N].item = ids[N];
    leave(full);
    assert(terrain.h.count == 1 && terrain.storage[0].item == ids[N] && terrain.valid);

    g_tools = nullptr;
    // A fault must not switch off any of the fixed-array guards.
    log_fault_once("host");
    assert(armed());
    std::thread worker([&] { lookup(true, ids[N+2]); });
    worker.join();
    uint32_t missing = 99;
    Call append(&wall, &missing);
    gf::build::clientMaterialRowAdd::BeforeEvent before(&append.call);
    on_row_add_before(before);
    assert(before.cancelled() && add(3, 777));
    for (int g : {0, 1, 4, 5, 6}) {
        full.groups[g].h.count = N;
        Call other(&full.groups[g], &missing);
        gf::build::clientMaterialRowAdd::BeforeEvent event(&other.call);
        on_row_add_before(event);
        assert(!event.cancelled());
    }
    G preview;
    std::array<SelectorRow, 2*N> storage{};
    storage[N+3].item = ids[N+3];
    preview.h = {storage.data(), 2*N, 2*N};
    preview.valid = 1;
    preview.selected = N+3;
    Call pc(nullptr, nullptr, uintptr_t(&preview));
    gf::tools::materialPreview::BeforeEvent pb(&pc.call);
    gf::tools::materialPreview::AfterEvent pa(&pc.call);
    on_preview_before(pb);
    on_preview_before(pb);
    on_preview_after(pa);
    assert(preview.h.count == N && preview.selected == 3 && preview.h.data[3].item == ids[N+3]);
    on_preview_after(pa);
    assert(preview.h.count == 2*N && preview.h.data == storage.data() && preview.selected == N+3);

    // The game reuses its HUD allocation in a second world.
    pick(ids.back());
    lookup(false, ids.back());
    ++generation;
    lookup(false, ids.front());
    assert(g_pager.group(3).backing.empty() && !g_pager.group(3).remembered_item);
    wall.h.count = 0;
    wall.valid = 0;
    enter(full, 0);
    assert(wall.h.count == 0 && g_pager.group(3).backing.empty());
    leave(full);
    assert(!wall.valid && !wall.h.count && !g_pager.group(3).remembered_item);
    pick(ids.back());
    lookup(false, ids.back());
    // A missing done followed by a new call at the same depth must release
    // the first borrow before the next one, including the inline pointer.
    enter(full, 0);
    enter(full, 0);
    leave(full);
    assert(wall.h.data == wall.storage && wall.h.capacity == N);

    // Extended MaterialPaging (client.build_materials): reserves extra room, appends zero-stock mod rows past
    // native width before paging, and preserves them in Mode 0 while still dropping vanilla zero-stock rows.
    kiln::tools::MaterialPaging ext{};
    ext.header = {sizeof(ext), 1};
    ext.filter_terrain = +[](uintptr_t, void*) -> bool { return false; };
    ext.extra_count = +[](uint32_t g) -> uint32_t { return g == 3 ? 2u : 0u; };
    ext.keep_zero_stock = +[](uint32_t g, uint32_t item) -> bool { return g == 3 && item == 99001u; };
    ext.apply_materials = +[](uintptr_t, void* groups) -> bool {
        auto& w = static_cast<G*>(groups)[3];
        assert(w.h.capacity >= N + 2);
        if (w.h.count < w.h.capacity) {
            SelectorRow r{};
            r.item = 99001u;
            r.stock = 0;
            w.h.data[w.h.count++] = r;
        }
        return true;
    };
    g_tools = &ext;
    wall.mode = 0;
    wall.h.count = 0;
    enter(full, 0);
    for (size_t i = 0; i < N; ++i) {
        wall.h.data[i].item = ids[i];
        wall.h.data[i].stock = i + 1;
    }
    wall.h.data[N].item = 99000u;  // vanilla zero-stock row -> dropped in mode 0
    wall.h.data[N].stock = 0;
    wall.h.count = N + 1;
    wall.valid = 0;
    leave(full);
    assert(g_pager.group(3).backing.size() == N + 1);
    assert(g_pager.group(3).backing.back().item == 99001u && g_pager.group(3).backing.back().stock == 0);
    pick(99001u);
    assert(wall.valid && wall.h.count == 1 && wall.storage[0].item == 99001u);
    wall.mode = 3;
    g_tools = nullptr;
    disarm();
    g_client = nullptr;
    std::printf("material hook callbacks: width %zu passed\n", N);
}
} // namespace
} // namespace kwt::pool_pager

int main() {
    KilnHooksApi hooks{};
    hooks.header.size = sizeof hooks;
    hooks.code_state = +[](uintptr_t addr, size_t, uint32_t* state, uint64_t*) -> KilnResult {
        *state = static_cast<uint32_t>(addr - 1);
        return KILN_OK;
    };
    using kwt::pool_room::code_clean;
    assert(code_clean(&hooks, KILN_CODE_ORIGINAL + 1, 32));
    assert(code_clean(&hooks, KILN_CODE_MANAGED + 1, 32));
    assert(!code_clean(&hooks, KILN_CODE_FOREIGN + 1, 32));
    assert(!code_clean(&hooks, KILN_CODE_UNKNOWN + 1, 32));
    assert(!code_clean(&hooks, 0, 32) && !code_clean(nullptr, 1, 32));
    hooks.header.size = sizeof(KilnServiceHeader);
    assert(!code_clean(&hooks, 1, 32));
    kwt::pool_pager::subscriptions();
    kwt::pool_pager::run<64>();
    kwt::pool_pager::run<105>();
}
