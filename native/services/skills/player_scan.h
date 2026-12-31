// SPDX-License-Identifier: MIT
// kiln.skills: which server-world entities the shadow table maps every step (shadow::pre_server). The set it wants is
// every entity with PlayerState: the joined players, and also a player-template entity (`1_Player`, a lab's or a mod's)
// that has no player record. kiln.world's find gets that set by walking the whole entity map; on a player's world
// kiln-skills' Pre took about 0.9 ms of every server step (3.1 s a minute), most of it that walk (perf capture of
// 2026-11-17). So the walk is kept, but rare:
//   - the players' records (kiln.players raw_slot, read now on the tick thread) are added every step, so a player who
//     joins is mapped at the same step as before;
//   - the last walk's entities are kept, and each is checked again every step (a destroyed one drops out);
//   - since 0.2.0-dev.33.46 every entity made since, and every one Kiln gave a component, is named by kiln.world's feed
//     (kiln.internal.world.changes) and looked at in two steps (its parts can come a step after itself). The walk runs
//     again only when the feed lost its place, and every kFedPeriod steps. On players' games the count below had
//     moved so often that the world was walked every 12 to 30 steps, 1.4 to 2 ms each time;
//   - without the feed the walk runs again when the world's entity count moved, at most every kMinGap steps, and every
//     kPeriod steps whatever happens (an entity created and another destroyed in one step, a PlayerState added later).
// Every entity used is checked to have PlayerState now, so the set is never more than the walk would give. What it can
// lack is a PlayerState entity with no player record: one the feed did not name (kFedPeriod steps at most), or, without
// the feed, one created since the last walk (kMinGap steps after the entity count moved, kPeriod at worst). Without the
// records (kiln.players missing, or reading the game log only) the walk runs every step, as before. Pure: host-tested by tests/test_player_scan.cpp (tests/run.sh).
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

#include "../world/kiln_world_changes_internal.h"
#include "kiln_api.h"

namespace kiln::skills::shadow {

class PlayerScan {
public:
    static constexpr uint32_t kMax = 64;       // entities a step maps (find's buffer, as before)
    static constexpr uint32_t kMinGap = 8;     // steps between two walks while the entity count keeps moving
    static constexpr uint32_t kPeriod = 128;   // steps after which a walk runs anyway
    static constexpr uint32_t kFedPeriod = 640;  // the same while the feed names what is new

    // Ops (the world, or a test's fake):
    //   KilnResult find(KilnEntity* out, uint32_t cap, uint32_t* n): kiln.world find(PlayerState)
    //   uint32_t entity_count(): the server world's entity count (0 when unknown)
    //   bool records(std::vector<KilnEntity>* out): the player records' entities now (0s skipped by the caller);
    //       false when the records cannot be read (then every step walks)
    //   bool has_player_state(KilnEntity e)
    //   int32_t read_changes(uint64_t* epoch, uint64_t* cursor, KilnWorldEntityChange* out, uint32_t cap, uint32_t* n):
    //       the feed; KILN_WORLD_CHANGES_INACTIVE on a build without it
    // Returns the entities to map this step: sorted, unique, at most kMax.
    template <class Ops>
    const std::vector<KilnEntity>& step(Ops& ops) {
        rec_.clear();
        const bool records = ops.records(&rec_);
        const uint32_t count = ops.entity_count();
        if (since_ < kFedPeriod) ++since_;
        fresh_.clear();
        const bool lost = fed_ && !take_new(ops);
        const bool walk = !records || !walked_ || lost || since_ >= (fed_ ? kFedPeriod : kPeriod) ||
                          (!fed_ && count != count_at_walk_ && since_ >= kMinGap);
        out_.clear();
        if (walk) {
            epoch_ = cursor_ = 0;  // the feed's head first: what comes after it is read next step
            uint32_t n = 0;
            fed_ = ops.read_changes(&epoch_, &cursor_, nullptr, 0, &n) == KILN_WORLD_CHANGES_RESYNC;
            KilnEntity found[kMax];
            n = 0;
            const KilnResult rc = ops.find(found, kMax, &n);
            if (rc != KILN_OK) n = std::min<uint32_t>(n, kMax);
            cache_.assign(found, found + std::min<uint32_t>(n, kMax));
            count_at_walk_ = count;
            since_ = 0;
            walked_ = rc == KILN_OK || rc == KILN_ERR_BUFFER_TOO_SMALL;  // a walk that could not run is tried next step
            ++walks_;
            out_ = cache_;  // found with PlayerState just now
        } else {
            for (KilnEntity e : cache_)
                if (ops.has_player_state(e)) out_.push_back(e);
        }
        look_.swap(fresh_);
        if (records)
            for (KilnEntity e : rec_)
                if (e && std::find(out_.begin(), out_.end(), e) == out_.end() && ops.has_player_state(e)) out_.push_back(e);
        std::sort(out_.begin(), out_.end());
        out_.erase(std::unique(out_.begin(), out_.end()), out_.end());
        if (out_.size() > kMax) out_.resize(kMax);
        ++steps_;
        record_steps_ += records;
        return out_;
    }

    // A world stopped: the next step walks, and the counts start again.
    void reset() {
        cache_.clear();
        look_.clear();
        fed_ = false;
        walked_ = false;
        since_ = 0;
        walks_ = steps_ = record_steps_ = 0;
    }

    uint64_t walks() const { return walks_; }
    uint64_t steps() const { return steps_; }
    uint64_t record_steps() const { return record_steps_; }  // steps that had the players' records
    // The players' records' entities of the last step (any state; empty when they could not be read).
    const std::vector<KilnEntity>& recorded() const { return rec_; }

private:
    // The entities the feed named since the last step, and the last step's once more: those with PlayerState are kept
    // like the walk's. False: the feed cannot say, or there are more than a walk would give.
    template <class Ops>
    bool take_new(Ops& ops) {
        KilnWorldEntityChange changes[128];
        for (uint32_t n = 128; n == 128;) {
            if (ops.read_changes(&epoch_, &cursor_, changes, 128, &n) != KILN_WORLD_CHANGES_OK) return false;
            for (uint32_t i = 0; i < n; ++i)
                if (changes[i].kind != KILN_WORLD_CHANGE_RETIRED) fresh_.push_back(changes[i].entity);
        }
        for (const auto* named : {&look_, &fresh_})
            for (KilnEntity e : *named) {
                if (std::find(cache_.begin(), cache_.end(), e) != cache_.end() || !ops.has_player_state(e)) continue;
                if (cache_.size() >= kMax) return false;
                cache_.push_back(e);
            }
        return true;
    }

    std::vector<KilnEntity> cache_, rec_, out_;
    std::vector<KilnEntity> look_, fresh_;  // named by the feed: in the last step, in this one
    uint64_t epoch_ = 0, cursor_ = 0;       // the feed's place
    bool fed_ = false;                      // the feed names what is new since the last walk
    uint32_t count_at_walk_ = 0, since_ = 0;
    bool walked_ = false;
    uint64_t walks_ = 0, steps_ = 0, record_steps_ = 0;
};

}  // namespace kiln::skills::shadow
