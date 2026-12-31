// SPDX-License-Identifier: MIT
// entity_list.h against the search it stands for: the same entities in the same order at every question, and how many
// walks over the world that took. The change feed is the real one (entity_changes.h).
#include "../entity_list.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>

#include "../entity_changes.h"

namespace {

void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", what);
    std::exit(1);
}

struct World {
    std::map<uint32_t, bool> entities;  // id -> has the component; a walk goes by id, as find goes by slot
    kw::entity_changes::Log feed;
    bool answers = true;
    int walks = 0, looks = 0;

    World() { feed.start(); }

    int32_t read_changes(uint64_t* epoch, uint64_t* cursor, KilnWorldEntityChange* out, uint32_t capacity, uint32_t* n) {
        return feed.read(epoch, cursor, out, capacity, n);
    }
    bool find(std::vector<KilnEntity>* out) {
        ++walks;
        if (!answers) return false;
        *out = plain();
        return true;
    }
    bool has(KilnEntity e) {
        ++looks;
        const auto it = entities.find(e);
        return it != entities.end() && it->second;
    }

    std::vector<KilnEntity> plain() const {
        std::vector<KilnEntity> out;
        for (const auto& [e, has] : entities)
            if (has) out.push_back(e);
        return out;
    }
    void born(uint32_t e, bool has) {
        entities[e] = has;
        feed.record(e, KILN_WORLD_CHANGE_BORN);
    }
    void retired(uint32_t e) {
        feed.record(e, KILN_WORLD_CHANGE_RETIRED);
        entities.erase(e);
    }
    void added(uint32_t e) {
        feed.record(e, KILN_WORLD_CHANGE_COMPONENT_ADDED);
        entities[e] = true;
    }
};

constexpr uint64_t kNever = ~0ull;

void quiet_world_is_walked_once() {
    World w;
    for (uint32_t e = 1; e <= 500; ++e) w.born(e, e % 50 == 0);
    kw::EntityList list(640);
    for (uint64_t step = 32; step <= 640; step += 32) check(list.update(step, w) == w.plain(), "a quiet world");
    check(w.walks == 1, "twenty questions in a quiet world take one walk");
    check(list.update(672, w) == w.plain() && w.walks == 2, "one more walk after walk_every steps");

    // creatures come and go: nobody on the list, nobody who joins it
    for (uint64_t step = 704; step <= 1280; step += 32) {
        for (uint32_t k = 0; k < 40; ++k) w.born(static_cast<uint32_t>(step * 100 + k), false);
        for (uint32_t k = 0; k < 40; k += 2) w.retired(static_cast<uint32_t>(step * 100 + k));
        check(list.update(step, w) == w.plain(), "a busy world without a change to the list");
    }
    check(w.walks == 2, "entities without the component bring no walk");
}

void every_change_is_seen_at_the_next_question() {
    World w;
    for (uint32_t e = 1; e <= 50; ++e) w.born(e, e % 10 == 0);
    kw::EntityList list(kNever);
    uint64_t step = 0;
    const auto ask = [&](int walks, const char* what) {
        const int before = w.walks;
        check(list.update(step += 32, w) == w.plain(), what);
        check(w.walks - before == walks, what);
    };
    ask(1, "the first question walks");
    ask(0, "nothing changed");
    w.born(77, true);
    ask(1, "a new entity with the component");
    ask(0, "and it is on the list now");
    w.born(5000, false);
    ask(0, "a new entity whose parts are not there yet");
    w.entities[5000] = true;  // the feed does not name this
    ask(1, "its component came a step later");
    w.retired(20);
    ask(1, "an entity on the list is gone");
    w.entities[30] = false;  // nor this
    ask(1, "an entity on the list lost the component");
    w.added(31);
    ask(1, "Kiln added the component to a living entity");
    w.added(31);
    ask(0, "Kiln added it to one that has it");
    w.retired(40);
    w.born(40, true);
    ask(0, "an id that was given again at once, with the component");
    w.retired(40);
    w.born(40, false);
    ask(1, "an id that was given again without it");
    w.retired(77);
    w.born(78, true);
    ask(1, "one goes and one comes");
}

void no_answer_from_the_feed_means_a_walk() {
    World w;
    for (uint32_t e = 1; e <= 20; ++e) w.born(e, e % 5 == 0);
    kw::EntityList list(kNever);
    check(list.update(1, w) == w.plain() && list.update(2, w) == w.plain() && w.walks == 1, "before");
    for (uint32_t k = 0; k < kw::entity_changes::Log::kCap + 1; ++k) w.feed.record(9000 + k, KILN_WORLD_CHANGE_BORN);
    w.entities[7] = true;
    check(list.update(3, w) == w.plain() && w.walks == 2, "more changes than the feed holds");
    w.feed.invalidate();
    w.entities[8] = true;
    check(list.update(4, w) == w.plain() && w.walks == 3, "another world");
    check(list.update(5, w) == w.plain() && w.walks == 3, "and quiet again");
    w.feed.stop();
    for (int k = 1; k <= 5; ++k) {
        w.entities[100 + static_cast<uint32_t>(k)] = true;
        check(list.update(5 + static_cast<uint64_t>(k), w) == w.plain() && w.walks == 3 + k, "no feed: every question walks");
    }
    w.feed.start();
    check(list.update(11, w) == w.plain() && w.walks == 9, "the feed is back: once more");
    check(list.update(12, w) == w.plain() && w.walks == 9, "then no longer");

    w.answers = false;
    list.reset();
    check(list.update(13, w).empty() && list.update(14, w).empty() && w.walks == 11, "a world without an answer is asked again");
    w.answers = true;
    check(list.update(15, w) == w.plain() && w.walks == 12, "until it answers");
    check(list.update(3, w) == w.plain() && w.walks == 13, "steps that start again walk");
    list.reset();
    check(list.update(4, w) == w.plain() && w.walks == 14, "reset walks");
}

// The one thing the feed cannot name: it is found with the next planned walk.
void a_silent_add_waits_for_the_planned_walk() {
    World w;
    for (uint32_t e = 1; e <= 20; ++e) w.born(e, e % 5 == 0);
    kw::EntityList list(64);
    list.update(32, w);
    w.entities[3] = true;
    check(list.update(64, w).size() + 1 == w.plain().size(), "not named");
    check(list.update(96, w) == w.plain(), "found by the planned walk");
}

void a_long_random_game_stays_equal() {
    std::mt19937 random(20261231);
    World w;
    kw::EntityList list(kNever);
    uint32_t next = 1;
    std::vector<uint32_t> late;
    for (; next <= 3000; ++next) w.born(next, random() % 100 == 0);
    int questions = 0;
    for (uint64_t step = 1; step <= 40000; ++step) {
        for (const uint32_t e : late)
            if (w.entities.count(e)) w.entities[e] = true;
        late.clear();
        if (random() % 3 == 0) {
            const bool with = random() % 400 == 0;
            const bool at_once = random() % 2 == 0;
            w.born(next, with && at_once);
            if (with && !at_once) late.push_back(next);
            ++next;
        }
        if (random() % 3 == 0 && !w.entities.empty()) {
            auto it = w.entities.lower_bound(static_cast<uint32_t>(random() % next));
            if (it != w.entities.end()) {
                const uint32_t e = it->first;
                if (random() % 200 == 0) w.added(e);
                else if (random() % 200 == 0) it->second = false;
                else w.retired(e);
                if (random() % 50 == 0) w.born(e, random() % 100 == 0);
            }
        }
        if (step % 32 && random() % 500) continue;
        ++questions;
        check(list.update(step, w) == w.plain(), "a random game");
    }
    check(questions > 1200 && w.walks < questions / 3, "most questions of a random game take no walk");
    std::printf("random game: %d questions, %d walks\n", questions, w.walks);
}

}  // namespace

int main() {
    quiet_world_is_walked_once();
    every_change_is_seen_at_the_next_question();
    no_answer_from_the_feed_means_a_walk();
    a_silent_add_waits_for_the_planned_walk();
    a_long_random_game_stays_equal();
    std::puts("entity list: passed");
}
