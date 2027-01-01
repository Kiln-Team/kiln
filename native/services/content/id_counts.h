// SPDX-License-Identifier: MIT
// gate: exempt kiln record (counts of two of the game's tables for kiln.internal.limits; touches no game memory)
// How many items and recipes a world's lists hold, how many of them are mods', and how many fit (LIMITS.md rows 192 and 193):
// what `kiln limits`, the support report and Kiln.Limits.GetRoom("content.items" / "content.recipes") show.
//
// A report rebuilds the whole limits file on the caller's thread, so a count goes out only when it changed, and the caller
// asks at most once a second while a world fills (newcontent.cpp note_id_counts). Each world kind has its own Counter, used
// on that world's thread alone.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "../../core/src/limits_watch.h"

namespace kc::idcounts {

struct Count {
    uint32_t used = 0;   // entries in the list, the game's and the mods'
    uint32_t mods = 0;   // those Kiln put in
    uint64_t stock = 0;  // how many fit in the list the game made
    uint64_t room = 0;   // how many fit now
    bool operator==(const Count&) const = default;
};

class Counter {
public:
    Counter(const char* key, uint32_t world_kind) : key_(key), kind_(world_kind) {}

    bool changed(uint32_t session, const Count& c) const { return session != session_ || !(c == last_); }

    // `by_mod`: a mod's id and how many of `c.mods` are its own. false: nothing went out (the same count, or no service).
    bool note(const KilnLimitsInternalApi* api, KilnOwner owner, uint32_t session, const Count& c,
              const std::vector<std::pair<std::string, uint64_t>>& by_mod) {
        if (!session || !changed(session, c)) return false;
        end(api, owner, session);  // a world that never said it stops
        session_ = session, last_ = c;
        if (!api || !api->observe) return false;
        std::vector<KilnLimitContribution> who(by_mod.size());
        for (size_t i = 0; i < by_mod.size(); ++i) {
            who[i].contributor = str(by_mod[i].first);
            who[i].quantity = by_mod[i].second;
        }
        KilnLimitObserve o{};
        o.size = sizeof o;
        o.owner = owner;
        o.key = key();
        o.scope = scope();
        o.readiness = KILN_CAPACITY_VALID;
        o.flags = c.room > c.stock ? uint32_t{KILN_LIMIT_OBSERVE_EXPANDED} : uint32_t{KILN_LIMIT_OBSERVE_NONE};
        o.stock_capacity = c.stock;
        o.effective_capacity = c.room;
        o.kiln_used = c.mods < c.used ? c.mods : c.used;
        o.game_used = c.used - o.kiln_used;
        o.contributions = who.empty() ? nullptr : who.data();
        o.contribution_count = who.size();
        o.phase = KilnStr{"world", 5};
        return api->observe(&o, nullptr) == KILN_OK;
    }

    // `n` entries had no room and the list could not grow: after note(), which says what the list holds.
    void refused(const KilnLimitsInternalApi* api, KilnOwner owner, uint64_t n, const std::string& why) const {
        if (!session_ || !api || !api->observe) return;
        KilnLimitObserve o{};
        o.size = sizeof o;
        o.owner = owner;
        o.key = key();
        o.scope = scope();
        o.flags = KILN_LIMIT_OBSERVE_REFUSAL | KILN_LIMIT_OBSERVE_KEEP_COUNTS;
        o.readiness = KILN_CAPACITY_VALID;
        o.refusal_code = KILN_LIMIT_REFUSAL_NOT_EXTENDABLE;
        o.requested_add = n;
        o.reason = str(why);
        (void)api->observe(&o, nullptr);
    }

    // The world is over: its last count stays readable, marked as ended.
    void end(const KilnLimitsInternalApi* api, KilnOwner owner, uint32_t next_session = 0) {
        if (!session_ || session_ == next_session) return;
        const KilnLimitScope s = scope();
        session_ = 0;
        if (api && api->end) (void)api->end(owner, key(), &s);
    }

private:
    static KilnStr str(const std::string& s) { return {s.data(), s.size()}; }
    KilnStr key() const { return {key_, std::char_traits<char>::length(key_)}; }
    KilnLimitScope scope() const { return {KILN_LIMIT_SCOPE_WORLD, kind_, session_, 0}; }

    const char* key_;
    uint32_t kind_;
    uint32_t session_ = 0;  // the world last_ is of; 0: none
    Count last_;
};

}  // namespace kc::idcounts
