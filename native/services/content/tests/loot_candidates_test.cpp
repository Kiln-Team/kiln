// SPDX-License-Identifier: MIT
// Random-loot rolls with more than 1,024 candidates on the host: loot_candidates.h itself, hooked into a model of the game's
// roll and its shuffle draw, built from the disassembly of server 27410843 (docs/re/content.md 8.4). No game memory, no Wine.
// The gate functions API is a fake that keeps the two subscriptions. Each case runs in a process of its own.
//
// The model, function by function (RVAs on 27410843):
//  - Roll 0x170430: a list on its stack (data = inline entries, count 0, capacity 1,024, grow callback 0x16d350, allocator
//    0); every item whose labels match is a push of 12 bytes; its release at the end goes through the list's allocator when
//    the entries are not the inline ones.
//  - Policy 0x16d350: the capacity doubles until it holds the request, then ChangeCapacity 0x1715f0 (12-byte entries): past
//    1,024 it takes the allocator word (+0x20, bit 0 = may grow), allocates through `call [vtbl+8]`, copies, frees the old
//    block through `jmp [vtbl+0x10]`; no allocator: "No allocator set in BaseDynamicArray".
//  - Shuffle scratch 0x9373d0 (0x2f0 bytes): the world's allocator at +0, bit sets at +0x20, +0xc0, +0x160 with it and the
//    fourth at +0x1f8 with none; each {bits, count, allocator, 1,024 inline bits}.
//  - Draw 0x94c1c0: makes all four as long as there are candidates (resize 0x172110, each with the allocator it has): past
//    1,024 bits without one: "Allocator not set in BitArray".
//  - Scratch destructor 0x926110: frees the fourth set's bits through that set's allocator when they are not the inline ones.
#include <windows.h>

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iomanip>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <vector>

// What loot_candidates.h includes, parsed before the macros below: libstdc++ has its own __try.
#include "../../quests/summon_room_core.h"
#include "content.h"
#include "game_functions/content.g.h"
#include "game_functions/gamedata.g.h"
#undef __try
#define __try if (true)
#define __except(x) else
#include "../loot_candidates.h"
#undef __except
#undef __try
#define __try try

static int failures = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);    \
            ++failures;                                                  \
        }                                                                \
    } while (0)

namespace {

// ---- the fakes: Kiln's API, its log, the guarded copy and the gate functions
bool feature_on = true;
std::map<std::string, int64_t> constants = {
    {"content/lootcand.cap", 0x10},     {"content/lootcand.alloc", 0x20},    {"content/lootcand.room", 1024},  {"content/lootcand.buf", 0x28},
    {"content/lootcand.alloc_slot", 8}, {"content/lootcand.free_slot", 16},  {"content/lootpick.count", 0x10}, {"content/lootpick.set4", 0x1f8},
    {"content/lootbits.alloc", 0x10},   {"content/lootbits.room", 1024},     {"content/lootbits.buf", 0x18}};
std::vector<std::string> asked;
std::vector<std::pair<int, std::string>> lines;
std::map<uint32_t, std::pair<KilnGameFuncFn, void*>> hooks;
std::vector<uint32_t> flags;
int refuse_grow = 0, unsubscribed = 0;  // the next installations of the grow hook that are refused

const KilnApi api = [] {
    KilnApi a{};
    a.size = sizeof a;
    a.feature = [](KilnStr name) -> bool {
        asked.emplace_back(name.ptr, name.len);
        return feature_on;
    };
    a.constant = [](KilnStr name, int64_t* out) -> KilnResult {
        const std::string n(name.ptr, name.len);
        asked.push_back(n);
        const auto it = constants.find(n);
        if (it == constants.end()) return KILN_ERR_UNAVAILABLE;
        *out = it->second;
        return KILN_OK;
    };
    return a;
}();
constexpr uint32_t kGrow = kiln::gate::functions::content::lootCandidatesGrow::kStableId, kPick = kiln::gate::functions::content::lootShufflePick::kStableId;

void fake_gate() {
    static KilnGateFunctionsApi g{};
    g.header = {sizeof g, KILN_GATE_FUNCTIONS_VERSION};
    g.info = [](uint32_t id, KilnGameFuncInfo* out) -> KilnResult {
        std::memset(out, 0, sizeof *out);
        out->size = sizeof *out, out->stable_id = id, out->state = KILN_GF_STATE_RESOLVED, out->address = 0x1000;
        return KILN_OK;
    };
    g.subscribe = [](KilnOwner, const KilnGameFuncSubDesc* desc, KilnGameFuncFn fn, void* user, KilnHandle* out) -> KilnResult {
        if (desc->func_id == kGrow && refuse_grow > 0) return --refuse_grow, KILN_ERR_UNAVAILABLE;
        CHECK(desc->phase == KILN_GF_PHASE_BEFORE);
        hooks[desc->func_id] = {fn, user}, flags.push_back(desc->flags);
        *out = desc->func_id;
        return KILN_OK;
    };
    g.unsubscribe = [](KilnHandle h) -> KilnResult { return ++unsubscribed, hooks.erase(static_cast<uint32_t>(h)), KILN_OK; };
    kiln::gate::functions::bind(&g);
}
void before(uint32_t func, const void* a, uint64_t b) {
    const auto it = hooks.find(func);
    if (it == hooks.end()) return;  // the game as shipped
    uint64_t stack[1] = {};
    KilnCallFrame frame{};
    frame.gpr[0] = reinterpret_cast<uint64_t>(a), frame.gpr[1] = b;
    frame.stack = stack;
    KilnGameFuncCall call{};
    call.size = sizeof call, call.func_id = func, call.frame = &frame;
    it->second.first(&call, it->second.second);
}
size_t logged(const char* part, int level = -1) {
    return static_cast<size_t>(std::count_if(lines.begin(), lines.end(), [&](const auto& l) { return l.second.find(part) != std::string::npos && (level < 0 || l.first == level); }));
}
}  // namespace

namespace kc {
const KilnApi* g_api = &api;
KilnOwner g_owner = 7;
Engine E;
void logf(int level, const char* fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    lines.emplace_back(level, line);
}
bool rd(uintptr_t at, void* out, size_t n) { return at > 0x10000 && (std::memcpy(out, reinterpret_cast<const void*>(at), n), true); }
}  // namespace kc

// ---- the game
namespace game {
struct Fatal : std::runtime_error {
    using std::runtime_error::runtime_error;
};
constexpr size_t kRoom = 1024;
#pragma pack(push, 4)
struct Entry {
    uint32_t a, b, c;
};
struct List {
    Entry* data;
    uint64_t count, cap;
    void* grow;
    uint64_t alloc;
    Entry inline_buf[kRoom];
};
#pragma pack(pop)
static_assert(sizeof(Entry) == 12 && offsetof(List, cap) == 0x10 && offsetof(List, alloc) == 0x20 && offsetof(List, inline_buf) == 0x28);

// The world's allocator: the same five-slot interface.
struct Heap {
    void* const* vtable;
    uint64_t allocated = 0, released = 0;
};
void* heap_get(Heap* h, size_t size, size_t, uint8_t, uint8_t) { return ++h->allocated, std::malloc(size); }
void heap_put(Heap* h, void* p, uint8_t) { ++h->released, std::free(p); }
void* const kHeapTable[5] = {nullptr, reinterpret_cast<void*>(&heap_get), reinterpret_cast<void*>(&heap_put), nullptr, nullptr};
void* allocate(uint64_t allocator, size_t size) {
    auto* const o = reinterpret_cast<Heap*>(allocator & ~uint64_t{1});
    return reinterpret_cast<void* (*)(void*, size_t, size_t, uint8_t, uint8_t)>(o->vtable[1])(o, size, 0x10, 0, 0);
}
void release(uint64_t allocator, void* p) {
    auto* const o = reinterpret_cast<Heap*>(allocator & ~uint64_t{1});
    reinterpret_cast<void (*)(void*, void*, uint8_t)>(o->vtable[2])(o, p, 0);
}

void change_capacity(List* l, uint64_t want) {
    before(kGrow, l, want);
    if (want == l->cap) return;
    Entry* const old = l->data;
    const bool heap = old != l->inline_buf;
    Entry* fresh = want ? l->inline_buf : nullptr;
    if (want > kRoom) {
        if (!(l->alloc & ~uint64_t{1}) || !(l->alloc & 1)) throw Fatal("No allocator set in BaseDynamicArray");
        fresh = static_cast<Entry*>(allocate(l->alloc, want * sizeof(Entry)));
    }
    l->count = std::min(l->count, want);
    if (fresh && fresh != old) std::memcpy(static_cast<void*>(fresh), old, l->count * sizeof(Entry));
    if (heap) release(l->alloc, old);
    l->data = fresh, l->cap = want;
}

struct Bits {
    uint64_t* data;
    uint64_t count, alloc, inline_bits[16];
};
struct Scratch {
    uint64_t alloc, system;
    uint8_t rng[0x10];
    Bits set1;
    uint64_t pad1;
    Bits set2;
    uint64_t pad2;
    Bits set3;
    Bits set4;
    uint8_t rest[0x2f0 - 0x290];
};
static_assert(offsetof(Scratch, set1) == 0x20 && offsetof(Scratch, set2) == 0xc0 && offsetof(Scratch, set3) == 0x160 && offsetof(Scratch, set4) == 0x1f8 &&
              offsetof(Scratch, set4.alloc) == 0x208 && sizeof(Scratch) == 0x2f0);
void resize(Bits* b, uint64_t allocator, uint64_t n) {
    if (b->alloc != allocator) b->alloc = allocator;  // (the game frees the set first: here they are always the inline ones)
    const auto words = [](uint64_t bits) { return (bits + 63) / 64; };
    if (words(n) != words(b->count)) {
        uint64_t* fresh = b->inline_bits;
        if (n > kRoom) {
            if (!b->alloc) throw Fatal("Allocator not set in BitArray");
            fresh = static_cast<uint64_t*>(allocate(b->alloc, words(n) * 8));
        }
        if (fresh != b->data) {
            std::memcpy(fresh, b->data, std::min(words(n), words(b->count)) * 8);
            if (b->data != b->inline_bits) release(b->alloc, b->data);
            b->data = fresh;
        }
    }
    b->count = n;
}
void make(Scratch* s, Heap* heap) {
    std::memset(static_cast<void*>(s), 0, sizeof *s);
    for (Bits* b : {&s->set1, &s->set2, &s->set3, &s->set4}) b->data = b->inline_bits, b->count = kRoom;
    s->alloc = reinterpret_cast<uint64_t>(heap);
    for (Bits* b : {&s->set1, &s->set2, &s->set3}) resize(b, s->alloc, 0);
}
void destroy(Scratch* s) {
    for (Bits* b : {&s->set4, &s->set3, &s->set2, &s->set1})
        if (b->data && b->data != b->inline_bits) release(b->alloc, b->data);
}
struct Request {
    Scratch* scratch;
    const Entry* candidates;
    uint64_t count;
};
// Draws from a shuffle bag: every bit of every set is written.
void draw(const Request& r) {
    before(kPick, nullptr, reinterpret_cast<uint64_t>(&r));
    if (!r.count) return;
    for (Bits* b : {&r.scratch->set3, &r.scratch->set1, &r.scratch->set2, &r.scratch->set4}) {
        resize(b, b->alloc, r.count);
        for (uint64_t i = 0; i < r.count; ++i) b->data[i / 64] |= uint64_t{1} << (i % 64);
        CHECK(b->data[(r.count - 1) / 64] >> ((r.count - 1) % 64) & 1);
    }
}

// One roll with this many matching items, from a shuffle bag or not. "": it ends as the game's rolls do.
std::string roll(Scratch* s, uint32_t candidates, bool bag) {
    auto list = std::make_unique<List>();
    List& l = *list;
    l.data = l.inline_buf, l.count = 0, l.cap = kRoom, l.grow = nullptr, l.alloc = 0;
    try {
        for (uint32_t i = 0; i < candidates; ++i) {
            if (l.count + 1 > l.cap) {
                uint64_t cap = l.cap;
                while (cap < l.count + 1) cap *= 2;
                change_capacity(&l, cap);
            }
            l.data[l.count++] = {i, ~i, i * 7};
        }
        for (uint32_t i = 0; i < candidates; ++i)
            if (l.data[i].a != i || l.data[i].b != ~i || l.data[i].c != i * 7) return "a candidate is not the one that was put in";
        if (bag) draw({s, l.data, l.count});
        if (l.data != l.inline_buf) release(l.alloc, l.data);
    } catch (const Fatal& e) {
        return e.what();
    }
    return "";
}
}  // namespace game

namespace {
using game::roll;
struct World {
    game::Heap heap{game::kHeapTable};
    game::Scratch scratch;
    World() { game::make(&scratch, &heap); }
};
bool ready(std::string* why = nullptr) {
    std::string w;
    const bool on = kc::lootroom::ready(&w);
    CHECK(on == w.empty());
    if (why) *why = w;
    return on;
}

void as_shipped() {  // why this is here
    World w;
    CHECK(roll(&w.scratch, 1024, true).empty());
    CHECK(roll(&w.scratch, 1025, false) == "No allocator set in BaseDynamicArray");
    CHECK(hooks.empty() && lines.empty());
}
void lists_grow() {
    CHECK(ready() && ready());
    CHECK(hooks.size() == 2 && flags.size() == 2 && unsubscribed == 0);
    for (const uint32_t f : flags) CHECK(f == (KILN_GF_SUB_CHECKED | KILN_GF_SUB_NO_CALLER));
    World w;
    const game::Scratch made = w.scratch;
    for (const uint32_t n : {0u, 1u, 900u, 1024u}) CHECK(roll(&w.scratch, n, false).empty());
    CHECK(std::memcmp(&made, &w.scratch, sizeof made) == 0);
    CHECK(roll(&w.scratch, 300, true).empty() && roll(&w.scratch, 1024, true).empty() && w.scratch.set4.alloc == 0);
    CHECK(kc::lootroom::g_alloc.allocated == 0 && w.heap.allocated == 0 && lines.empty());  // up to 1,024: not a byte, not a line
    CHECK(roll(&w.scratch, 300, true).empty());  // the draw before leaves the fourth set 300 bits long
    for (const uint32_t n : {1025u, 2048u, 2049u, 16335u, 70000u, 1025u, 40u, 5000u})
        for (const bool bag : {false, true}) {
            const std::string r = roll(&w.scratch, n, bag);
            if (!r.empty()) std::printf("  %u candidates%s: %s\n", n, bag ? ", from a bag" : "", r.c_str());
            CHECK(r.empty());
        }
    CHECK(kc::lootroom::g_alloc.allocated > 0 && kc::lootroom::g_alloc.allocated == kc::lootroom::g_alloc.released);  // each list's blocks went back
    CHECK(w.scratch.set4.alloc == w.scratch.alloc);
    game::destroy(&w.scratch);  // the world ends
    CHECK(w.heap.allocated > 0 && w.heap.allocated == w.heap.released);
    World next;  // and the next one's scratch is made anew
    CHECK(roll(&next.scratch, 1500, true).empty() && next.scratch.set4.alloc == next.scratch.alloc);
    game::destroy(&next.scratch);
    CHECK(next.heap.allocated == next.heap.released);
    CHECK(logged("its list grows", KILN_LOG_INFO) == 1 && logged("its bits grow with the others", KILN_LOG_INFO) == 1 && lines.size() == 2);
}
void odd_scratch() {  // not as the game makes it: not written, said once
    CHECK(ready());
    for (const std::function<void(World&)>& change : std::vector<std::function<void(World&)>>{
             [](World& w) { w.scratch.set2.alloc = 0; }, [](World& w) { w.scratch.set4.count = 1025; }, [](World& w) { w.scratch.set4.data = nullptr; },
             [](World& w) { w.scratch.alloc = 0; }}) {
        World w;
        change(w);
        const game::Scratch was = w.scratch;
        game::Entry e{};
        const game::Request r{&w.scratch, &e, 5000};
        before(kPick, nullptr, reinterpret_cast<uint64_t>(&r));
        CHECK(std::memcmp(&was, &w.scratch, sizeof was) == 0);
    }
    const game::Request none{nullptr, nullptr, 5000};
    before(kPick, nullptr, reinterpret_cast<uint64_t>(&none)), before(kPick, nullptr, 0);
    CHECK(lines.size() == 1 && logged("left to the game", KILN_LOG_WARN) == 1);
    World w;  // one with an allocator of its own is the game's
    game::Heap other{game::kHeapTable};
    w.scratch.set4.alloc = reinterpret_cast<uint64_t>(&other);
    CHECK(roll(&w.scratch, 3000, true).empty() && other.allocated == 1 && w.scratch.set4.alloc == reinterpret_cast<uint64_t>(&other));
}
void unknown(const char* part) {
    std::string why, again;
    CHECK(!ready(&why) && !ready(&again) && why == again && why.find(part) != std::string::npos);
    CHECK(hooks.empty() && lines.empty());  // the caller says it, when it matters
    World w;
    CHECK(roll(&w.scratch, 1024, true).empty());
}
void no_feature() { feature_on = false, unknown("sigdb feature content.loot_candidates"); }
void no_constant() { constants.erase("content/lootbits.buf"), unknown("sigdb feature content.loot_candidates"); }
void other_list() { constants["content/lootcand.alloc"] = 0x30, unknown("differently from what Kiln knows"); }
void other_set() { constants["content/lootpick.set4"] = 0x160, unknown("differently from what Kiln knows"); }
void other_slot() { constants["content/lootcand.free_slot"] = 0, unknown("differently from what Kiln knows"); }
void refused() {  // neither without the other
    refuse_grow = 99, unknown("could not be hooked safely");
    CHECK(unsubscribed == 1);
}
void refused_once() {
    refuse_grow = 2;
    CHECK(ready() && hooks.size() == 2 && unsubscribed == 0);
}

// the names asked for are the ones the signature files define
void names() {
    CHECK(ready() && asked.size() == 12);
    for (const char* file : {"server.d", "client.d"}) {
        std::ifstream f(std::string(SIGDB) + "/symbols/" + file + "/limits-ids.json");
        std::stringstream ss;
        ss << f.rdbuf();
        const std::string src = ss.str(), features = src.substr(std::min(src.size(), src.find("\"features\"")));
        for (const std::string& name : asked) {
            const bool found = features.find("\"" + name + "\"") != std::string::npos;
            if (!found) std::printf("  %s: %s is not there\n", file, name.c_str());
            CHECK(found);
        }
    }
}
}  // namespace

int main() {
    fake_gate();
    const std::pair<const char*, void (*)()> cases[] = {
        {"as shipped", as_shipped}, {"lists grow", lists_grow}, {"odd scratch", odd_scratch}, {"no feature", no_feature}, {"no constant", no_constant},
        {"other list", other_list}, {"other set", other_set}, {"other slot", other_slot}, {"refused", refused}, {"refused once", refused_once}, {"names", names}};
    int bad = 0;
    for (const auto& [name, run] : cases) {
        std::fflush(stdout);
        const pid_t pid = fork();
        if (pid == 0) {
            run();
            if (failures)
                for (const auto& l : lines) std::printf("  log: %s\n", l.second.c_str());
            std::fflush(stdout);
            _exit(failures ? 1 : 0);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        const bool ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
        std::printf("%s %s\n", ok ? "ok  " : "FAIL", name), bad += !ok;
    }
    std::printf("loot candidates: %s\n", bad ? "FAILED" : "all cases passed");
    return bad ? 1 : 0;
}
