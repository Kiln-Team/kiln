// SPDX-License-Identifier: MIT
// A world save that began and is never finished: the game's save thread never comes back (a fault of its own there, a
// disk that answers no more) while the server steps on, so the game accepts no later save either. Nothing else says so:
// players would go on for hours and lose all of it. Portable: native/services/saves/tests/save_watch_test.cpp.
#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>

namespace ksaves {

// KilnSaveEvent.result of the stop that SaveWatch finds, beside kiln_saves.h's KILN_SAVE_STOP_* (1 and 2). The only stop
// that can end again: the save may be finished after all.
inline constexpr uint32_t kStopUnfinished = 3;

// How long a save may take before it counts as never finished. Measured from the request to the finished file: half of
// 1,306 saves under 0.1 s, all but two under 0.9 s, the slowest 5.5 s (a player's slow hard disk, 3 s of it the wait for
// Kiln.Saves' writer, which ends after 6 s). The largest world the game can save is 64 MiB and is written twice (the file
// and its backup copy): 128 MiB, for which 3 minutes are enough at 0.75 MB/s.
inline constexpr std::chrono::milliseconds kSaveLimit{180'000};
// What one step adds at most: only time in which the server stepped counts, so a PC that slept or a process that stood
// still in the middle of a save raises no alarm when it goes on.
inline constexpr std::chrono::milliseconds kStepMost{1'000};

// The service's mutex guards it. One save at a time: the game accepts none while one runs.
class SaveWatch {
public:
    using clock = std::chrono::steady_clock;

    // The game accepted a save (`unix_ms`: when).
    void began(uint64_t save, int64_t unix_ms, clock::time_point now) {
        save_ = save;
        since_ = unix_ms;
        spent_ = clock::duration::zero();
        last_ = now;
        said_ = false;
    }
    // A try of that save failed and the game gives it another: its time from now on. Nothing for a save that isn't watched.
    void again(uint64_t save, clock::time_point now) {
        if (!save || save != save_) return;
        spent_ = clock::duration::zero();
        last_ = now;
    }
    // The save is over: its file is finished (`unix_ms`), or the game gave it up before it wrote one (0).
    void ended(uint64_t save, int64_t unix_ms) {
        if (!save || save != save_) return;
        save_ = 0;
        if (unix_ms) finished_ = unix_ms;
    }
    // The world closed: nothing of it is waited for, and the next one has saves of its own.
    void closed() { *this = {}; }

    // Each server step: true once for a save that has taken kSaveLimit.
    bool step(clock::time_point now) {
        if (!save_) return false;
        spent_ += std::clamp<clock::duration>(now - last_, clock::duration::zero(), kStepMost);
        last_ = now;
        if (said_ || spent_ < kSaveLimit) return false;
        return said_ = true;
    }

    uint64_t save() const { return save_; }
    int64_t since() const { return since_; }        // unix ms: when the save that runs was asked for
    int64_t finished() const { return finished_; }  // unix ms: this world's last finished save; 0: none yet

private:
    uint64_t save_ = 0;  // kiln.saves' number of the save that runs; 0: none
    int64_t since_ = 0, finished_ = 0;
    clock::duration spent_{};
    clock::time_point last_{};
    bool said_ = false;
};

inline std::string utc_text(int64_t unix_ms) {
    using namespace std::chrono;
    const sys_time<milliseconds> at{milliseconds{unix_ms}};
    const auto day = floor<days>(at);
    const year_month_day d{day};
    const hh_mm_ss t{floor<seconds>(at - day)};
    char b[40];
    std::snprintf(b, sizeof b, "%04d-%02u-%02u %02d:%02d:%02d UTC", static_cast<int>(d.year()), static_cast<unsigned>(d.month()),
                  static_cast<unsigned>(d.day()), static_cast<int>(t.hours().count()), static_cast<int>(t.minutes().count()),
                  static_cast<int>(t.seconds().count()));
    return b;
}

// kiln.log's line for such a save. Times in unix ms; `finished` 0: no save was finished since this world was loaded.
inline std::string unfinished_text(int64_t since, int64_t finished, int64_t now, bool client) {
    return "saves: world saving stopped: the save that began at " + utc_text(since) + " was never finished (" +
           std::to_string(std::max<int64_t>(0, now - since) / 1000) + " s by now), and the game starts no other while it runs. " +
           "This world is NOT being saved any more: everything done since " +
           (finished ? "the last finished save, at " + utc_text(finished) + "," : std::string("it was loaded")) +
           " will be lost. Please restart the " + (client ? "game." : "server.");
}

}  // namespace ksaves
