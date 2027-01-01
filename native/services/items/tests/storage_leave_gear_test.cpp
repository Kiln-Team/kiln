// SPDX-License-Identifier: MIT
// Queued gear changes (item costs, gear writes, upgrades) on a PlayerStorage whose player has left, and on that player's
// own backpack: production gear.cpp over a fake item, with the storage guard answering as storage.cpp does for a holder
// waiting for teardown and for a character past its last world save. Its own answers are tested by storage_native_test.cpp. Host only: no game, Windows code or Wine.
#include <cstddef>
void* _aligned_malloc(size_t, size_t);  // unused registration path; removed by section GC
#include "../gear.cpp"
#include "../storage_guard.h"
#include "gf_test_shim.h"

#include <map>

namespace kitems {
Engine E{};
namespace {
int passed = 0, failed = 0;
#define CHECK(x) ((x) ? ++passed : (++failed, std::printf("FAIL line %d: %s\n", __LINE__, #x)))

constexpr uint32_t kPlayer = 1, kHolder = 900, kPage = 901, kBag = 902, kBagPage = 903;
constexpr uint32_t kSword = 0x1234, kOre = 0x77, kStamp = 7, kGroup = 55;
constexpr uint32_t kStored = 5000, kWorn = 5001;  // an item entity in the storage, one in the player's backpack
constexpr uint32_t kGem = 5002;
constexpr uint64_t kAccState = 11, kAccPerks = 12, kAccLevel = 13, kAccDur = 14;

bool departed_now = false;    // the storage
bool player_departed = false;  // the player's own character
bool in_storage(uint32_t e) { return e == kHolder || e == kPage; }
bool fake_contains(uint32_t e) { return in_storage(e); }
bool fake_departed(uint32_t e) { return (departed_now && in_storage(e)) || (player_departed && e == kPlayer); }
uint32_t fake_departed_players() { return player_departed ? 1u << (kPlayer - 1) : 0; }
bool fake_available(uint32_t e) { return !fake_departed(e); }
template <class Guards> void install(Guards& g) {
    g.contains = &fake_contains;
    g.available = &fake_available;
    if constexpr (requires { g.departed; })
        g.departed = &fake_departed;
    if constexpr (requires { g.departed_players; })
        g.departed_players = &fake_departed_players;
}

std::map<std::pair<uint32_t, uint64_t>, std::vector<uint8_t>> components;
std::map<uint32_t, std::vector<Stack>> pages;  // page entity -> its 8 stacks
std::map<uint32_t, std::vector<uint32_t>> trees;  // holder -> pages
uint8_t gear_info[128]{}, ore_info[128]{};
uint8_t desc_current[16]{}, desc_max[16]{};
int wear_calls = 0, job_calls = 0, removals = 0;

template <class T> void put(std::vector<uint8_t>& b, size_t at, T v) { std::memcpy(b.data() + at, &v, sizeof v); }
int32_t durability(uint32_t item) {
    int32_t v = 0;
    std::memcpy(&v, components.at({item, kAccDur}).data() + 8, 4);
    return v;
}
void item_entity(uint32_t e, uint64_t slot) {
    std::vector<uint8_t> state(kItemStateSize);
    put(state, 0, slot);
    put(state, 8, kSword);
    put(state, 0x0E, uint16_t{2});  // DurabilityInitialized
    components[{e, kAccState}] = state;
    std::vector<uint8_t> dur(16);
    put(dur, 0, kGroup);
    put(dur, 4, uint16_t{8});
    dur[6] = 1;
    dur[7] = 2;
    put(dur, 8, int32_t{100});
    put(dur, 12, int32_t{160});
    components[{e, kAccDur}] = dur;
}
void world() {
    components.clear();
    pages.clear();
    trees = {{kHolder, {kPage}}, {kPlayer, {kBagPage}}, {kBag, {kBagPage}}};
    for (uint32_t page : {kPage, kBagPage})
        pages[page].assign(kSlotsPerPage, Stack{});
    for (auto& [page, stacks] : pages)
        for (uint32_t i = 0; i < kSlotsPerPage; ++i)
            stacks[i].slot = KILN_SLOT_ID(page, i);
    pages[kPage][0] = {KILN_SLOT_ID(kPage, 0), kSword, 1, kStored};
    pages[kPage][1] = {KILN_SLOT_ID(kPage, 1), kOre, 20, 0};
    pages[kBagPage][0] = {KILN_SLOT_ID(kBagPage, 0), kSword, 1, kWorn};
    item_entity(kStored, KILN_SLOT_ID(kPage, 0));
    item_entity(kWorn, KILN_SLOT_ID(kBagPage, 0));
    departed_now = player_departed = false;
    wear_calls = job_calls = removals = 0;
}

namespace gf_items = kiln::gate::functions::items;
struct Fakes {
    kiln::gate::functions::ScopedFake read = kiln::gate::functions::world::readOther::set_fake(
        [](void* out, void*, uint64_t acc, uint32_t e) -> void* {
            auto* ps = static_cast<PtrSize*>(out);
            auto i = components.find({e, acc});
            *ps = i == components.end() ? PtrSize{} : PtrSize{i->second.data(), i->second.size()};
            return out;
        });
    kiln::gate::functions::ScopedFake write = gf_items::writeOther::set_fake(
        [](void* out, void*, void*, uint64_t acc, uint32_t e, uint8_t) -> void* {
            auto* ps = static_cast<PtrSize*>(out);
            *ps = {components.at({e, acc}).data(), components.at({e, acc}).size()};
            return out;
        });
    kiln::gate::functions::ScopedFake tracker = gf_items::jobTracker::set_fake([](void* j) -> void* { return j; });
    kiln::gate::functions::ScopedFake flag = gf_items::jobWriteFlag::set_fake([](void*) -> uint8_t { return 0; });
    kiln::gate::functions::ScopedFake find = kiln::gate::functions::content::itemRegistryFind::set_fake(
        [](uint32_t item, void*) -> void* { return item == kSword ? gear_info : item == kOre ? ore_info : nullptr; });
    kiln::gate::functions::ScopedFake attr = gf_items::attrFind::set_fake([](void* out, uint32_t id, void*) -> void* {
        *static_cast<AttrRef*>(out) = {0, {}, 0, id == 100 ? desc_current : desc_max};
        return out;
    });
    kiln::gate::functions::ScopedFake enabled = gf_items::enableDurability::set_fake([](const void*) -> bool { return true; });
    kiln::gate::functions::ScopedFake wear = gf_items::wearDelta::set_fake(
        [](void* dur, const void*, int32_t delta, uint32_t, void*) {
            ++wear_calls;
            auto* v = reinterpret_cast<int32_t*>(static_cast<uint8_t*>(dur) + 8);
            *v += delta;
        });
    kiln::gate::functions::ScopedFake changed = gf_items::attrChanged::set_fake([](void*, void*) {});
};

Access access() {
    Access a{};
    a.ctx = a.job = a.storage = a.items = a.attributes = reinterpret_cast<void*>(0x1000);
    a.balancing = reinterpret_cast<void*>(0x2000);
    a.acc[A_ITEMSTATE] = kAccState;
    return a;
}
Reader reader(const Access& a) {
    Reader r{};
    r.a = &a;
    r.acc_perks = kAccPerks;
    r.acc_level = kAccLevel;
    r.acc_dur = kAccDur;
    r.items = a.items;
    r.attributes = a.attributes;
    return r;
}

KilnCostResult cost(uint32_t kind, uint32_t holder, uint64_t slot, uint32_t item, uint32_t pide, uint32_t count = 1,
                    uint32_t amount = 10) {
    const Access a = access();
    const Reader r = reader(a);
    costs::Job job{};
    job.cost.size = sizeof job.cost;
    job.cost.kind = kind;
    job.cost.holder = holder;
    job.cost.slot = slot;
    job.cost.item = item;
    job.cost.item_entity = pide;
    job.cost.item_stamp = pide ? kStamp : 0;
    job.cost.expected_count = count;
    job.cost.amount = amount;
    KilnCostResult res{};
    CostCall call{&r, &job, &res, false};
    cost_impl(&call);
    return res;
}

// A wear, then a restore, of the item in the storage named through the storage's holder.
void item_costs() {
    Fakes fakes;
    world();
    auto res = cost(KILN_COST_GEAR_WEAR, kHolder, KILN_SLOT_ID(kPage, 0), kSword, kStored);
    CHECK(res.state == KILN_COST_COMMITTED && durability(kStored) == 90 && wear_calls == 1);
    world();
    departed_now = true;
    res = cost(KILN_COST_GEAR_WEAR, kHolder, KILN_SLOT_ID(kPage, 0), kSword, kStored);
    CHECK(res.state == KILN_COST_REFUSED && res.refusal == KILN_COST_STALE_SELECTION);
    CHECK(durability(kStored) == 100 && wear_calls == 0);
    res = cost(KILN_COST_GEAR_RESTORE, kHolder, KILN_SLOT_ID(kPage, 0), kSword, kStored);
    CHECK(res.state == KILN_COST_REFUSED && res.refusal == KILN_COST_STALE_SELECTION && durability(kStored) == 100);
    // a storage that waits for teardown says nothing about the player's own backpack ...
    res = cost(KILN_COST_GEAR_WEAR, kPlayer, KILN_SLOT_ID(kBagPage, 0), kSword, kWorn);
    CHECK(res.state == KILN_COST_COMMITTED && durability(kWorn) == 90);
    // ... their last world save does
    world();
    player_departed = true;
    for (uint32_t kind : {uint32_t(KILN_COST_GEAR_WEAR), uint32_t(KILN_COST_GEAR_RESTORE)}) {
        res = cost(kind, kPlayer, KILN_SLOT_ID(kBagPage, 0), kSword, kWorn);
        CHECK(res.state == KILN_COST_REFUSED && res.refusal == KILN_COST_STALE_SELECTION && durability(kWorn) == 100);
    }
    pages[kBagPage][1] = {KILN_SLOT_ID(kBagPage, 1), kOre, 20, 0};
    res = cost(KILN_COST_STACK_TAKE, kPlayer, KILN_SLOT_ID(kBagPage, 1), kOre, 0, 20, 5);
    CHECK(res.state == KILN_COST_REFUSED && res.refusal == KILN_COST_STALE_SELECTION && job_calls == 0);
    res = cost(KILN_COST_STACK_REFUND, kPlayer, 0, kOre, 0, 0, 5);
    CHECK(res.state == KILN_COST_REFUSED && res.refusal == KILN_COST_STALE_SELECTION && job_calls == 0);
    // another holder's item is nobody's who left
    res = cost(KILN_COST_GEAR_WEAR, kHolder, KILN_SLOT_ID(kPage, 0), kSword, kStored);
    CHECK(res.state == KILN_COST_COMMITTED && durability(kStored) == 90);
    // a stack cost: refused before any transaction
    world();
    departed_now = true;
    res = cost(KILN_COST_STACK_TAKE, kHolder, KILN_SLOT_ID(kPage, 1), kOre, 0, 20, 5);
    CHECK(res.state == KILN_COST_REFUSED && res.refusal == KILN_COST_STALE_SELECTION);
    CHECK(job_calls == 0 && pages.at(kPage)[1].count == 20);
    res = cost(KILN_COST_STACK_REFUND, kHolder, 0, kOre, 0, 0, 5);
    CHECK(res.state == KILN_COST_REFUSED && res.refusal == KILN_COST_STALE_SELECTION && job_calls == 0);
    // the control: a player who stays
    world();
    res = cost(KILN_COST_STACK_TAKE, kHolder, KILN_SLOT_ID(kPage, 1), kOre, 0, 20, 5);
    CHECK(res.state == KILN_COST_COMMITTED && job_calls == 1 && pages.at(kPage)[1].count == 15);
}

KilnItemsGearResult write(uint32_t entity) {
    const Access a = access();
    const Reader r = reader(a);
    Req q{};
    q.r.size = sizeof q.r;
    q.r.flags = KILN_ITEMS_GEAR_DURABILITY;
    q.r.entity = entity;
    q.r.stamp = kStamp;
    q.r.durability = 40;
    KilnItemsGearResult res{};
    RunCall call{&r, &q, &res};
    run_impl(&call);
    return res;
}

void gear_writes() {
    Fakes fakes;
    world();
    CHECK(write(kStored).status == KILN_ITEMS_GEAR_DONE && durability(kStored) == 40);
    world();
    departed_now = true;
    CHECK(write(kStored).status == KILN_ITEMS_GEAR_STALE && durability(kStored) == 100);
    CHECK(write(kWorn).status == KILN_ITEMS_GEAR_DONE && durability(kWorn) == 40);
    world();
    player_departed = true;
    CHECK(write(kWorn).status == KILN_ITEMS_GEAR_STALE && durability(kWorn) == 100);
    CHECK(write(kStored).status == KILN_ITEMS_GEAR_DONE && durability(kStored) == 40);
    // a gem in the worn weapon, and one that lies in nothing (on the ground)
    world();
    item_entity(kGem, KILN_SLOT_ID(kWorn, 0));
    CHECK(write(kGem).status == KILN_ITEMS_GEAR_DONE);
    player_departed = true;
    item_entity(kGem, KILN_SLOT_ID(kWorn, 0));
    CHECK(write(kGem).status == KILN_ITEMS_GEAR_STALE && durability(kGem) == 100);
    item_entity(kGem, 0);
    CHECK(write(kGem).status == KILN_ITEMS_GEAR_DONE);
}

// A dry run: it checks and counts everything an upgrade would do.
KilnItemsUpgradeResult upgrade_dry(uint32_t item, uint32_t payer) {
    const Access a = access();
    const Reader r = reader(a);
    UpReq q{};
    q.r.size = sizeof q.r;
    q.r.flags = KILN_ITEMS_UPGRADE_DRY_RUN;
    q.r.player = kPlayer;
    q.r.gear.size = sizeof q.r.gear;
    q.r.gear.entity = item;
    q.r.gear.stamp = kStamp;
    q.r.cost_count = 1;
    q.r.costs[0].item = kOre;
    q.r.costs[0].count = 5;
    q.r.payer_count = 1;
    q.r.payers[0] = payer;
    KilnItemsUpgradeResult res{};
    UpCall call{&r, &q, &res, false, false, false};
    run_upgrade_impl(&call);
    return res;
}

void upgrades() {
    Fakes fakes;
    world();
    pages[kBagPage][1] = {KILN_SLOT_ID(kBagPage, 1), kOre, 9, 0};
    CHECK(upgrade_dry(kWorn, kHolder).status == KILN_ITEMS_GEAR_DONE);
    CHECK(upgrade_dry(kStored, kBag).status == KILN_ITEMS_GEAR_DONE);
    departed_now = true;
    CHECK(upgrade_dry(kWorn, kHolder).status == KILN_ITEMS_UPGRADE_BAD_PAYER);  // the storage pays nothing
    CHECK(upgrade_dry(kStored, kBag).status == KILN_ITEMS_GEAR_STALE);          // the item is in the storage
    CHECK(upgrade_dry(kWorn, kBag).status == KILN_ITEMS_GEAR_DONE);
    // the player has left: neither their item is upgraded nor do they pay, also not as the request's own player
    world();
    pages[kBagPage][1] = {KILN_SLOT_ID(kBagPage, 1), kOre, 9, 0};
    CHECK(upgrade_dry(kStored, kPlayer).status == KILN_ITEMS_GEAR_DONE);
    player_departed = true;
    CHECK(upgrade_dry(kWorn, kHolder).status == KILN_ITEMS_GEAR_STALE);
    CHECK(upgrade_dry(kStored, kPlayer).status == KILN_ITEMS_UPGRADE_BAD_PAYER);
    CHECK(upgrade_dry(kStored, kHolder).status == KILN_ITEMS_GEAR_DONE);
}
}  // namespace

void items_log(int, const char*, ...) {}
const KilnApi* items_api() { return nullptr; }
KilnOwner items_owner() { return 1; }
uintptr_t items_server_world() { return 1; }
uint64_t items_next_ticket() { return 1; }
uint64_t current_step() { return 1; }
uint32_t stamp_for(uint32_t, uint32_t) { return kStamp; }
bool read_pages(const Access&, KilnEntity e, PageSet* out, bool* initialized) {
    *out = {};
    auto tree = trees.find(e);
    if (initialized)
        *initialized = tree != trees.end();
    if (tree == trees.end())
        return false;
    for (uint32_t page : tree->second) {
        auto& p = out->p[out->n++];
        p.entity = page;
        std::copy(pages.at(page).begin(), pages.at(page).end(), p.s);
    }
    return true;
}
bool setup_flags(const Access&, KilnEntity e, uint8_t* flags) {
    *flags = 0;
    return trees.count(e) != 0;
}
// The game's take of an exact slot, standing in for the transaction (engine.cpp's own refusals: move_test.cpp).
bool run_job(const Access&, const Job& job, uint8_t*, KilnItemsResult* res, unsigned long*) {
    ++job_calls;
    if (job.take)
        pages.at(KILN_SLOT_INVENTORY(job.r.slot))[KILN_SLOT_INDEX(job.r.slot)].count -= job.r.count;
    res->status = KILN_ITEMS_DONE;
    res->done = job.r.count;
    return true;
}
void abandon_tx(uint8_t*) {}
// A dry run never reaches the payment.
bool tx_begin(const Access&, KilnEntity, uint8_t*, bool*) { return false; }
bool tx_takes_plain_only(const uint8_t*) { return false; }

int run_tests() {
    gf_test_shim::bind();
    F.sym = true;
    F.info_rarity = 0;
    F.info_perk_ids = 4;
    F.info_levels = 4 + 4 * gear::kPerkSlots;
    F.state_item = 8;
    F.state_bits = 0x0E;
    F.state_rarity = 16;
    F.state_level = 17;
    F.init_bit = 2;
    F.equipped_bit = 8;
    F.attr_dur = 100;
    F.attr_dur_max = 101;
    E.item_flags = 112;
    std::memcpy(desc_current, &kGroup, 4);
    std::memcpy(desc_max, &kGroup, 4);
    const uint16_t one = 1;
    std::memcpy(desc_max + 0xC, &one, 2);
    static StorageGuards guards{};
    install(guards);
    storage_guards.store(&guards);
    item_costs();
    gear_writes();
    upgrades();
    std::printf("storage_leave_gear: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
}  // namespace kitems

int main() { return kitems::run_tests(); }
