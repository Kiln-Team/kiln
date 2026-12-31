// SPDX-License-Identifier: MIT
// The entities that have one component, for a service that needs them again every so often.
//
// kiln.world's find walks the whole entity map (some 22,000 entities), which is one to three milliseconds in one step.
// A list that is asked for twice a second hardly ever changes between two questions, so update() walks only when the
// answer can be another one and hands out the last one otherwise:
//   - an entity on the list lost the component or is gone;
//   - an entity that was made since, or got a component through Kiln (kiln.internal.world.changes names both), has it
//     and is not on the list. It is looked at in two updates in a row: its parts can come a step after itself;
//   - the feed cannot say (another world, more changes than it holds, a game build without it): then every update walks,
//     as if there were no list;
//   - `walk_every` steps went by. The game can give a living entity a component without the feed knowing; no component
//     Kiln lists this way is known to come like that.
// A walk's answer is find's own, so the entities and their order are what find would have said.
//
// Tick thread, like find.
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

#include "kiln_world_changes_internal.h"
#include "services/kiln_world.h"

namespace kw {

// The ports of EntityList over kiln.world. Without `changes` (not on this build) every update walks.
struct WorldPorts {
    const KilnWorldApi* world;
    const KilnWorldChangesInternalApi* changes;
    uint32_t hash;

    int32_t read_changes(uint64_t* epoch, uint64_t* cursor, KilnWorldEntityChange* out, uint32_t capacity, uint32_t* n) const {
        return changes ? changes->read(epoch, cursor, out, capacity, n) : KILN_WORLD_CHANGES_INACTIVE;
    }
    bool find(std::vector<KilnEntity>* out) const {
        uint32_t n = 0;
        out->resize(256);
        KilnResult rc = world->find(hash, out->data(), 256, &n);
        if (rc == KILN_ERR_BUFFER_TOO_SMALL) {
            out->resize(n + 64);
            rc = world->find(hash, out->data(), static_cast<uint32_t>(out->size()), &n);
        }
        out->resize(rc == KILN_OK ? std::min<size_t>(n, out->size()) : 0);
        return rc == KILN_OK;
    }
    bool has(KilnEntity entity) const {
        uint32_t size = 0;
        return world->component(entity, hash, &size) != nullptr;
    }
};

class EntityList {
public:
    explicit EntityList(uint64_t walk_every) : walk_every_(walk_every) {}

    // The world closed: the next update walks.
    void reset() {
        synced_ = false;
        list_.clear();
        sorted_.clear();
        look_.clear();
        fresh_.clear();
    }

    // Ports:
    //   int32_t read_changes(uint64_t* epoch, uint64_t* cursor, KilnWorldEntityChange* out, uint32_t capacity, uint32_t* n);
    //   bool find(std::vector<KilnEntity>* out);  // every entity with the component; false: not an answer to keep
    //   bool has(KilnEntity entity);
    template <class Ports>
    const std::vector<KilnEntity>& update(uint64_t step, Ports& ports) {
        fresh_.clear();
        const bool known = synced_ && take_changes(ports);
        if (!known || step < walked_ || step - walked_ >= walk_every_ || differs(ports)) walk(step, ports);
        look_.swap(fresh_);
        return list_;
    }

private:
    template <class Ports>
    bool take_changes(Ports& ports) {
        KilnWorldEntityChange changes[256];
        for (;;) {
            uint32_t n = 0;
            if (ports.read_changes(&epoch_, &cursor_, changes, 256, &n) != KILN_WORLD_CHANGES_OK) return false;
            for (uint32_t i = 0; i < n; ++i)
                if (changes[i].kind != KILN_WORLD_CHANGE_RETIRED) fresh_.push_back(changes[i].entity);
            if (n < 256) return true;
        }
    }

    template <class Ports>
    bool differs(Ports& ports) const {
        const auto joined = [&](KilnEntity e) {
            return !std::binary_search(sorted_.begin(), sorted_.end(), e) && ports.has(e);
        };
        return !std::all_of(list_.begin(), list_.end(), [&](KilnEntity e) { return ports.has(e); }) ||
               std::any_of(look_.begin(), look_.end(), joined) || std::any_of(fresh_.begin(), fresh_.end(), joined);
    }

    template <class Ports>
    void walk(uint64_t step, Ports& ports) {
        // The feed's head first: what changes after it is read next time.
        epoch_ = cursor_ = 0;
        uint32_t none = 0;
        const bool fed = ports.read_changes(&epoch_, &cursor_, nullptr, 0, &none) == KILN_WORLD_CHANGES_RESYNC;
        list_.clear();
        synced_ = ports.find(&list_) && fed;
        walked_ = step;
        sorted_ = list_;
        std::sort(sorted_.begin(), sorted_.end());
    }

    uint64_t walk_every_;
    bool synced_ = false;
    uint64_t walked_ = 0;
    uint64_t epoch_ = 0, cursor_ = 0;
    std::vector<KilnEntity> list_, sorted_;
    std::vector<KilnEntity> look_, fresh_;  // to look at once more; named since the last update
};

}  // namespace kw
