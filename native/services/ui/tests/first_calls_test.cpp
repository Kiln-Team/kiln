// SPDX-License-Identifier: MIT
// first_calls.h on the host: one line before the first call, one after calls 1, 10, 100 and 1000, none later, also with
// calls from several threads at once.
#include "../first_calls.h"

#include <cstdio>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace {
unsigned checks = 0, failed = 0;
void check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        ++failed;
        std::fprintf(stderr, "FAILED: %s\n", what);
    }
}
}  // namespace

int main() {
    {
        kui::FirstCalls calls;
        check(calls.begin(), "the first call is said before it runs");
        check(!calls.begin(), "a second call beside it is not");
        std::vector<uint32_t> said;
        for (int i = 0; i < 5000; ++i) {
            calls.begin();
            if (const uint32_t n = calls.end()) said.push_back(n);
        }
        check(said == std::vector<uint32_t>{1, 10, 100, 1000}, "lines after calls 1, 10, 100 and 1000 only");
    }
    {
        kui::FirstCalls calls;
        std::mutex mu;
        std::multiset<uint32_t> said;
        unsigned firsts = 0;
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t)
            threads.emplace_back([&] {
                for (int i = 0; i < 2000; ++i) {
                    const bool first = calls.begin();
                    const uint32_t n = calls.end();
                    if (first || n) {
                        std::lock_guard<std::mutex> lk(mu);
                        firsts += first;
                        if (n) said.insert(n);
                    }
                }
            });
        for (auto& t : threads) t.join();
        check(firsts == 1, "one first call among four threads");
        check(said == std::multiset<uint32_t>{1, 10, 100, 1000}, "each line once among four threads");
    }
    std::printf("first_calls_test: %u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
}
