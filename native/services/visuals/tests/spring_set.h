// SPDX-License-Identifier: MIT
// For the service tests: a cooked bone set with a spring.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

#include "strand_file_core.h"

// The cooked set `set` was read from, as one with a KRG1 instead of its strands: every bone adjustable, and a spring on the
// first. `set` is what the reader makes of the new file.
inline std::vector<uint8_t> with_a_spring(const std::vector<uint8_t>& kbones, kst::File& set) {
    const kst::File strands = std::exchange(set, {});
    const char tag[] = {'K', 'S', 'T', '1'};
    std::vector<uint8_t> out(kbones.begin(), std::find_end(kbones.begin(), kbones.end(), tag, tag + 4)), body;
    const auto put = [&](const auto& value) {
        const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
        body.insert(body.end(), bytes, bytes + sizeof value);
    };
    put(uint16_t{1}), put(uint16_t{0}), put(uint32_t{1}), put(static_cast<uint32_t>(strands.routes.size())), put(uint32_t{0});
    body.insert(body.end(), strands.own(), uint8_t{kop::kAdjustable});
    while (body.size() % 4) body.push_back(0);
    for (const kop::Joint& j : strands.bind) {
        put(j.turn);
        for (int i = 0; i < 3; ++i) put(j.place[i]);
    }
    kst::SpringSettings spring{};
    spring.omega = 16, spring.damping = 0.85f, spring.inertia = {1, 1, 1};
    spring.min_offset = {-0.05f, -0.05f, -0.05f}, spring.max_offset = {0.05f, 0.05f, 0.05f}, spring.frame = {0, 0, 0, 1};
    std::array<float, kst::kSpringFloats> settings{};
    kst::pack_spring(spring, settings);
    put(uint16_t{1}), put(uint16_t{0});
    put(uint16_t{102}), put(static_cast<uint16_t>(settings.size())), put(uint32_t{0}), put(settings);
    for (const kst::Route& r : strands.routes) put(r.source), put(r.companion);
    const std::vector<uint8_t> payload = std::exchange(body, {});
    for (char c : {'K', 'R', 'G', '1'}) body.push_back(static_cast<uint8_t>(c));
    put(uint16_t{1}), put(uint16_t{1}), put(static_cast<uint32_t>(payload.size()));
    out.insert(out.end(), body.begin(), body.end());
    out.insert(out.end(), payload.begin(), payload.end());
    const char* why = nullptr;
    if (!kst::parse(out.data(), out.size(), set, &why)) {
        std::fprintf(stderr, "with_a_spring: %s\n", why ? why : "");
        std::abort();
    }
    return out;
}
