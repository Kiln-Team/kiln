// SPDX-License-Identifier: MIT
// Effect pictures taking turns (texture_turns.h) against a made-up game: a pool of pages that comes back two frames late, a table of
// effects with its idle list, and the routines around them, as docs/re/effect-pictures.md describes them. No game.
// effect_pictures_code_test.py runs the same rules on the game's own code.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "../texture_turns.h"

namespace tp = kvx::texpool;

namespace {

int g_failed = 0;
void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
    g_failed += !ok;
}

constexpr tp::TurnsLayout kAt{0x178, 0x1c38, 0xc0, 0x2128, 0x2130, 0x20f8, 4, 0xc, 0xe, 0x98, 0x5c8, 0x20, 0x30, 0x5a0, 0x38, 0x36, 0x528, 0x530};
constexpr uint64_t kPage = 4096;

// A picture's size in the plan is whole 64 KiB pages and the driver's 128 KiB: the made-up driver takes just that.
struct Picture {
    tp::Texture texture;
    uint32_t pages = 0;
};

struct Game {
    std::vector<uint8_t> sys = std::vector<uint8_t>(0x2200), loader = std::vector<uint8_t>(0x700), records, table, bits = std::vector<uint8_t>(64);
    std::vector<Picture> pictures;
    struct Fx {
        std::vector<uint32_t> pictures;
        std::vector<uint64_t> handles;
        bool mine = true;
    };
    std::vector<Fx> effects;
    std::map<uint32_t, uint32_t> place_of;  // picture -> its record
    struct Record {
        int picture = -1;
        uint32_t refs = 0;
        bool waiting = false, reading = false, there = false;
        std::pair<uint32_t, uint32_t> pages{};  // from, how many
    };
    std::vector<Record> live;
    std::vector<uint32_t> free_places;
    std::vector<bool> used_pages;
    std::deque<std::pair<int, std::pair<uint32_t, uint32_t>>> ring;  // frame, pages
    int frame_now = 0, made = 0, refused = 0, reads = 0;
    std::vector<uint32_t> thrown;  // what Kiln threw out, in order
    bool evict_faults = false;
    uint64_t now = 1000;
    tp::Turns kiln;
    tp::Turns::Frame last;
    uint32_t stuck_frames = 0;

    template <class T>
    T& at(std::vector<uint8_t>& v, int64_t o) { return *reinterpret_cast<T*>(v.data() + o); }
    uint8_t* fx(uint32_t e) { return table.data() + e * 0xc0; }
    template <class T>
    T& of(uint32_t e, int64_t o) { return *reinterpret_cast<T*>(fx(e) + o); }

    Game(uint32_t pages, uint32_t slots = 64) : records(64 * slots), live(slots), used_pages(pages) {
        for (uint32_t i = slots; i-- > 0;) free_places.push_back(i);
        at<uintptr_t>(sys, kAt.loader) = reinterpret_cast<uintptr_t>(loader.data());
        at<uintptr_t>(sys, kAt.pending) = reinterpret_cast<uintptr_t>(bits.data());
        at<uintptr_t>(loader, kAt.records) = reinterpret_cast<uintptr_t>(records.data());
        at<uint64_t>(loader, kAt.page) = kPage;
        count();
    }
    uint32_t free_pages() { return static_cast<uint32_t>(std::count(used_pages.begin(), used_pages.end(), false)); }
    void count() {
        at<uint32_t>(loader, kAt.pool + 0x18) = free_pages();
        at<uint64_t>(loader, kAt.free_slots) = free_places.size();
    }
    // side: 64 -> 1 page of 64 KiB in the plan, 1024 -> 22
    uint32_t picture(uint32_t side) {
        Picture p;
        p.texture.mod = "Mod", p.texture.id = "p" + std::to_string(pictures.size()), p.texture.width = p.texture.height = side, p.texture.levels = p.texture.ranges = 1;
        p.pages = static_cast<uint32_t>((tp::texture_bytes(p.texture, 0) + tp::kDriverRoom) / kPage);
        pictures.push_back(p);
        return static_cast<uint32_t>(pictures.size() - 1);
    }
    uint32_t effect(std::vector<uint32_t> of_pictures, bool mine = true) {
        effects.push_back({std::move(of_pictures), {}, mine});
        table.resize(effects.size() * 0xc0);
        at<uintptr_t>(sys, kAt.table) = reinterpret_cast<uintptr_t>(table.data());
        return static_cast<uint32_t>(effects.size() - 1);
    }
    static std::array<uint8_t, 16> guid(uint32_t e) { return {static_cast<uint8_t>(e + 1), static_cast<uint8_t>((e + 1) >> 8), 7}; }

    void begin(uint64_t ahead, bool turns = true) {
        std::vector<tp::Effect> mine;
        std::vector<tp::Texture> textures;
        for (const Picture& p : pictures) textures.push_back(p.texture);
        for (uint32_t e = 0; e < effects.size(); ++e) {
            if (!effects[e].mine) continue;
            tp::Effect fx{"Mod", guid(e), {}};
            for (const uint32_t p : effects[e].pictures) fx.pictures.push_back(pictures[p].texture.id);
            mine.push_back(fx);
        }
        kiln.set(kAt, {[this](uintptr_t a, void* out, size_t n) { return ++reads, std::memcpy(out, reinterpret_cast<const void*>(a), n), true; },
                       [](uintptr_t a, const void* from, size_t n) { return std::memcpy(reinterpret_cast<void*>(a), from, n), true; },
                       [this](uintptr_t s, uint32_t e) {
                           check(s == reinterpret_cast<uintptr_t>(sys.data()) && of<uint16_t>(e, kAt.refs) == 0, "only an effect without a reference is thrown out");
                           if (evict_faults) return false;
                           thrown.push_back(e);
                           evict(e);
                           return true;
                       }});
        kiln.begin(reinterpret_cast<uintptr_t>(loader.data()), mine, textures, 0, ahead, turns);
    }

    // ---- the pictures ----
    // The game's own routine. While the bytes are on their way it answers "again", and "done" from when they are there.
    bool create(uint32_t place) {
        Record& r = live[place];
        if (r.pages.second) return !r.reading;
        const uint32_t want = pictures[static_cast<size_t>(r.picture)].pages;
        for (uint32_t from = 0, run = 0; from < used_pages.size(); ++from) {
            run = used_pages[from] ? 0 : run + 1;
            if (run < want) continue;
            r.pages = {from + 1 - want, want};
            for (uint32_t i = r.pages.first; i <= from; ++i) used_pages[i] = true;
            count();
            r.reading = true;
            ++made;
            return false;
        }
        ++refused;
        records[place * 64 + static_cast<size_t>(kAt.error)] = 0x27;
        return true;  // "done": given up
    }
    bool create_with_kiln(uint32_t place) {
        const uintptr_t l = reinterpret_cast<uintptr_t>(loader.data());
        tp::Turns::Attempt a;
        if (kiln.again(l, place, now, &a)) return false;
        return kiln.answer(l, place, now, a, create(place));
    }
    void ask(uint32_t place) {
        if (create_with_kiln(place)) live[place].waiting = false, live[place].there = live[place].pages.second != 0;
    }
    uint64_t take(uint32_t picture) {
        if (const auto it = place_of.find(picture); it != place_of.end()) return ++live[it->second].refs, it->second | 0x100000;
        if (free_places.empty()) return 0;
        const uint32_t place = free_places.back();
        free_places.pop_back();
        count();
        place_of[picture] = place;
        live[place] = {};
        live[place].picture = static_cast<int>(picture), live[place].refs = 1;
        records[place * 64 + static_cast<size_t>(kAt.error)] = 0;
        live[place].waiting = true;
        ask(place);
        return place | 0x100000;
    }
    void give(uint64_t handle) {
        const uint32_t place = handle & 0xfffff;
        Record& r = live[place];
        if (--r.refs) return;
        if (r.pages.second) ring.push_back({frame_now, r.pages});
        ring_ends();
        place_of.erase(static_cast<uint32_t>(r.picture));
        r = {};
        ++records[place * 64 + static_cast<size_t>(kAt.generation)];
        free_places.push_back(place);
        count();
    }
    void ring_ends() {
        at<uint64_t>(loader, kAt.pool + kAt.ring_tail) = 100;
        at<uint64_t>(loader, kAt.pool + kAt.ring_head) = 100 + ring.size();
    }

    // ---- the effects ----
    bool pending(uint32_t e) { return bits[e / 8] >> (e % 8) & 1; }
    void set_pending(uint32_t e, bool on) { on ? bits[e / 8] |= 1 << (e % 8) : bits[e / 8] &= ~(1 << (e % 8)); }
    bool shown(uint32_t e) { return !pending(e) && of<uint8_t>(e, kAt.state) == 3 && of<uint16_t>(e, kAt.refs); }
    void unlink(uint32_t e) {
        std::vector<uint32_t> list = idle();
        list.erase(std::find(list.begin(), list.end(), e));
        relink(list);
    }
    std::vector<uint32_t> idle() {
        std::vector<uint32_t> out;
        for (uint32_t n = at<uint32_t>(sys, kAt.idle_oldest); n; n = of<uint32_t>(n - 1, kAt.next)) out.push_back(n - 1);
        return out;
    }
    void relink(const std::vector<uint32_t>& list) {
        at<uint32_t>(sys, kAt.idle_oldest) = list.empty() ? 0 : list[0] + 1;
        at<uint32_t>(sys, kAt.idle_count) = static_cast<uint32_t>(list.size());
        for (size_t i = 0; i < list.size(); ++i) of<uint32_t>(list[i], kAt.next) = i + 1 < list.size() ? list[i + 1] + 1 : 0;
    }
    void activate(uint32_t e) {
        Fx& f = effects[e];
        of<uint8_t>(e, kAt.state) |= 1;
        f.handles.resize(f.pictures.size());
        of<uintptr_t>(e, kAt.pictures) = reinterpret_cast<uintptr_t>(f.handles.data());
        bool all = true;
        for (size_t i = 0; i < f.pictures.size(); ++i) {
            if (!f.handles[i]) f.handles[i] = take(f.pictures[i]);
            all = all && f.handles[i] && live[f.handles[i] & 0xfffff].there;
        }
        if (!all) return;
        of<uint8_t>(e, kAt.state) |= 2;
        set_pending(e, false);
        if (!of<uint16_t>(e, kAt.refs)) {
            std::vector<uint32_t> list = idle();
            list.push_back(e);
            relink(list);
        }
    }
    void play(uint32_t e) {
        if (++of<uint16_t>(e, kAt.refs) == 1 && of<uint8_t>(e, kAt.state) == 3) unlink(e);
        if (of<uint8_t>(e, kAt.state) == 3 || pending(e)) return;
        set_pending(e, true);
        activate(e);
    }
    void stop(uint32_t e) {
        if (--of<uint16_t>(e, kAt.refs) || pending(e)) return;
        std::vector<uint32_t> list = idle();
        list.push_back(e);
        relink(list);
    }
    void evict(uint32_t e) {
        const std::vector<uint32_t> list = idle();
        if (std::find(list.begin(), list.end(), e) != list.end()) unlink(e);
        for (const uint64_t h : effects[e].handles)
            if (h) give(h);
        effects[e].handles.clear();
        of<uintptr_t>(e, kAt.pictures) = 0;
        of<uint8_t>(e, kAt.state) = 0;
        set_pending(e, false);
    }
    void frame(bool arrives = true) {
        ++frame_now, now += 16;
        last = kiln.frame(reinterpret_cast<uintptr_t>(sys.data()), now, static_cast<uint32_t>(effects.size()), [this](const uint8_t g[16]) {
            const uint32_t e = (g[0] | g[1] << 8) - 1u;
            return e < effects.size() ? int64_t{e} : -1;
        });
        stuck_frames += last.stuck;
        while (!ring.empty() && ring.front().first + 2 <= frame_now) {
            for (uint32_t i = 0; i < ring.front().second.second; ++i) used_pages[ring.front().second.first + i] = false;
            ring.pop_front();
        }
        ring_ends();
        count();
        std::vector<uint32_t> arrived;
        for (uint32_t p = 0; p < live.size(); ++p) {
            if (live[p].reading && arrives) arrived.push_back(p);
            if (live[p].waiting) ask(p);
        }
        for (const uint32_t p : arrived) live[p].reading = false, ask(p);
        for (uint32_t e = 0; e < effects.size(); ++e)
            if (pending(e)) activate(e);
    }
    int frames_until_shown(uint32_t e, int most = 200) {
        for (int n = 1; n <= most; ++n) {
            frame();
            if (shown(e)) return n;
        }
        return -1;
    }
    void load(std::vector<uint32_t> which) {
        for (const uint32_t e : which) {
            play(e);
            check(frames_until_shown(e) > 0, "effect " + std::to_string(e) + " loads");
            stop(e);
        }
    }
};
uint64_t bytes(const Game& g, uint32_t picture) { return g.pictures[picture].pages * kPage; }

// three effects of one 1024x1024 picture each, in a pool that holds two
std::unique_ptr<Game> three(uint64_t ahead_pictures = 0, bool turns = true, uint32_t extra = 0) {
    auto g = std::make_unique<Game>(1);
    const uint32_t p[] = {g->picture(1024), g->picture(1024), g->picture(1024)};
    g->used_pages.assign(g->pictures[0].pages * 2 + extra, false);
    g->count();
    for (const uint32_t one : p) g->effect({one});
    g->begin(ahead_pictures * bytes(*g, 0), turns);
    return g;
}

void a_full_pool() {
    auto g = three(0, false);
    g->load({0, 1});
    check(!g->refused && g->thrown.empty() && g->idle() == std::vector<uint32_t>{0, 1}, "two fit: nobody is thrown out");
    g->play(2);
    const int n = g->frames_until_shown(2);
    check(n > 0 && n <= 5 && g->refused == 1, "the third finds no room, and is there " + std::to_string(n) + " frames later; its picture was made in vain once");
    check(g->thrown == std::vector<uint32_t>{0}, "the one that was idle longest made room");
    g->stop(2);
    g->play(0);
    check(g->frames_until_shown(0) > 0 && g->thrown == std::vector<uint32_t>({0, 1}), "it plays again: it comes back, and the next one goes");
}
void without_kiln() {
    auto g = three(0, false);
    g->kiln.begin(0, {}, {}, 0, 0, false);
    g->load({0, 1});
    g->play(2);
    check(g->frames_until_shown(2, 100) == -1 && g->refused == 1 && !g->kiln.active(), "without Kiln the game gives the third up for good");
}
void a_large_one() {
    Game g(1);
    std::vector<uint32_t> small;
    for (int i = 0; i < 6; ++i) small.push_back(g.picture(256));
    const uint32_t big = g.picture(1024);
    for (const uint32_t p : small) g.effect({p});
    const uint32_t e = g.effect({big});
    g.used_pages.assign(g.pictures[big].pages + g.pictures[small[0]].pages, false);
    g.count();
    g.begin(0, false);
    g.load({0, 1});
    for (uint32_t i = 2; i < 6; ++i)
        if (g.free_pages() >= g.pictures[small[0]].pages) g.load({i});
    const size_t there = g.idle().size();
    g.play(e);
    check(there > 1 && g.frames_until_shown(e) <= 6 && g.thrown.size() >= there - 1, "a large one: as many small ones as it takes leave in one frame");
}
void room_ahead() {
    auto g = three(1);
    g->load({0, 1});
    for (int i = 0; i < 4; ++i) g->frame();
    check(g->thrown == std::vector<uint32_t>{0} && g->free_pages() >= g->pictures[0].pages, "the room of the largest effect is kept free");
    g->play(2);
    const int n = g->frames_until_shown(2);
    check(n <= 2 && !g->refused, "so a first play finds room at once: there after " + std::to_string(n) + " frame(s), no picture made in vain");
}
void in_pieces() {
    // small, large, small, large ... : the small ones go, and what they leave is no room for a large one
    Game g(1);
    const uint32_t s = g.picture(256), l = g.picture(512), s2 = g.picture(256), l2 = g.picture(512), big = g.picture(512);
    for (const uint32_t p : {s, l, s2, l2, big}) g.effect({p});
    g.used_pages.assign(g.pictures[s].pages * 2 + g.pictures[l].pages * 2, false);
    g.count();
    g.begin(0, false);
    g.load({0, 2 - 1, 2, 3});
    g.play(1), g.stop(1), g.play(3), g.stop(3);  // the small ones are idle longest
    g.play(4);
    check(g.frames_until_shown(4) > 0 && g.thrown.size() >= 3, "free room in pieces: more goes until the picture fits");
}
void the_games_own() {
    auto g = std::make_unique<Game>(1);
    const uint32_t a = g->picture(1024), b = g->picture(1024), c = g->picture(1024);
    g->used_pages.assign(g->pictures[a].pages * 2, false);
    g->count();
    g->effect({a}, false), g->effect({b}), g->effect({c}, false);
    g->begin(0, false);
    g->load({0, 1});
    g->play(2);  // an effect of the game's needs room
    check(g->frames_until_shown(2) > 0 && g->thrown == std::vector<uint32_t>{1}, "the game's own effect stays though it is idle longest, and one that waits gets the mods' room");
}
void only_the_games() {
    auto g = std::make_unique<Game>(1);
    const uint32_t a = g->picture(1024), b = g->picture(1024);
    g->used_pages.assign(g->pictures[a].pages, false);
    g->count();
    g->effect({a}, false), g->effect({b});
    g->begin(0, false);
    g->load({0});
    g->play(1);
    check(g->frames_until_shown(1, 60) == -1 && g->thrown.empty() && !g->stuck_frames, "only effects of the game's are idle: nobody goes, and for a second nothing is said");
    for (int i = 0; i < 60; ++i) g->frame();
    check(g->stuck_frames > 0, "after 1.5 s it is");
}
void in_use() {
    auto g = three(0, false);
    g->play(0), g->frame(), g->frame();
    g->play(1), g->frame(), g->frame();
    g->play(2);
    for (int i = 0; i < 120; ++i) g->frame();
    check(g->thrown.empty() && g->refused == 1 && !g->shown(2) && g->stuck_frames > 0, "all in use: nobody goes, the picture is tried once, and it is said after 1.5 s");
    g->stop(0);
    check(g->frames_until_shown(2) > 0 && g->thrown == std::vector<uint32_t>{0}, "one ends: the one that waited is there after all");
    g->stuck_frames = 0;
    for (int i = 0; i < 120; ++i) g->frame();
    check(!g->stuck_frames, "and no more is said");
}
void shared() {
    Game g(1);
    const uint32_t both = g.picture(1024), other = g.picture(1024), a_new = g.picture(1024);
    g.effect({both}), g.effect({both}), g.effect({other}), g.effect({a_new});
    g.used_pages.assign(g.pictures[both].pages * 2, false);
    g.count();
    g.begin(0, false);
    g.load({0, 1, 2});
    g.play(3);
    check(g.frames_until_shown(3) <= 5 && g.thrown == std::vector<uint32_t>({0, 1}), "two idle effects share a picture: both go, in one frame");
}
void shared_with_one_in_use() {
    Game g(1);
    const uint32_t both = g.picture(1024), other = g.picture(1024), a_new = g.picture(1024);
    g.effect({both}), g.effect({both}), g.effect({other}), g.effect({a_new});
    g.used_pages.assign(g.pictures[both].pages * 2, false);
    g.count();
    g.begin(0, false);
    g.load({0, 2});
    g.play(1);
    g.frame();
    g.play(3);
    check(g.frames_until_shown(3) > 0 && g.thrown == std::vector<uint32_t>{2}, "an idle effect whose picture one in use shares gives nothing back: it stays");
}
void let_go() {
    auto g = three(0, false);
    g->play(0), g->frame(), g->frame();
    g->play(1);
    g->frame(false);
    g->stop(1);  // let go while its picture is read
    g->play(2);
    check(g->frames_until_shown(2) > 0 && g->thrown == std::vector<uint32_t>{1}, "one that was let go before it was there makes room too");
    g->stop(2);
    g->play(1);
    check(g->frames_until_shown(1) > 0, "and loads at its next play");
}
void let_go_after_a_refusal() {
    auto g = three(0, false);
    g->play(0), g->play(1);
    g->frame(), g->frame();
    g->play(2), g->frame(), g->stop(2);  // it found no room, and nobody plays it any more
    for (int i = 0; i < 20; ++i) g->frame();
    check(g->thrown == std::vector<uint32_t>{2} && !g->pending(2), "one that found no room and was let go is cleared away");
    for (int i = 0; i < 200; ++i) g->frame();
    check(!g->stuck_frames, "and nothing is said about it");
}
void slots() {
    Game g(1, 24);
    std::vector<uint32_t> all;
    for (int i = 0; i < 20; ++i) all.push_back(g.picture(64)), g.effect({all.back()});
    g.used_pages.assign(g.pictures[0].pages * 40, false);
    g.count();
    g.begin(1, true);
    for (uint32_t e = 0; e < 20; ++e) g.load({e});
    for (int i = 0; i < 4; ++i) g.frame();
    check(g.free_places.size() >= tp::kSlotsKept && g.free_places.size() <= tp::kSlotsKept + 1 && !g.refused, "while effects take turns, 16 texture slots stay free");
    check(g.thrown.size() >= 11 && g.thrown[0] == 0 && std::is_sorted(g.thrown.begin(), g.thrown.end()), "the ones idle longest go first");
}
void quiet() {
    auto g = three(1, true, 200);
    g->load({0});
    for (int i = 0; i < 4; ++i) g->frame();
    g->reads = 0;
    g->frame();
    check(g->reads <= 6, "with room enough a frame is " + std::to_string(g->reads) + " plain reads");
    check(g->kiln.room().known && g->kiln.room().free_bytes == g->free_pages() * kPage && g->kiln.room().free_slots == 63, "what is free is known");
    // too small to keep anything free, and nothing of the mods' idle: it does not look every frame
    auto full = three(1);
    full->play(0), full->play(1);
    for (int i = 0; i < 4; ++i) full->frame();
    full->reads = 0;
    for (int i = 0; i < 10; ++i) full->frame();
    check(full->reads <= 110, "nothing idle: it looks again after a while, not every frame (" + std::to_string(full->reads) + " reads in 10 frames)");
}
void others_come_and_go() {
    // two in use fill the pool but for some pages, which others take and give back in every frame
    auto g = three(0, false, 12);
    g->play(0), g->play(1);
    g->frame(), g->frame();
    g->play(2);
    for (int i = 0; i < 100; ++i) {
        for (uint32_t p = 0; p < 12; ++p) g->used_pages[g->used_pages.size() - 1 - p] = p < static_cast<uint32_t>(i % 3) * 4;
        g->count();
        g->frame();
    }
    check(g->refused > 1 && g->refused <= 16, "what is free changes in every frame: the picture is made in vain a few times in 100 frames, not each time (" + std::to_string(g->refused) + ")");
    g->stop(0);
    check(g->frames_until_shown(2) > 0, "and it is there once it has room");
}
void a_busy_place() {
    // the working room can't be kept: everything of the mods' is in use. The idle list changes in every frame, as effects of the game's end
    Game g(1);
    const uint32_t p = g.picture(1024);
    for (int i = 0; i < 200; ++i) g.effect({p});
    const uint32_t theirs = g.effect({}, false);
    g.used_pages.assign(g.pictures[p].pages, false);
    g.count();
    g.begin(bytes(g, p), true);
    g.play(0);
    g.frame(), g.frame();
    g.reads = 0;
    for (int i = 0; i < 30; ++i) i % 2 ? g.stop(theirs) : g.play(theirs), g.frame();
    check(g.reads <= 30 * 14 + 10 * 205, "nothing can go, and the idle list changes: all effects are looked at a few times in 30 frames (" + std::to_string(g.reads) + " reads)");
}
void another_loader() {
    auto g = three(0, false);
    tp::Turns::Attempt a;
    const uintptr_t other = 0x1000;  // never read
    check(!g->kiln.again(other, 3, 0, &a) && !a.ours && g->kiln.answer(other, 3, 0, a, true) && !g->kiln.answer(other, 3, 0, a, false),
          "another loader's pictures go straight through");
    g->load({0, 1});
    g->at<uintptr_t>(g->sys, kAt.loader) = other;
    g->play(2);
    for (int i = 0; i < 10; ++i) g->frame();
    check(g->thrown.empty(), "a system with another loader is not Kiln's");
}
void on_two_threads() {
    auto g = three(0, false);
    g->load({0, 1});
    tp::Turns::Attempt a;
    const uintptr_t l = reinterpret_cast<uintptr_t>(g->loader.data());
    std::thread([&] { g->kiln.again(l, 40, g->now, &a); }).join();  // inside the game's routine on another thread, and not back yet
    g->play(2);
    g->frame();
    check(g->last.overlap && g->thrown.empty(), "the game makes a picture on another thread meanwhile: nobody is thrown out, and it is said");
    g->kiln.answer(l, 40, g->now, a, false);
    for (int i = 0; i < 20; ++i) g->frame(), check(!g->last.overlap && !g->last.evicted, "said once, and it stays so");
}
void it_faults() {
    auto g = three(0, false);
    g->load({0, 1});
    g->evict_faults = true;
    g->play(2);
    g->frame();
    check(g->last.fault, "the game's routine faulted: said");
    g->evict_faults = false;
    for (int i = 0; i < 120; ++i) g->frame();
    check(g->thrown.empty() && !g->last.fault && g->stuck_frames > 0, "once, and Kiln throws nobody out any more");
}
void another_list() {
    auto g = three(0, false);
    g->load({0, 1});
    g->of<uint16_t>(0, kAt.refs) = 5;
    g->play(2);
    g->frame();
    check(g->last.fault && g->thrown.empty(), "an idle list that holds an effect in use is not the list that was read about: hands off");
}
void a_failed_read() {
    // The place of a picture keeps the error of a failed read, also when the next read went well: here the same number as "no room"
    auto g = three(0, false);
    const uintptr_t l = reinterpret_cast<uintptr_t>(g->loader.data());
    uint8_t& error = g->records[5 * 64 + static_cast<size_t>(kAt.error)];
    error = 0x27;
    tp::Turns::Attempt a;
    check(!g->kiln.again(l, 5, g->now, &a) && g->kiln.answer(l, 5, g->now, a, true) && error == 0x27 && !g->kiln.again(l, 5, g->now, &a), "an error from before the call is not \"no room\": the answer stays the game's");
    g->kiln.answer(l, 5, g->now, a, true);
}
void a_place_again() {
    auto g = three(0, false);
    g->play(0), g->play(1);
    g->frame(), g->frame();
    g->play(2);
    g->frame();
    const uint32_t place = g->place_of.at(2);
    check(g->refused == 1, "refused");
    g->stop(2);
    g->evict(2);  // the game itself lets it go: its place gets another picture, with as much free as before
    const uint32_t tiny = g->picture(8), e = g->effect({tiny});
    g->used_pages.resize(g->used_pages.size() + g->pictures[tiny].pages, true);
    g->play(e);
    check(g->place_of.at(tiny) == place && g->refused == 2, "another picture in the place of a refused one is tried at once");
}
void where_it_is() {
    auto g = three(0, false);
    const uintptr_t s = reinterpret_cast<uintptr_t>(g->sys.data());
    check(g->kiln.loaded(s, 0) == tp::Loaded::no, "not loaded");
    g->play(0);
    check(g->kiln.loaded(s, 0) == tp::Loaded::loading, "on its way");
    g->frame(), g->frame();
    check(g->kiln.loaded(s, 0) == tp::Loaded::yes, "there");
    check(g->kiln.loaded(0, 0) == tp::Loaded::unknown, "no system: not known");
}

}  // namespace

int main() {
    const std::pair<const char*, void (*)()> cases[] = {{"a full pool", a_full_pool}, {"without Kiln", without_kiln}, {"a large one", a_large_one},
        {"room ahead", room_ahead}, {"in pieces", in_pieces}, {"the game's own", the_games_own}, {"only the game's", only_the_games}, {"in use", in_use},
        {"shared", shared}, {"shared with one in use", shared_with_one_in_use}, {"let go", let_go}, {"let go after a refusal", let_go_after_a_refusal},
        {"slots", slots}, {"quiet", quiet}, {"others come and go", others_come_and_go}, {"a busy place", a_busy_place}, {"another loader", another_loader}, {"on two threads", on_two_threads}, {"it faults", it_faults},
        {"another list", another_list}, {"a failed read", a_failed_read}, {"a place again", a_place_again}, {"where it is", where_it_is}};
    for (const auto& [name, run] : cases) std::printf("-- %s\n", name), run();
    std::printf("texture-turns-test: %s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
}
