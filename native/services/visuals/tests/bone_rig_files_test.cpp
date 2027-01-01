// SPDX-License-Identifier: MIT
// The cook's own bone sets with a KRG1 block (tools/modelcook/tests/fixtures/bone-rig, whose README.md says what is in them), read by the
// native reader and moved by the springs: the cook and the reader mean the same bones, bodies, models, axes and sides.
// Usage: bone_rig_files_test <folder>
#include "spring_motion_core.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {
int g_checks = 0, g_fail = 0;
void check(bool ok, const std::string& what) {
    ++g_checks;
    if (ok) return;
    ++g_fail;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
}

struct V {
    double x, y, z;
};
V turned(const float* q, V v) {
    const V t{2 * (q[1] * v.z - q[2] * v.y), 2 * (q[2] * v.x - q[0] * v.z), 2 * (q[0] * v.y - q[1] * v.x)};
    return {v.x + q[3] * t.x + q[1] * t.z - q[2] * t.y, v.y + q[3] * t.y + q[2] * t.x - q[0] * t.z, v.z + q[3] * t.z + q[0] * t.y - q[1] * t.x};
}
kop::Joint joint(float y, float qx = 0, float qy = 0, float qz = 0, float qw = 1) {
    return {{qx, qy, qz, qw}, {0, y, 0, 0}, {1, 1, 1, 0}};
}

// make_bone_rig.py's made-up player: the pelvis (1) and the head (17) have axes of their own
uint16_t g_parents[kop::kGameJoints];
std::vector<kop::Joint> player() {
    std::vector<kop::Joint> out;
    for (uint32_t j = 0; j < kop::kGameJoints; ++j) {
        g_parents[j] = j == 0 ? 0xFFFF : j == 1 ? 0 : j <= 15 ? 1 : j <= 17 ? uint16_t(j - 1) : 17;
        out.push_back(j == 0    ? joint(0)
                      : j == 1  ? joint(1, 0, .6f, 0, .8f)
                      : j < 15  ? joint(.125f)
                      : j < 17  ? joint(.25f)
                      : j == 17 ? joint(.125f, .48f, 0, .64f, .6f)
                                : joint(.0625f));
    }
    return out;
}

uint16_t parent(const kst::File& f, uint32_t j) { return j < kop::kGameJoints ? g_parents[j] : f.set.parents[j - kop::kGameJoints]; }
V place(const std::vector<kop::Joint>& pose, const kst::File& f, uint32_t j) {
    V at{0, 0, 0};
    for (; j != 0xFFFF; j = parent(f, j)) {
        const kop::Joint& p = pose[j];
        at = turned(p.turn, {at.x * p.size[0], at.y * p.size[1], at.z * p.size[2]});
        at = {at.x + p.place[0], at.y + p.place[1], at.z + p.place[2]};
    }
    return at;
}

// The figure is flung each way for half a second, far harder than any spring holds: the bone ends at the limit of the other side, in
// the character's axes (x to its right here, as in the game: the cook has mirrored the file's).
void pushed(const std::string& name, const std::shared_ptr<kst::File>& file, bool female) {
    const char* why = nullptr;
    auto style = ksp::Style::make(*file, g_parents, female, &why);
    check(style != nullptr, name + ": the springs are taken: " + (why ? why : ""));
    if (!style) return;
    std::vector<kop::Joint> still = player();
    const kst::Body& body = file->body(female);
    still.insert(still.end(), body.rest.begin(), body.rest.end());
    ksm::Scratch scratch;
    scratch.reserve(style->workspace_bytes());
    for (const kst::Spring& s : body.springs) {
        if (parent(*file, s.joint) >= kop::kGameJoints) continue;  // hangs on another spring, whose lean turns its axes
        for (int axis = 0; axis < 3; ++axis)
            for (int way : {-1, 1}) {
                ksp::Motion motion(style);
                std::vector<kop::Joint> pose = still;
                for (int i = 0; i <= 30; ++i) {
                    pose = still;
                    ksp::Frame f{};
                    f.seconds = 1.f / 60;
                    f.pose = pose.data();
                    f.count = uint32_t(pose.size());
                    f.female = female;
                    f.world.at[axis] = float(way * 50. * i * i / 3600);
                    f.world.turn[3] = 1;
                    f.world.size[0] = f.world.size[1] = f.world.size[2] = 1;
                    if (!motion.step(f, pose.data() + kop::kGameJoints, scratch)) return check(false, name + ": a step");
                }
                const V a = place(pose, *file, s.joint), b = place(still, *file, s.joint);
                const double got = axis == 0 ? a.x - b.x : axis == 1 ? a.y - b.y : a.z - b.z;
                const float* limit = way > 0 ? &s.settings.min_offset.x : &s.settings.max_offset.x;
                char what[160];
                std::snprintf(what, sizeof what, "%s%s: joint %u pushed along %c%c goes %.5f, its limit is %.5f", name.c_str(), female ? " (female)" : "", s.joint,
                              way > 0 ? '+' : '-', "xyz"[axis], got, double(limit[axis]));
                check(std::fabs(got - limit[axis]) < 1e-4, what);
            }
    }
}

std::shared_ptr<kst::File> read(const std::string& folder, const std::string& name) {
    std::ifstream in(folder + "/" + name + ".kbones", std::ios::binary);
    const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
    auto file = std::make_shared<kst::File>();
    const char* why = nullptr;
    const bool ok = kst::parse(bytes.data(), bytes.size(), *file, &why);
    check(ok && file->has_rig, name + ": read: " + (why ? why : ""));
    return ok ? file : nullptr;
}

bool same_place(const kop::Joint& a, const kop::Joint& b) {
    for (int k = 0; k < 3; ++k)
        if (std::fabs(a.place[k] - b.place[k]) > 1e-6f) return false;
    return true;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return std::fprintf(stderr, "usage: bone_rig_files_test <folder>\n"), 2;
    const std::string folder = argv[1];
    player();
    using Flags = std::vector<uint8_t>;
    if (auto f = read(folder, "shapes")) {
        check(f->names == std::vector<std::string>{"ear_L", "tip_L", "ear_R", "tip_R", "horn"}, "shapes: names");
        check(f->set.bone_flags == Flags{3, 3, 3, 1, 2}, "shapes: which bones follow and can be adjusted");
        check(f->bodies.size() == 2 && f->routes.size() == 6 && f->body(true).springs.empty(), "shapes: two bodies, six models, no spring");
        check(!same_place(f->body(false).rest[0], f->body(true).rest[0]) && same_place(f->body(false).rest[1], f->body(true).rest[1]), "shapes: her ears are lower");
    }
    if (auto f = read(folder, "ears")) {
        check(f->bodies.size() == 2 && f->body(false).springs.size() == 3 && f->body(true).springs.size() == 1, "ears: springs of each body");
        const kst::SpringSettings& s = f->body(false).springs[0].settings;
        check(s.omega == 18 && s.damping == .75f && s.inertia.x == 1 && s.inertia.y == .5f && s.inertia.z == .25f && s.gravity == -.5f && s.wind == .125f &&
                  s.drag == 1.5f && s.tilt == 2 && s.max_tilt == 12 && s.squash == .25f && s.max_squash == .125f && f->body(false).springs[0].scale_with_bone_size,
              "ears: every number of a spring is in its place");
        for (bool female : {false, true}) pushed("ears", f, female);
        check(f->follow_springs.empty(), "ears: they follow no other set");
    }
    if (auto f = read(folder, "addon")) {
        check(f->follow_springs == "refined-bodies:body-bones" && f->routes.size() == 1, "addon: whose springs it follows");
        check(f->body(false).springs.size() == 2 && f->body(false).springs[1].joint == 104, "addon: its own two springs");
        pushed("addon", f, false);
    }
    if (auto f = read(folder, "tail")) {
        check(f->has_strands && f->bodies.size() == 1 && f->body(false).strands.size() == 1 && f->routes.size() == 2, "tail: a strand and two models");
        check(f->set.bone_flags == Flags{1, 0, 0, 0} && f->body(false).springs.size() == 1 && f->body(false).springs[0].joint == 105, "tail: the pouch has the spring");
        pushed("tail", f, false);
    }
    if (auto f = read(folder, "slots")) {
        check(f->own() == 6 && f->set.bone_flags == Flags(6, 3) && f->bodies.size() == 2, "slots: one set of six bones for both bodies");
        check(f->body(false).springs.size() == 5 && f->body(true).springs.size() == 5, "slots: her springs are the set's");
        for (uint32_t i = 0; i < f->own(); ++i)
            check(same_place(f->body(false).rest[i], f->body(true).rest[i]) == (i == 5), "slots: she has a rest of her own for " + f->names[i]);
        std::set<std::vector<uint8_t>> sources, companions;
        for (const auto& r : f->routes) {
            sources.emplace(std::begin(r.source), std::end(r.source));
            companions.emplace(std::begin(r.companion), std::end(r.companion));
        }
        check(sources.size() == 8 && companions.size() == 8, "slots: eight models, each with a moving one of its own");
        for (bool female : {false, true}) pushed("slots", f, female);
    }
    std::printf("bone_rig_files_test: %s (%d checks, %d failures)\n", g_fail ? "FAIL" : "PASS", g_checks, g_fail);
    return g_fail != 0;
}
