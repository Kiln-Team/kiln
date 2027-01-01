// SPDX-License-Identifier: MIT
// kiln.saves' watch for a world save that began and is never finished (save_watch.h).
#include "../save_watch.h"
#include <cstdio>
#include <string_view>

using namespace std::chrono_literals;
using Watch = ksaves::SaveWatch;

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* what) { std::printf("%s %s\n", ok ? "PASS" : "FAIL", what); failures += !ok; };
    Watch::clock::time_point now{1h};
    // The server steps for `time`, `each` apart: how often the watch spoke.
    const auto steps = [&](Watch& w, std::chrono::milliseconds time, std::chrono::milliseconds each = 50ms) {
        int said = 0;
        for (auto end = now + time; now < end;) now += each, said += w.step(now);
        return said;
    };
    constexpr int64_t kFirst = 1'798'803'832'000;  // 2027-01-01 11:43:52 UTC

    {
        Watch w;
        check(!steps(w, 10min), "no save runs: nothing to say, however long");
        for (uint64_t save = 1; save <= 40; ++save) {
            w.began(save, kFirst, now);
            if (steps(w, 800ms)) failures++;
            w.ended(save, kFirst + 800);
            if (steps(w, 29'200ms)) failures++;
        }
        check(!failures && w.finished() == kFirst + 800, "an autosave every 30 s for 20 minutes, each one finished: nothing is said");
    }
    {
        Watch w;
        w.began(3, kFirst, now);
        check(!steps(w, ksaves::kSaveLimit - 50ms), "slow but alive: a save just under the limit is not said");
        w.ended(3, kFirst + 179'950);
        check(!steps(w, 10min), "... and it is over once it is finished");
        w.began(5, kFirst + 200'000, now);
        check(!steps(w, ksaves::kSaveLimit - 50ms), "... and the next save has the whole time again");
    }
    {
        Watch w;
        w.began(2, kFirst - 30'000, now);
        w.ended(2, kFirst - 29'000);
        w.began(3, kFirst, now);
        check(!steps(w, ksaves::kSaveLimit - 50ms) && steps(w, 100ms) == 1, "never done: said when the limit is reached");
        check(w.since() == kFirst && w.finished() == kFirst - 29'000, "... with when it began and the last finished save");
        check(!steps(w, 60min), "... once, not each step");
        w.again(3, now);  // the game gives the same save another try
        check(w.since() == kFirst && !steps(w, 60min), "... nor again for another try of the same save");
        w.ended(3, kFirst + 9'000'000);
        check(w.save() == 0 && w.finished() == kFirst + 9'000'000, "done late: it is over, and counts as finished");
        w.began(8, kFirst + 9'100'000, now);
        check(steps(w, 4min) == 1 && w.since() == kFirst + 9'100'000, "a later save that is never finished is said anew");
    }
    {
        Watch w;
        w.began(3, kFirst, now);
        check(!steps(w, 170s), "a save that fails after 170 s ...");
        w.again(3, now);
        check(!steps(w, 170s), "... and is tried again has the whole time again");
        check(steps(w, 20s) == 1 && w.since() == kFirst, "... but not for ever, and its time is the request's");
    }
    {
        Watch w;
        w.again(3, now);
        check(w.save() == 0 && !steps(w, 60min), "a failed try of a save that is not watched starts no watch");
        w.began(4, kFirst, now);
        w.ended(4, 0);  // the game's own state said so
        w.again(4, now);
        check(w.save() == 0 && !steps(w, 60min), "... nor does one that comes after the save was over");
        w.began(5, kFirst, now);
        w.closed();
        w.again(5, now);
        check(w.save() == 0 && !steps(w, 60min), "... nor one after the world closed");
        w.began(6, kFirst, now);
        check(!steps(w, 170s), "a save runs for 170 s ...");
        w.again(5, now);
        check(w.save() == 6 && w.since() == kFirst && steps(w, 20s) == 1, "... and another save's failed try leaves its time and its clock alone");
    }
    {
        Watch w;
        w.began(3, kFirst, now);
        now += 9h;  // the PC slept, or the process stood still
        check(!w.step(now), "time without a step is no alarm: a PC that slept in the middle of a save goes on");
        check(!steps(w, 170s) && steps(w, 20s) == 1, "... and the save is still waited for afterwards");
        Watch slow;
        slow.began(4, kFirst, now);
        check(!steps(slow, 170s, 2s), "a server that takes 2 s a step gives a save no less than its time");
        now -= 1min;
        check(!slow.step(now), "a clock that goes back changes nothing");
    }
    {
        Watch w;  // a game client hosts one world after another
        w.began(3, kFirst, now);
        w.ended(3, kFirst + 100);
        w.began(7, kFirst + 30'000, now);
        check(!steps(w, 170s), "a world closes in the middle of a save ...");
        w.closed();
        check(!steps(w, 10min) && w.finished() == 0, "... nothing of it is waited for, and its saves are not the next world's");
        w.ended(7, kFirst + 31'000);
        check(w.finished() == 0, "... nor is a save of the old world that ends late");
        w.began(9, kFirst + 999'000, now);
        w.ended(7, kFirst + 31'000);
        check(w.save() == 9 && steps(w, 4min) == 1, "the next world's save is watched on its own");
    }
    {
        Watch w;  // the shutdown: the game waits 10 s for its last save, then the world closes
        w.began(3, kFirst, now);
        check(!steps(w, 10s), "the game's 10 s for its last save raise no alarm");
        w.closed();
        check(!steps(w, 10min), "... and nothing is said after the world closed");
    }
    {
        check(ksaves::utc_text(kFirst) == "2027-01-01 11:43:52 UTC" && ksaves::utc_text(951'782'399'999) == "2000-02-28 23:59:59 UTC",
              "a time in UTC");
        const auto server = ksaves::unfinished_text(kFirst, kFirst - 30'000, kFirst + 180'500, false);
        check(server == "saves: world saving stopped: the save that began at 2027-01-01 11:43:52 UTC was never finished (180 s by now), and "
                        "the game starts no other while it runs. This world is NOT being saved any more: everything done since the last "
                        "finished save, at 2027-01-01 11:43:22 UTC, will be lost. Please restart the server.",
              "kiln.log's line on a server");
        const auto host = ksaves::unfinished_text(kFirst, 0, kFirst - 5, true);
        check(host.find("(0 s by now)") != host.npos && host.find("since it was loaded will be lost. Please restart the game.") != host.npos,
              "... and for a world that has no finished save yet, in a game that hosts it");
    }
    std::printf("%s\n", failures ? "save watch: FAILED" : "save watch: all passed");
    return failures != 0;
}
