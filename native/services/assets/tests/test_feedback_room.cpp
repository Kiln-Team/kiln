// SPDX-License-Identifier: MIT
// feedback_room.h over a model of the client's code (27410447): its 18 numbers in a buffer, and a pool that reads them from there as the
// game's own instructions do. No game file. feedback_room_sigdb_test.py runs "sweep" over the code of the archived clients.
#include "../feedback_room.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string_view>

using namespace ka::feedback_room;
namespace tr = ka::texture_room;
using Bytes = std::vector<uint8_t>;

template <class T>
void put(Bytes& b, size_t at, T v) {
    if (b.size() < at + sizeof v) b.resize(at + sizeof v);
    std::memcpy(b.data() + at, &v, sizeof v);
}
template <class T>
T get(const Bytes& b, size_t at) {
    T v;
    std::memcpy(&v, b.data() + at, sizeof v);
    return v;
}

// ---- the count ----
const Walk& walk(std::string_view name) {
    for (const Walk& w : tr::kWalks)
        if (w.name == name) return w;
    std::abort();
}
using Images = std::vector<uint32_t>;               // what stands for each image's content
using ListOf = std::vector<std::vector<uint32_t>>;  // image numbers
void hash(Bytes& b, size_t at, uint32_t content) { put(b, at + tr::kHash, tr::Hash{content ? 100 + content : 0, content, 7, 9}); }
// One resource with the same images and lists in every block it has.
Bytes resource(const Walk& w, const Images& images, const ListOf& lists) {
    Bytes b(0x200);
    const uint32_t entry = w.at ? 0xc : 8;
    const auto array = [&](size_t field, uint32_t n, size_t bytes) {
        const size_t at = b.size();
        b.resize(at + bytes);
        put(b, field, static_cast<int32_t>(at - field));
        put(b, field + 4, n);
        return at;
    };
    for (size_t i = 0; i < w.count; ++i) {
        const size_t place = w.places[i], at = array(place, static_cast<uint32_t>(images.size()), images.size() * 0x60);
        for (size_t k = 0; k < images.size(); ++k) hash(b, at + k * 0x60 + w.at, images[k]);
        const size_t list = array(place + 8, static_cast<uint32_t>(lists.size()), lists.size() * entry);
        for (size_t k = 0; k < lists.size(); ++k) {
            const size_t numbers = array(list + k * entry + (entry - 8), static_cast<uint32_t>(lists[k].size()), lists[k].size() * 4);
            for (size_t j = 0; j < lists[k].size(); ++j) put(b, numbers + j * 4, lists[k][j]);
        }
    }
    return b;
}
Bytes tree(std::initializer_list<uint32_t> images) {
    Bytes b(0x1b8);
    size_t i = 0;
    for (uint32_t c : images) hash(b, walk("cards").places[i++], c);
    return b;
}
uint32_t count(std::initializer_list<std::pair<const char*, Bytes>> all, bool doubt = false) {
    Lists l;
    for (const auto& [name, bytes] : all) l.resource(walk(name), bytes.data(), bytes.size());
    assert(l.doubt() == doubt);
    return l.different();
}
void counting() {
    const Images four{1, 2, 3, 4};
    assert(count({{"material", resource(walk("material"), four, {{0, 1}, {2, 3}, {0, 1}})}}) == 2);
    // The same images in the same order are one list, whatever brings them. Another order or one more is another list.
    for (const char* name : {"blending", "decal", "scatter", "gi", "terrain", "mixed"}) {
        const Walk& w = walk(name);
        assert(count({{"material", resource(walk("material"), four, {{0, 1}})}, {name, resource(w, {9, 1, 2}, {{1, 2}})}}) == 1);
        assert(count({{name, resource(w, four, {{0, 1}, {1, 0}, {0, 1, 2}, {}})}}) == 4);
        assert(count({{name, resource(w, four, {})}, {name, resource(w, {}, {})}}) == 0);
        assert(count({{name, resource(w, four, {{0, 1, 2, 3, 0, 1, 2, 3}})}}) == 1 && count({{name, resource(w, four, {{0, 1, 2, 3, 0, 1, 2, 3, 0}})}}, true) == 0);
        assert(count({{name, resource(w, four, {{0, 4}})}}, true) == 1);  // an image that isn't there
        Bytes cut = resource(w, four, {{0, 1}});
        cut.resize(cut.size() - 1);
        count({{name, cut}}, true);
        cut.resize(w.places[0] + 15);
        assert(count({{name, cut}}, true) == 0);
    }
    // A distant tree: its first image alone, and with the others it has.
    assert(count({{"cards", tree({1, 2, 3, 4})}}) == 2 && count({{"cards", tree({1, 0, 3, 0})}, {"material", resource(walk("material"), {1, 3}, {{0}, {0, 1}})}}) == 2);
    assert(count({{"cards", tree({1, 0, 0, 0})}}) == 1 && count({{"cards", Bytes(0x100)}}, true) == 1);
    Lists l;
    l.resource(walk("decal"), nullptr, 0);
    assert(l.doubt());
    // In the one walk, beside the other two counts.
    const Bytes bytes = resource(walk("material"), four, {{0, 1}, {2, 3}});
    const Bytes keys(64);
    Lists lists;
    const tr::Count textures = tr::count([&](uint32_t type, const uint8_t** k, uint64_t* n) { return *k = keys.data(), *n = type == walk("material").type ? 2 : 0, true; },
                                         [&](const uint8_t*, const uint8_t** b, uint64_t* n) { return *b = bytes.data(), *n = bytes.size(), true; }, lists);
    assert(textures.textures() == 4 && lists.different() == 2 && !lists.doubt());
}
void decision() {
    assert(!more(kGameLists, false, false) && !more(kGameLists + 256, false, false) && more(kGameLists + 257, false, false));
    assert(!more(0, false, false) && more(0, true, false) && more(0, false, true));
    assert(made_line(nullptr) == "texture feedback lists: room for 16,383 at once instead of the game's 4,095");
    assert(made_line("a hook is missing") == "texture feedback lists: the game's 4,095 stay, a hook is missing");
    Lists l;
    l.unsure();
    assert(counted(l).find("0 or more (not all could be counted) different ones in this start, the game alone has 4,507") != std::string::npos);
}

// ---- the code, and who runs it ----
struct Model final : PatchTarget {
    Bytes code = Bytes(0x4000, 0xcc);
    Addresses at{};
    std::vector<size_t> written;  // which numbers got another value, in order
    std::vector<size_t> tried;    // ... and which were written as they are
    size_t fail_write = SIZE_MAX, fail_read = SIZE_MAX;
    size_t fail_change = SIZE_MAX, lost = SIZE_MAX;  // refused only with another value, and unreadable once all 18 are written
    bool fail_undo = false, fail_fallback = false, stuck = false;  // stuck: only another value stays
    uintptr_t base = 0x10000;

    Model() {
        std::vector<std::string_view> names;
        for (size_t i = 0; i < kNumbers.size(); ++i) {
            size_t n = 0;
            while (n < names.size() && names[n] != kNumbers[i].symbol) ++n;
            if (n == names.size()) names.push_back(kNumbers[i].symbol);
            at[i] = base + 0x100 * (n + 1);
            if (kNumbers[i].byte()) code[at[i] - base + kNumbers[i].at] = 12;
            else put(code, at[i] - base + kNumbers[i].at, value(kNumbers[i].part, kStock));
        }
        assert(names.size() == 12);
    }
    uint32_t number(size_t i) const {
        const size_t where = at[i] - base + kNumbers[i].at;
        return kNumbers[i].byte() ? code[where] : get<uint32_t>(code, where);
    }
    uint32_t number(std::string_view symbol, bool byte) const {
        for (size_t i = 0; i < kNumbers.size(); ++i)
            if (kNumbers[i].symbol == symbol && kNumbers[i].byte() == byte) return number(i);
        std::abort();
    }
    bool is(uint32_t places) const {
        for (size_t i = 0; i < kNumbers.size(); ++i)
            if (number(i) != value(kNumbers[i].part, places)) return false;
        return true;
    }
    size_t which(uintptr_t address) const {
        for (size_t i = 0; i < kNumbers.size(); ++i)
            if (at[i] + kNumbers[i].at == address) return i;
        std::abort();
    }
    bool read_bytes(uintptr_t a, void* out, size_t n) override {
        if (which(a) == fail_read || (which(a) == lost && written.size() == kNumbers.size())) return false;
        return std::memcpy(out, &code[a - base], n), true;
    }
    bool apply_patch(uintptr_t a, const void* bytes, size_t n, KilnHandle* out) override {
        const bool same = !std::memcmp(bytes, &code[a - base], n);
        if (which(a) == fail_write || (which(a) == fail_change && !same)) return false;
        (same ? tried : written).push_back(which(a));
        undo.push_back({a, Bytes(&code[a - base], &code[a - base] + n)});
        std::memcpy(&code[a - base], bytes, n);
        return *out = undo.size(), true;
    }
    bool revert_patch(KilnHandle h) override {
        const auto& [a, b] = undo[h - 1];
        if (fail_undo || (stuck && std::memcmp(&code[a - base], b.data(), b.size()))) return false;
        ++reverted;
        return std::memcpy(&code[a - base], b.data(), b.size()), true;
    }
    bool fallback_restore(uintptr_t a, const void* bytes, size_t n) override { return !fail_fallback && (std::memcpy(&code[a - base], bytes, n), true); }

    size_t reverted = 0;

private:
    std::vector<std::pair<uintptr_t, Bytes>> undo;
};

// The game's pool of lists (b5d10, b6d80, bb950 and the five readers), with every number out of the code it would run.
struct Pool {
    const Model& m;
    struct Record {
        uint32_t times = 0;
        bool used = false;
    };
    std::vector<Record> records;
    std::vector<uint32_t> free;
    std::vector<uint32_t> counters;
    Pool(const Model& model, uint32_t setting) : m(model), records(setting), counters(m.number("assets/FeedbackCounters", false) / 4) {
        for (uint32_t p = m.number("assets/FeedbackFree", false); p; --p) free.push_back(p);
        // What goes through all of them, and the map, have room for each.
        for (const char* n : {"assets/FeedbackMap", "assets/FeedbackReadBuffer", "assets/FeedbackReadPart", "assets/FeedbackReadLoop"}) assert(m.number(n, false) == setting);
        assert(free.size() + 1 == setting && counters.size() == size_t{setting} * 16);
    }
    uint32_t take() {
        if (free.empty()) return 0;
        const uint32_t place = free.back();
        free.pop_back();
        Record& r = records.at(place);
        r.times = (r.times & m.number("assets/FeedbackMake", false)) | 1;
        r.used = true;
        return r.times << m.number("assets/FeedbackMake", true) | place;
    }
    // Every reader: the record of a handle that is still good, or none.
    Record* read(uint32_t handle) {
        Record* found[5];
        size_t i = 0;
        for (const char* n : {"assets/FeedbackRelease", "assets/FeedbackDrop", "assets/FeedbackIndex", "assets/FeedbackUpdate", "assets/FeedbackReleaseAll"}) {
            Record& r = records.at(handle & m.number(n, false));
            found[i++] = r.times == handle >> m.number(n, true) ? &r : nullptr;
        }
        for (Record* f : found) assert(f == found[0]);
        return found[0];
    }
    uint32_t place(uint32_t handle) { return static_cast<uint32_t>(read(handle) - records.data()); }
    void release(uint32_t handle) {
        Record* r = read(handle);
        assert(r && r->used);
        r->used = false;
        ++r->times;
        free.push_back(static_cast<uint32_t>(r - records.data()));
    }
};
void play(const Model& m, uint32_t setting) {
    assert(m.is(setting));
    Pool pool(m, setting);
    std::vector<uint32_t> handles;
    std::vector<bool> places(setting);
    for (uint32_t i = 1; i < setting; ++i) {
        handles.push_back(pool.take());
        const uint32_t p = pool.place(handles.back());
        assert(handles.back() && p && p < setting && !places[p]);
        places[p] = true;
        // The shaders' number: the place times 16, then a level. All of it inside the counters.
        assert(size_t{p} * 16 + 15 < pool.counters.size());
    }
    assert(!pool.take());  // none left, and nobody else's place
    // A place is given out again and again. An old handle never opens the new list, and the count of times comes round cleanly.
    for (uint32_t p : {1u, setting - 1}) {
        uint32_t handle = handles[p - 1];
        assert(pool.place(handle) == p);
        for (uint32_t round = 0; round < (1u << (32 - place_bits(setting))) / 2 + 3; ++round) {
            pool.release(handle);
            assert(!pool.read(handle));
            const uint32_t next = pool.take();
            assert(next && next != handle && pool.place(next) == p);
            handle = next;
        }
    }
}

// A change that stopped halfway and could not be taken back: the cache is made with the game's 4,096 places over what the code says by then.
// No list may be worse off than blurry. The pool is one block of 4,096 records. Four readers ask whether a handle's block and place exist;
// the one that gives a place back (b8d80) doesn't, and only two of the four call it (b8ee0, bf190).
void half_way(const Model& m, bool works) {
    const auto n = [&](const char* name, bool byte = false) { return m.number(name, byte); };
    // What holds the lists has room for each, and what goes through them stays inside it.
    assert(n("assets/FeedbackFree") < kStock && n("assets/FeedbackMap") >= kStock && n("assets/FeedbackCounters") >= kStock * kCounters);
    assert(n("assets/FeedbackReadLoop") >= kStock && n("assets/FeedbackReadLoop") <= n("assets/FeedbackReadBuffer"));
    assert(n("assets/FeedbackReadPart") <= n("assets/FeedbackReadBuffer") && n("assets/FeedbackReadLoop") * kCounters <= n("assets/FeedbackCounters"));
    std::vector<uint32_t> times(kStock);
    const auto block = [&](const char* name, uint32_t handle) { return (handle & n(name)) >> place_bits(kStock); };
    const auto find = [&](const char* name, uint32_t handle) -> uint32_t* {
        uint32_t& r = times[handle & n(name) & place_mask(kStock)];
        return r == handle >> n(name, true) ? &r : nullptr;
    };
    for (uint32_t place : {1u, 2u, 1023u, kStock - 1})
        for (uint32_t round = 0; round < 9; ++round) {
            uint32_t& r = times[place];
            r = (r & n("assets/FeedbackMake")) | 1;
            const uint32_t handle = r << n("assets/FeedbackMake", true) | place;
            for (const char* name : {"assets/FeedbackIndex", "assets/FeedbackUpdate", "assets/FeedbackDrop", "assets/FeedbackReleaseAll"}) {
                uint32_t* found = block(name, handle) ? nullptr : find(name, handle);
                assert(!found || found == &r);  // its own, or none
                assert(found || !works);
                if (!found || (name != std::string_view("assets/FeedbackDrop") && name != std::string_view("assets/FeedbackReleaseAll"))) continue;
                assert(!block("assets/FeedbackRelease", handle));  // it would read behind the one block
                assert(!find("assets/FeedbackRelease", handle) || find("assets/FeedbackRelease", handle) == &r);
            }
            ++r;
        }
}

struct Start {
    Model m;
    Room room;
    Bytes settings = Bytes(0x80, 0xee);
    const char* why = nullptr;
    uint32_t seen = 0;
    Start() { put(settings, kPlacesAt, kStock); }
    void run() {
        const Bytes before = settings;
        int cache = 0, calls = 0;
        void* made = room.make(m, m.at, settings.data(), [&]() -> void* { return ++calls, seen = get<uint32_t>(settings, kPlacesAt), &cache; }, &why);
        assert(made == &cache && calls == 1 && settings == before);
    }
};
void one_moment() {
    {
        Start s;
        play(s.m, kStock);
        s.run();
        assert(!s.why && s.seen == kLarge && s.m.written.size() == 18);
        assert(s.m.tried.size() == 18 && s.m.reverted == 18);  // each as it is first, and then with the change
        for (size_t i = 0; i < 18; ++i) assert(s.m.written[i] == i && s.m.tried[i] == i);
        play(s.m, kLarge);
        // Another cache in the same process finds the code as it is, and has to be as large.
        s.run();
        assert(!s.why && s.seen == kLarge && s.m.written.size() == 18);
    }
    const auto stays = [](auto change, std::string_view why) {
        Start s;
        change(s);
        const Bytes code = s.m.code;
        s.run();
        assert(s.why == why && s.seen != kLarge && s.m.code == code);
        return s.m.written.size();
    };
    for (size_t i = 0; i < 18; ++i) {
        assert(stays([i](Start& s) { s.m.code[s.m.at[i] - s.m.base + kNumbers[i].at] ^= 1; }, "the game's code reads otherwise") == 0);
        assert(stays([i](Start& s) { s.m.fail_read = i; }, "the game's code reads otherwise") == 0);
        // A number nobody may write is found before any gets another value.
        assert(stays([i](Start& s) { s.m.fail_write = i; }, "a change was refused") == 0);
        // A change that fails all the same: what was written before it goes back, one way or the other.
        for (bool stuck : {false, true}) assert(stays([&](Start& s) { s.m.fail_change = i, s.m.stuck = stuck; }, "a change was refused") == i);
        assert(stays([i](Start& s) { s.m.fail_change = i, s.m.fail_undo = true; }, "a change was refused") == 0);
        // ... and when it can't go back either, the game runs on with what there is.
        Start s;
        s.m.fail_change = i, s.m.stuck = s.m.fail_fallback = true;
        s.run();
        assert(s.seen == kStock && s.m.written.size() == i && (i ? s.why == std::string_view("a change failed and could not be taken back") : s.m.is(kStock)));
        half_way(s.m, !i || i == 17);
    }
    {
        // All 18 are written, and one can't be read again. When the last one, which lets more lists in, doesn't go back, there is memory for them.
        Start s;
        s.m.lost = 3, s.m.stuck = s.m.fail_fallback = true;
        s.run();
        assert(!s.why && s.seen == kLarge && s.m.is(kLarge));
    }
    assert(stays([](Start& s) { put(s.settings, kPlacesAt, 0x2000u); }, "the game asks for another number than expected") == 0);
    Model m;
    const char* why = nullptr;
    Room room;
    assert(!room.make(m, m.at, nullptr, []() -> void* { return nullptr; }, &why) && why && m.written.empty());
}

// ---- the sweep ----
const Bytes kReader{0x90, 0x25, 0xff, 0x0f, 0, 0, 0x8b, 0xd0, 0x48, 0xd3, 0xea, 0x48, 0x6b, 0xc9, 0x38, 0xc1, 0xea, 12};
const Bytes kMaker{0x48, 0xb8, 0x25, 0x49, 0x92, 0x24, 0x49, 0x92, 0x24, 0x49, 0x41, 0x81, 0xe0, 0xfe, 0xff, 0x0f, 0, 0x41, 0x8b, 0xc0, 0xc1, 0xe0, 12};
Bytes text(std::initializer_list<std::pair<size_t, Bytes>> parts) {
    Bytes b(0x2000, 0x90);
    for (const auto& [at, part] : parts) std::copy(part.begin(), part.end(), b.begin() + static_cast<std::ptrdiff_t>(at));
    return b;
}
void sweeping() {
    const auto of = [](const Bytes& b) { return sweep(b.data(), b.size(), 0x1000); };
    const auto with = [](Bytes b, size_t at, uint8_t v) { return b[at] = v, b; };
    Bytes longer = kReader;
    longer[0] = 0x81, longer[1] = 0xe2;
    assert((of(text({{0x100, kReader}, {0x400, longer}, {0x800, kMaker}})) == Picture{{0x1102, 0x1402}, {0x180d}}));
    for (size_t size = 0; size <= kMaker.size(); ++size) sweep(kMaker.data(), size, 0), sweep(kReader.data(), std::min(size, kReader.size()), 0);
    assert(of(Bytes(kReader.begin(), kReader.end())).readers.size() == 1 && of(kMaker).makers.size() == 1);
    // Somebody else's: another shift, another record, another mask.
    for (const Bytes& b : {with(kReader, 17, 13), with(kReader, 14, 0x40), with(kReader, 3, 0x1f)}) assert(of(text({{0x100, b}})) == Picture{});
    for (const Bytes& b : {with(kMaker, 22, 13), with(kMaker, 2, 0x26), with(kMaker, 14, 0x7f)}) assert(of(text({{0x100, b}})) == Picture{});
    Model m;
    const Picture p = known(m.at);
    assert(p.readers.size() == 5 && p.makers.size() == 1 && std::is_sorted(p.readers.begin(), p.readers.end()));
}

// sweep <file with the code> <address of its first byte> <the 12 addresses, in the order of the numbers' symbols>
int over_a_client(int argc, char** argv) {
    std::ifstream f(argv[2], std::ios::binary);
    const Bytes code{std::istreambuf_iterator<char>(f), {}};
    Addresses at{};
    int next = 4;
    for (size_t i = 0; i < at.size(); ++i) {
        if (i && std::string_view(kNumbers[i].symbol) == kNumbers[i - 1].symbol) {
            at[i] = at[i - 1];
            continue;
        }
        if (next == argc) return 2;
        at[i] = std::strtoull(argv[next++], nullptr, 0);
    }
    const uintptr_t base = std::strtoull(argv[3], nullptr, 0);
    if (next != argc || code.empty()) return 2;
    for (size_t i = 0; i < at.size(); ++i) {
        const PatchSite s = kNumbers[i].site(at[i]);
        if (s.address < base || s.address + s.width > base + code.size() || std::memcmp(&code[s.address - base], s.original.data(), s.width)) {
            std::printf("%s +%u holds another number\n", s.name, kNumbers[i].at);
            return 1;
        }
    }
    const Picture all = sweep(code.data(), code.size(), base);
    for (uintptr_t r : all.readers) std::printf("reader %llx\n", static_cast<unsigned long long>(r));
    for (uintptr_t r : all.makers) std::printf("maker %llx\n", static_cast<unsigned long long>(r));
    return all == known(at) ? 0 : 1;
}

int main(int argc, char** argv) {
    if (argc > 4 && std::string_view(argv[1]) == "sweep") return over_a_client(argc, argv);
    counting();
    decision();
    one_moment();
    sweeping();
    std::puts("PASS assets.feedback_room: the count, 12 and 14 bits in one pool, every change failing once, and a sweep that sees one more");
}
