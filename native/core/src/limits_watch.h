// SPDX-License-Identifier: MIT
// gate: exempt kiln record (counts and log lines for tables Kiln does not enlarge; touches no game memory)
// How full a table of the game gets that Kiln only counts (LIMITS.md "Watch"). The owner reads the count where it already
// runs, at most once a second (EverySecond), and hands it to a Watch. The Watch keeps the highest count of this world for
// kiln/state/limits.json and writes at most two lines a world into kiln.log.
//
// A report rebuilds the whole limits file on the caller's thread, so a Watch reports rarely: the first count of a world,
// then a new peak at most twice a minute, at once when the table is full, and the last peak as the world ends.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "limits_internal.h"

namespace kiln::limits {

// The only work of a frame or tick between two counts. One thread asks.
class EverySecond {
    std::atomic<uint64_t> next_{0};

public:
    bool due(uint64_t now_ms) noexcept {
        if (now_ms < next_.load(std::memory_order_relaxed)) return false;
        next_.store(now_ms + 1000, std::memory_order_relaxed);
        return true;
    }
};

struct WatchHost {
    const KilnLimitsInternalApi* api = nullptr;  // null: log lines only
    KilnOwner owner = 0;
    void (*warn)(const char* line) = nullptr;  // null: only counted now, a line that is due comes with a later count
};

// kiln.internal.limits as a service sees it; null when this core has none.
inline const KilnLimitsInternalApi* watch_api(const KilnApi* api) noexcept {
    if (!api || api->size < offsetof(KilnApi, service) + sizeof(api->service) || !api->service) return nullptr;
    const auto* limits = static_cast<const KilnLimitsInternalApi*>(
        api->service(KilnStr{KILN_LIMITS_INTERNAL_SERVICE, sizeof(KILN_LIMITS_INTERNAL_SERVICE) - 1},
                     KILN_LIMITS_INTERNAL_VERSION));
    return limits && limits->header.size >= sizeof(KilnLimitsInternalApi) ? limits : nullptr;
}

struct WatchSample {
    uint64_t capacity = 0;
    uint64_t used = 0;
    uint64_t kiln_used = 0;  // Kiln's part of `used`
    uint64_t peak = 0;       // the game's own highest count, when it keeps one
    uint64_t lost = 0;       // what the table is known to have refused in this world
    uint64_t stock_capacity = 0;  // 0: same as capacity (set when the table can be larger than stock)
};

// "<what> is 96% full (42 of 44 MiB). <near_full>" and "<what> is full (44 of 44 MiB). <full>"; null: no such line.
struct WatchText {
    const char* what = nullptr;
    const char* unit = "";
    uint64_t scale = 1;
    const char* near_full = nullptr;
    const char* full = nullptr;
};

inline constexpr uint64_t kWatchReportMs = 30'000;
// Many creatures or players bring a table to 85% in a game without mods. At 95% it is really about to run out.
inline constexpr uint64_t kWatchNearPercent = 95;

class Watch {
public:
    Watch(const char* key, uint32_t scope_kind, uint32_t world_kind, uint32_t instance = 0, WatchText text = {}) noexcept
        : key_(key), scope_{scope_kind, world_kind, 0, instance}, text_(text) {}

    // One count of world `world` (its session since boot; a table that outlives the worlds passes 1). A new world ends the
    // last one; a late count of an older or ended world is dropped. Returns whether it reported: an owner of several
    // tables passes may_report = false for the rest of that pass, so one frame builds one report.
    bool note(const WatchHost& host, uint32_t world, const WatchSample& s, uint64_t now_ms, bool may_report = true) {
        std::lock_guard lock(mu_);
        if (!world || !s.capacity || world < scope_.generation || (world == scope_.generation && ended_)) return false;
        if (world != scope_.generation) {
            finish(host);
            scope_.generation = world;
            ended_ = ever_lost_ = full_ = said_near_ = said_full_ = reported_ = reported_full_ = false;
            peak_ = reported_peak_ = reported_lost_ = reported_capacity_ = 0;
        }
        last_ = s;
        peak_ = std::max({peak_, s.used, s.peak});
        ever_lost_ = ever_lost_ || s.lost;
        full_ = ever_lost_ || peak_ >= s.capacity;
        say(host);

        const bool news = !reported_ || peak_ != reported_peak_ || s.lost > reported_lost_ || s.capacity != reported_capacity_;
        const bool due = !reported_ || (full_ && !reported_full_) || now_ms - reported_ms_ >= kWatchReportMs;
        if (!may_report || !news || !due) return false;
        reported_ms_ = now_ms;
        report(host);
        return true;
    }

    // World `world` is stopping. The late stop of an older world changes nothing.
    void end(const WatchHost& host, uint32_t world) {
        std::lock_guard lock(mu_);
        if (world == scope_.generation) finish(host);
    }

private:
    void finish(const WatchHost& host) {
        if (!scope_.generation || ended_) return;
        ended_ = true;
        if (peak_ != reported_peak_ || last_.lost > reported_lost_ || last_.capacity != reported_capacity_) report(host);
        if (reported_ && host.api) (void)host.api->end(host.owner, KilnStr{key_, std::strlen(key_)}, &scope_);
    }

    void say(const WatchHost& host) {
        if (!host.warn) return;
        const uint64_t percent = peak_ * 100 / last_.capacity;
        const char* effect = nullptr;
        if (full_ && !said_full_) {
            said_full_ = said_near_ = true;
            effect = text_.full;
        } else if (!full_ && percent >= kWatchNearPercent && !said_near_) {
            said_near_ = true;
            effect = text_.near_full;
        }
        if (!effect) return;
        const auto peak = static_cast<unsigned long long>(peak_ / text_.scale);
        const auto capacity = static_cast<unsigned long long>(last_.capacity / text_.scale);
        char line[512];
        if (percent >= 100)
            std::snprintf(line, sizeof line, "%s is full (%llu of %llu%s). %s", text_.what, peak, capacity, text_.unit, effect);
        else if (full_)  // it refused something with places left over or between two counts
            std::snprintf(line, sizeof line, "%s ran out of room at %llu of %llu%s. %s", text_.what, peak, capacity, text_.unit,
                          effect);
        else
            std::snprintf(line, sizeof line, "%s is %llu%% full (%llu of %llu%s). %s", text_.what,
                          static_cast<unsigned long long>(percent), peak, capacity, text_.unit, effect);
        host.warn(line);
    }

    void report(const WatchHost& host) {
        if (!host.api) return;
        const bool refused = last_.lost > reported_lost_;
        KilnLimitObserve o{};
        o.size = sizeof o;
        // A peak says how full it got. It never claims how much room there is now.
        o.flags = KILN_LIMIT_OBSERVE_PEAK_ONLY | (refused ? KILN_LIMIT_OBSERVE_REFUSAL : KILN_LIMIT_OBSERVE_NONE);
        o.owner = host.owner;
        o.key = KilnStr{key_, std::strlen(key_)};
        o.scope = scope_;
        o.readiness = KILN_CAPACITY_NOT_READY;
        o.refusal_code = refused ? KILN_LIMIT_REFUSAL_EXCEEDS_MAX : KILN_LIMIT_REFUSAL_NONE;
        o.stock_capacity = last_.stock_capacity ? last_.stock_capacity : last_.capacity;
        o.effective_capacity = last_.capacity;
        o.kiln_used = std::min(last_.kiln_used, last_.used);
        o.game_used = last_.used - o.kiln_used;
        o.peak_used = peak_;
        o.requested_add = refused ? last_.lost - reported_lost_ : 0;
        if (refused) o.reason = KilnStr{"it had no room", 14};
        if (host.api->observe(&o, nullptr) != KILN_OK) return;
        reported_ = true;
        reported_full_ = full_;
        reported_peak_ = peak_;
        reported_lost_ = std::max(reported_lost_, last_.lost);
        reported_capacity_ = last_.capacity;
    }

    const char* const key_;
    std::mutex mu_;  // a world can stop on another thread than its ticks
    KilnLimitScope scope_;
    const WatchText text_;
    WatchSample last_{};
    uint64_t peak_ = 0, reported_peak_ = 0, reported_lost_ = 0, reported_capacity_ = 0, reported_ms_ = 0;
    bool ended_ = false, ever_lost_ = false, full_ = false, said_near_ = false, said_full_ = false, reported_ = false,
         reported_full_ = false;
};

}  // namespace kiln::limits
