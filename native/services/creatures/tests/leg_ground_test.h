// SPDX-License-Identifier: MIT
// Include in leg_solver_adapter_test.cpp. Both the old nearest-only gate and the
// client's collector see exactly the same surfaces, including zero-fraction hits.
struct FootScene {
    struct Physics { uintptr_t pad, scene; uint32_t lock; } physics{0, 0x23400, 0};
    struct System { uintptr_t pad, physics; } system{0, address(&physics)};
    struct Contact {
        uint64_t id, flags, unused[8];
        float position[3], normal[3], fraction;
        KilnEntity entity;
        uint64_t tail;
    };
    struct List { void* data; uint64_t count, capacity; void* grow; };
    float sx{}, sz{}, body_y{}, body_z{};
    bool obstructed{}, bridge{}, overflow{};
    int inside{}, cap{}, casts{};
    static constexpr KilnEntity mount = 8406, actor = 8200, mover = 8201, plank = 8202;

    float floor(float x, float z) const { return sx*x + sz*z; }
    // Unordered contacts: terrain, cap of rider or its cylindrical side, a low
    // animal, a movement collider, and an optional Solid bridge above the terrain.
    void contacts(Vec3 from, float span, List& out) {
        ++casts;
        auto add = [&](float y, Vec3 normal, KilnEntity entity) {
            if (y > from.y || y < from.y - span) return;
            Contact c{0, entity ? 8u : 1u, {}, {from.x, y, from.z}, {normal.x, normal.y, normal.z},
                      (from.y-y)/span, entity, 0};
            assert(out.count < out.capacity);
            std::memcpy(static_cast<uint8_t*>(out.data) + sizeof c * out.count++, &c, sizeof c);
        };
        const float y = floor(from.x, from.z);
        const Vec3 n = mul(Vec3{-sx,1,-sz}, 1 / std::sqrt(1 + sx*sx + sz*sz));
        add(y - (bridge ? 0.8f : 0.f), n, 0);
        if (obstructed) {
            constexpr float radius = 0.5f;
            const float x = from.x, z = from.z - body_z, rr = x*x + z*z;
            if (rr < radius*radius) {
                const float dy = std::sqrt(radius*radius - rr);
                const float top = body_y + 3.f + dy;
                if (from.y >= top) {
                    ++cap;
                    add(top, mul(Vec3{x,dy,z}, 1/radius), 1);
                } else if (from.y >= body_y + 1.8f) {
                    ++inside;
                    add(from.y, rr ? mul(Vec3{x,0,z}, 1/std::sqrt(rr)) : Vec3{1,0,0}, 1);
                }
            }
            add(y + 0.42f, n, actor);
            add(y + 0.23f, n, mover);
        }
        if (bridge) add(y, n, plank);
    }

    KilnResult call(uint32_t id, KilnCallFrame* args) {
        KilnGameFuncCall call{};
        call.frame = args;
        if (id == gf::creatures::footRay::kStableId) {
            const gf::creatures::footRay::Event e(&call);
            const Ray& r = *static_cast<const Ray*>(e.ray);
            assert(r.entity == mount && r.mask == 9 && e.radius == -1);
            Contact a[8]{};
            List list{a, 0, 8, nullptr};
            contacts({r.foot.x, r.foot.y, r.foot.z}, r.below, list);
            auto& hit = *static_cast<Hit*>(e.hit);
            hit.updated = 1;
            for (size_t i = 0; i < list.count; ++i) {
                const auto& h = a[i];
                if (hit.valid && h.position[1] <= hit.point.y) continue;
                hit = {r.foot, {r.foot.x,h.position[1],r.foot.z}, {h.normal[0],h.normal[1],h.normal[2]}, 1, 1, 0};
            }
        } else if (id == gf::queries::clientRayFilter::kStableId) {
            const gf::queries::clientRayFilter::Event e(&call);
            assert(!e.flags && e.mask == 9);
            auto* p = static_cast<uint8_t*>(e.filter);
            put(p + 16, uint64_t{e.mask});
            p[64] = 0x27;
        } else if (id == gf::queries::clientRayCast::kStableId) {
            const gf::queries::clientRayCast::Event e(&call);
            assert(address(e.scene) == physics.scene && physics.lock == 1 && e.exclude == mount);
            float line[8];
            List list{};
            std::memcpy(line, e.segment, sizeof line);
            std::memcpy(&list, e.buffer, sizeof list);
            assert(!list.count && list.capacity == 64 && !list.grow && line[0] == line[4] && line[2] == line[6]);
            contacts({line[0],line[1],line[2]}, line[1] - line[5], list);
            std::memcpy(e.buffer, &list, sizeof list);
            args->rax = overflow ? list.capacity + 1 : list.count;
        } else {
            assert(id == gf::world::getComponent::kStableId);
            const gf::world::getComponent::Event e(&call);
            assert(!physics.lock && e.world == &world_map);
            const bool found = (e.typeHash == kcr::ecs_hash("ClientActor") && e.entity == actor) ||
                               (e.typeHash == kcr::ecs_hash("MovementCollider") && e.entity == mover) ||
                               (e.typeHash == kcr::ecs_hash("StaticClientCollider") && e.entity == plank);
            if (found) std::memcpy(e.resultOut, &e.world, sizeof e.world);
            args->rax = address(e.resultOut);
        }
        return KILN_OK;
    }
};
FootScene scene;

void reader_contention() {
    // Change the word between the load and exchange, without relying on thread timing.
    struct Lock {
        uint32_t word, change;
        int races, attempts = 0;
        uint32_t load() const { return word; }
        bool compare_exchange_strong(uint32_t& expected, uint32_t desired) {
            if (++attempts <= races) word += change;
            if (word != expected) {
                expected = word;
                return false;
            }
            word = desired;
            return true;
        }
    };
    Lock readers{0, 1, 7};
    assert(ground::try_reader(readers) && readers.word == 8 && readers.attempts == 8);
    Lock busy{0, 1, 9};
    assert(!ground::try_reader(busy) && busy.attempts == 8 && busy.word == 8);
    Lock writer{1, 1u << 16, 1};
    assert(!ground::try_reader(writer) && writer.attempts == 1 && writer.word == (1u << 16) + 1);
    Lock full{UINT16_MAX - 1, 1, 1};
    assert(!ground::try_reader(full) && full.attempts == 1 && full.word == UINT16_MAX);
}

void rider_ground() {
    reader_contention();
    KilnGateFunctionsApi gate{};
    gate.header.size = sizeof gate;
    gate.state = [](uint32_t) -> uint32_t { return KILN_GF_STATE_RESOLVED; };
    gate.call = [](KilnOwner, uint32_t id, KilnCallFrame* frame) { return scene.call(id, frame); };
    gf::bind(&gate);
    initialize();
    const auto qualified = build.ground;
    auto& feature = const_cast<KilnApi*>(kcr::g_api)->feature;
    const auto saved = feature;
    feature = [](KilnStr name) { return kcr::sv(name) != "qualified/queries.client_ray"; };
    Build legacy{};
    assert(qualified.physics && resolve_fields(legacy) && !legacy.ground.physics);
    feature = saved;
    uint64_t bits = 1;
    KilnEntity key = FootScene::mount;
    Record record{{}, key, &guid};
    uintptr_t value = address(&record);
    world_map = {&bits, 1, &key, &value};
    constexpr KilnOwner who = 72;
    LegRow row{3, 2, 0, 1, 0, 0.05f, 0, 2, 40, 0.06f, 0.25f, 260, 0.12f, 0.10f, 24, 14, 0.85f};
    row.ray_max_down_m = 7;
    Link links[3]{{1, {}}, {2, {{-1,0,0}, -125, 0, -1}}, {3, {}}};
    Quat rest[4]{};
    struct Frame { Target target; std::array<float,52> pose; };
    auto ride = [&](bool moving, bool rider) {
        // The control is the ordinary FootRay on unobstructed ground.
        build.ground = rider ? qualified : legacy.ground;
        scene.obstructed = rider;
        scene.inside = scene.cap = 0;
        assert(set(who, &guid, solver, 123, &row, 1, links, 3, rest, 4, &off, 1) == KILN_OK);
        Creature c(key);
        put(c.frame - 0x20 + 8, address(&scene.system));
        c.locals[1].pos = {0.18f, 2.05f, 0};
        c.untouched[20] = 0.18f;
        c.untouched[21] = 2.05f;
        std::vector<Frame> frames;
        for (int i = 0; i < 72; ++i) {
            // Gallop at 11 m/s, lift twice a second, stop with the leg planted.
            scene.body_z = moving ? std::min(i, 45)*11.f/60 : 0;
            scene.body_y = scene.floor(0, scene.body_z);
            const float fold = moving && i < 45 ? 55.f*std::max(0.f, std::sin(2*kPi*i/30)) : 0;
            c.locals[1].rot = turn({-1,0,0}, fold/2);
            c.locals[2].rot = turn({-1,0,0}, -fold);
            std::memcpy(c.before, c.locals, sizeof c.before);
            const Quat tilt = product(turn({1,0,0}, -std::atan(scene.sz)*kRadToDeg),
                                      turn({0,0,1}, std::atan(scene.sx)*kRadToDeg));
            put(c.inst + 0x3d8, Body{0, int64_t(scene.body_y*4294967296.), int64_t(scene.body_z*4294967296.), tilt, {1,1,1}});
            c.begin();
            const int before = scene.casts;
            on_result({c.frame,c.inst,c.def,0,1,0});
            assert(!scene.physics.lock && scene.casts - before <= kMaxRaysPerFrame);
            c.finish_pose();
            post(nullptr, nullptr);
            Target t{};
            uint32_t count;
            assert(get(key, &t, 1, &count) == KILN_OK && count == 1 && t.state);
            if (!rider && t.state == 1) assert(std::abs(t.point.y - scene.floor(t.point.x, t.point.z)) < 0.001);
            frames.push_back({t,c.pose});
        }
        assert(frames.back().target.state == 1);
        return frames;
    };
    int failures = 0;
    const float grade = std::tan(25 * kDegToRad);
    for (float start : {2.4f, 4.1f}) for (bool moving : {false, true}) for (int slope = 0; slope < 4; ++slope) {
        row.ray_start_above_m = start;
        row.max_ground_delta_m = start;
        scene.sx = slope == 3 ? grade : 0;
        scene.sz = slope == 1 ? grade : slope == 2 ? -grade : 0;
        scene.bridge = slope == 0 || slope == 3;
        const auto bare = ride(moving, false);
        const auto ridden = ride(moving, true);
        assert(start < 3 ? scene.inside : scene.cap);
        int swings = 0;
        for (size_t i = 0; i < bare.size(); ++i) {
            const Target &a = bare[i].target, &b = ridden[i].target;
            swings += a.state == 2;
            failures += a.state != b.state || a.blend != b.blend || a.swing_phase != b.swing_phase ||
                        a.point.x != b.point.x || a.point.y != b.point.y || a.point.z != b.point.z ||
                        a.normal.x != b.normal.x || a.normal.y != b.normal.y || a.normal.z != b.normal.z ||
                        bare[i].pose != ridden[i].pose;
        }
        assert(moving == (swings > 0));
    }
    if (failures) std::fprintf(stderr, "Rider or creature changed %d of 1152 planned poses/landings\n", failures);
    assert(!failures);

    // The collector must never retry a failed read with an unfiltered FootRay.
    assert(build.ground.physics);
    Ray ray{};
    ray.physics = address(&scene.system);
    ray.mask = 9;
    ray.entity = key;
    ray.foot = {0.25f, 2.4f, 0};
    ray.below = 6;
    Hit hit{};
    const int before = scene.casts;
    scene.physics.lock = 1u << 16;
    assert(!ground::cast(build.ground, ray, hit) && scene.casts == before && scene.physics.lock == (1u << 16));
    scene.physics.lock = 0;
    scene.overflow = true;
    assert(!ground::cast(build.ground, ray, hit) && !scene.physics.lock);
    scene.overflow = false;
    ground::Contact h[4]{};
    for (auto& c : h) c.flags = 8;
    h[0].entity = 1023;  // inside a remote rider
    h[1].entity = key;
    h[2].entity = FootScene::actor;
    assert(ground::select(ray, h, 3, hit, ground::classify) && hit.updated && !hit.valid);
    h[3].entity = FootScene::plank;
    h[3].fraction = 0.1f;
    h[3].position[1] = 1.8f;  // even a high Solid roof survives for the walker's look below
    h[3].normal[1] = 1;
    assert(ground::select(ray, h, 4, hit, ground::classify) && hit.valid && hit.point.y == 1.8f);
    assert(!ground::select(ray, h, 4, hit, [](KilnEntity) { return ground::Body::Unknown; }));
    kcr::leg_solver_release_owner(who);
    post(nullptr, nullptr);
    gf::bind(nullptr);
}
