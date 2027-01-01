// SPDX-License-Identifier: MIT
// Host checks of kiln.rules' creative math (creative_math.h): the map-reveal range and the whole-map sweep.
#include "creative_math.h"

#include <cstdio>
#include <limits>

namespace {
int failures = 0;
void check(bool ok, const char* text) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", text);
    if (!ok) ++failures;
}

// The game's circle painter for one texel: full out to half the radius, then evenly down to 0 at the edge.
int painted(float dx, float dz, float radius) {
    const float d = std::sqrt(dx * dx + dz * dz);
    return d < radius ? static_cast<int>(std::clamp((1.0f - d / radius) * 2.0f, 0.0f, 1.0f) * 255.0f + 0.5f) : 0;
}

// The least uncovered 8 m texel of a square map after the sweep, each texel painted by its own cell's circle alone.
int darkest(const creative_math::Sweep& s, float size) {
    int least = 255;
    for (float x = 4; x < size; x += 8)
        for (float z = 4; z < size; z += 8) {
            const int cx = std::min(static_cast<int>(x / s.step), s.nx - 1), cz = std::min(static_cast<int>(z / s.step), s.ny - 1);
            float px, pz;
            creative_math::sweep_center(s, cz * s.nx + cx, &px, &pz);
            least = std::min(least, painted(px - x, pz - z, creative_math::kSweepRadius));
        }
    return least;
}

}  // namespace

int main() {
    using namespace creative_math;
    check(fog_range(0, 400, 120) == 120, "default mode keeps the game's range");
    check(fog_range(1, 200, 120) == 400, "a 200 m radius is a 400 m discover range (the range is a diameter)");
    check(fog_range(1, 400, 1000) == 1000, "a wider game range is never narrowed");
    check(fog_range(1, 1e9f, 10) == 2 * kMaxRadius && fog_range(1, 1, 10) == 2 * kMinRadius, "the radius is clamped");
    check(fog_range(1, std::numeric_limits<float>::quiet_NaN(), 120) == 120, "a NaN radius keeps the game's range");
    check(fog_range(2, 400, 120) == 120, "whole-map mode leaves the per-frame range alone (the sweep adds calls)");
    check(!map_ok(0, 1000) && !map_ok(1e9f, 1000) && !map_ok(std::numeric_limits<float>::infinity(), 1000) && map_ok(10240, 10240),
          "map sizes outside 100 m .. 100 km are refused");
    const Sweep s = sweep_for(10240, 10240);
    check(s.count() > 0 && s.count() <= 900, "a 10 km map sweeps in under a thousand circles");
    check(s.count() / kSweepPerFrame < 120, "and in under 120 frames");
    check(darkest(s, 10240) == 255, "every fog texel of a 10 km map is fully uncovered by its cell's circle");
    check(darkest(sweep_for(8192, 8192), 8192) == 255, "and of an 8 km map");
    // the model of the painter must see the fault it is here for: cells that only fit the whole circle (before 1.0.5)
    Sweep wide;
    wide.step = kSweepRadius * 1.41421356f * 0.99f;
    wide.nx = wide.ny = static_cast<int>(std::ceil(10240 / wide.step));
    check(darkest(wide, 10240) < 32, "circles that only just meet leave fogged strips");
    check(sweep_for(50, 50).count() == 0, "a map this hook does not understand is not swept");
    std::printf("creative math: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}
