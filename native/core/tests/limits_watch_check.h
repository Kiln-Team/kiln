// SPDX-License-Identifier: MIT
// Shared by the host tests of the tables Kiln only counts (limits_watch.h): the real LimitsEngine behind a WatchHost, and
// memory whose reads fail outside what a test laid out, as a guarded read of the game's does.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "limits_watch.h"
#include "services/limits_engine.h"

inline int g_checks = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

namespace watchtest {

inline constexpr KilnOwner kOwner = 7;

struct Host {
    static inline Host* now = nullptr;
    std::string file;                // limits.json as last written
    int files = 0;                   // how often it was built
    int refused = 0;                 // observations or ends the engine did not take
    std::vector<std::string> lines;  // kiln.log
    kiln::limits::LimitsEngine engine{[](KilnOwner) { return true; },
                                      [this](std::string j) { file = std::move(j), ++files; },
                                      [] { return std::string("2026-01-01T00:00:00Z"); }};
    KilnLimitsInternalApi api{};

    explicit Host(uint32_t side = KILN_SIDE_CLIENT) {
        now = this;
        engine.set_runtime("0.2.0-test", 1, side, "0000", true, true);
        engine.enable_reporting();
        files = 0;
        api.header = {sizeof api, KILN_LIMITS_INTERNAL_VERSION};
        api.observe = [](const KilnLimitObserve* o, uint64_t* revision) { return now->took(now->engine.observe(o, revision)); };
        api.end = [](KilnOwner owner, KilnStr key, const KilnLimitScope* scope) { return now->took(now->engine.end(owner, key, scope)); };
    }
    KilnResult took(KilnResult r) {
        if (r != KILN_OK) ++refused;
        return r;
    }
    operator kiln::limits::WatchHost() { return {&api, kOwner, [](const char* line) { now->lines.emplace_back(line); }}; }
    bool has(const std::string& text) const { return file.find(text) != std::string::npos; }
};

struct Memory {
    std::map<uintptr_t, std::vector<uint8_t>> blocks;
    void block(uintptr_t at, size_t bytes) { blocks[at].assign(bytes, 0); }
    uint8_t* find(uintptr_t at, size_t n) {
        auto it = blocks.upper_bound(at);
        if (it == blocks.begin()) return nullptr;
        --it;
        return at - it->first + n <= it->second.size() ? it->second.data() + (at - it->first) : nullptr;
    }
    template <typename T>
    void put(uintptr_t at, T value) {
        uint8_t* p = find(at, sizeof value);
        CHECK(p != nullptr);
        std::memcpy(p, &value, sizeof value);
    }
    bool operator()(void* out, uintptr_t at, size_t n) {
        const uint8_t* p = find(at, n);
        if (p) std::memcpy(out, p, n);
        return p != nullptr;
    }
};

using Constants = std::map<std::string, int64_t>;
// Every constant of the layout is needed: without any one of them nothing may be read.
template <typename Resolve>
void every_constant_is_needed(const Constants& all, Resolve&& resolve) {
    CHECK(resolve(all));
    for (const auto& [name, value] : all) {
        Constants less = all;
        less.erase(name);
        CHECK(!resolve(less));
    }
}
inline auto lookup(const Constants& all) {
    return [&all](const char* name, int64_t* out) {
        const auto it = all.find(name);
        if (it != all.end()) *out = it->second;
        return it != all.end();
    };
}

inline int done(const char* name) {
    std::printf("%s: PASS (%d checks)\n", name, g_checks);
    return 0;
}

}  // namespace watchtest
