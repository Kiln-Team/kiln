// SPDX-License-Identifier: MIT
// Production mesh recorder over a strict substitute for the game graphics device.
#include "../mesh_camera.h"
#include "../mesh_space.h"
#include <cassert>
#include <cstdio>
using namespace kui::mesh;

#include <thread>
#include <string>
#ifdef KILN_COUNT_NEW
// Count scalar operator new in this executable. Keep the allocator and sanitizer interceptors intact.
static thread_local size_t allocations;
extern "C" void* __real__Znwm(size_t);
extern "C" void* __wrap__Znwm(size_t n) {
    ++allocations;
    return __real__Znwm(n);
}
#endif
namespace {
struct Fake {
    enum Fail { none, device, bindings_, layout_, vertices_, stride_, pipeline_, image_, pressure,
                preflight_, range_, bytes_, offset_, buffer_, descriptor_, declare_, begin_, flush_, truncate_ } fail{};
    alignas(8) uint8_t out[160]{};
    uint8_t memory[128]{};
    Block chunk{nullptr, out, out + sizeof out, 0};
    unsigned starts{}, ends{}, binds{}, layouts{}, pipelines{}, images{}, uploads{}, sampled{}, read{}, freed{};
    bool inside{};
    uint64_t next_image{70};
    bool motion{};
    std::string order;
    bool current(const Target&) { ++read; return fail != device; }
    Space space() { return {{reserve + spare + 128,0,0,16,spare}, 1, fail == pressure ? 130u : 131u, 130}; }
    bool preflight(uint64_t size) { return fail != preflight_ && chunk.room(size); }
    Word bindings(std::span<const Entry> e) {
        assert(e.size() == (motion ? 2 : 1) && e[0].type == 3 && e[0].stages == 2);
        if (fail == bindings_) return 0;
        ++binds; return 11;
    }
    Word layout(const Layout& d) {
        assert(d.data[0] == 11 && d.data[32] == 1);
        if (fail == layout_) return 0;
        ++layouts; return 12;
    }
    Word vertices(std::span<const Attribute> a) {
        assert(a.size() == 3 && a[1].type == 1 && a[2].slot == 2);
        return fail == vertices_ ? 0 : 13;
    }
    size_t stride(Word v) { assert(v == 13); return fail == stride_ ? 255 : sizeof(Vertex); }
    Word pipeline(const Pipeline& p) {
        assert(p.data[120] == (motion ? 83 : 97) && p.data[96] == 13 && p.data[88] == 12 && p.data[124] == (motion ? 0 : 5));
        assert(!p.data[106]); // no culling: turning clip space over also turns the triangles
        if (fail == pipeline_) return 0;
        ++pipelines; return 14;
    }
    Image image(const Pixels* px) {
        if (fail == image_) return {};
        if (px) assert(px->valid());
        ++images;
        return {3,++next_image};
    }
    void release_image(Image i) { assert(i.graph == 3 && i.id > 70 && images); --images; ++freed; }
    Image sample(Image i) { return i; }
    void defer(Word obj) {
        if (obj == 14) { assert(pipelines); --pipelines; }
        else { assert(obj == 12 && layouts); --layouts; }
    }
    void release_bindings(Word b) { assert(b == 11 && binds); --binds; }
    Range upload(uint64_t n) {
        assert(n <= sizeof memory);
        ++uploads;
        return {3,15,fail == offset_ ? UINT64_MAX : 128,n - (fail == bytes_),fail == range_ ? nullptr : memory,0};
    }
    uint64_t buffer(const Range& r) { assert(r.id == 15); return fail == buffer_ ? 0 : 16; }
    Word descriptor(Word b, Image i) { assert(b == 11); sampled = unsigned(i.id); return fail == descriptor_ ? 0 : 17; }
    bool declare(Image i) { assert(!inside && (i.id == sampled || (motion && i.id == 5))); order += 'D'; return fail != declare_; }
    bool begin(Image i) { assert(i.id == 4 && !inside); if (fail == begin_) return false;
        order += 'B'; ++starts; return inside = true; }
    bool flush() { assert(inside); order += 'F'; return fail != flush_; }
    Block* block() { assert(inside); if (fail == truncate_) chunk.end = out + sizeof(Packet) + 7; return &chunk; }
    void end() { assert(inside && chunk.room(8)); order += 'E'; inside = false; ++ends; }
    void clear() { chunk = {nullptr,out,out + sizeof out,0}; order.clear(); std::memset(out,0,sizeof out); }
    void clean() { assert(!binds && !layouts && !pipelines && !images && starts == ends && !inside); }
};
const uint32_t shader[] = {1}; // these stand in for the cooked stages behind a fake factory
const Program stock{shader,shader};
Target target{1,2,3,10,7,{3,4},1280,720,1,97,true};
auto triangle(int colour = 0, std::shared_ptr<Geometry> data = std::make_shared<Geometry>()) {
    auto m = std::make_shared<Model>();
    data->vertices = {{{-1,-1,0,1},{0,0},{1,1,1,1}},{{1,-1,0,1},{1,0},{1,1,1,1}},{{0,1,0,1},{0,1},{1,1,1,1}}};
    data->indices = {2,0,1};
    m->geometry = std::move(data);
    m->pixels = std::make_shared<Pixels>(Pixels{1,1,{uint8_t(colour),0,0,255}});
    return m;
}
constexpr auto drop = [](auto, auto) { return false; };
void idle() {
    Fake g;
    Recorder recorder;
    Queue q;
    const auto run = [&](const Draw& d) { recorder.record(g,d,target,stock); };
    q.each(1,run);
    assert(!q.active() && !recorder.pending() && !g.read);
    assert(!q.submit(0,triangle(),0) && !q.submit(1,{},0));
    q.each(2,run);
    assert(!q.active() && !recorder.pending() && !g.read && !g.uploads && !g.starts && !g.sampled);
    g.clean();
    std::puts("mesh: no device checks, allocations, calls or copies without a draw");
}
void check_inputs() {
    Queue many;
    auto big = std::make_shared<Geometry>();
    auto large = triangle(0,big);
    big->indices.resize(3 * 131072);
    for (size_t i=0; i<65; ++i) assert(many.submit(i < 17 ? 11 : 22,large,0));
    assert(many.usage(11).owner == 17 && many.usage(11).total == 65);
    many.clear();
    assert(!many.active());
    std::array<uint64_t,12> heap{}, graph{}, ring{};
    auto get = [](Word at, uint64_t* out) { std::memcpy(out, reinterpret_cast<void*>(at), 8); return true; };
    UploadFields positions{16,8,24,16,24,32,8,24,16,8,32,40,48};
    heap[1] = Word(ring.data()); heap[2] = 2; heap[3] = 1; heap[4] = 4; heap[5] = 16;
    heap[6] = spare; heap[11] = 64;
    graph[1] = 9; graph[2] = 140; graph[3] = 130;
    ring[5] = 48; ring[6] = 0; ring[7] = reserve + spare + 128;
    auto inspect = [&](unsigned bit) { return positions.inspect(Word(graph.data()),Word(heap.data()),bit,get); };
    assert(inspect(0).ring.alignment == 16 && inspect(6).ring.alignment == 64);
    assert(inspect(0).room(120,1) && !inspect(6).room(120,1));
    heap[3] = heap[2];
    assert(!inspect(0).room(1,1));
    heap[3] = 1; heap[1] = UINTPTR_MAX - 7;
    assert(!inspect(6).room(1,1));
    auto data = std::make_shared<Geometry>();
    auto model = triangle(0,data);
    assert(model->valid());
    Projection camera;
    camera.view.v[12] = -20;
    camera.projection.v[0] = 2;
    model->transform.v[12] = 21;
    Vertex projected{};
    assert(camera.project(model->transform,data->vertices[1],projected));
    assert(projected.clip[0] == 4 && projected.clip[3] == 1 && projected.uv[0] == 1);
    camera.projection.v[0] = std::numeric_limits<float>::max();
    assert(!camera.project(model->transform,data->vertices[1],projected));
    model->transform.v[12] = NAN; assert(!model->valid()); model->transform = Matrix::identity();
    data->indices[2] = UINT32_MAX; assert(!model->valid());
    data->indices.clear(); assert(!model->valid());
    data->indices = {0,1,2}; data->vertices[1].clip[2] = NAN; assert(!model->valid());
    data->vertices[1].clip[2] = 1; data->vertices[0].uv[1] = INFINITY; assert(!model->valid());
    data->vertices[0].uv[1] = 0; data->vertices[0].tint[3] = NAN; assert(!model->valid());
    Ring r{1024,1020,0,16,1024};
    assert(r.consume(32) && r.live == 36);
    r = {1024,240,1024,16,1024}; assert(!r.consume(1));
    r = {1024,512,0,3,1024}; assert(!r.consume(3));
    r = {1024,40,0,16,1024}; assert(!r.consume(UINT64_MAX));
    Space s{{reserve+spare+128,0,0,16,spare}, 1,131};
    s.free_buffers = 129;
    assert(!s.room(120,2));
    s.free_buffers = 130;
    assert(s.room(120,2)); --s.ring.capacity; assert(!s.room(120,2));
    s.ring.capacity = UINT64_MAX; s.used = UINT64_MAX; assert(!s.room(120,2));
}
void faults() {
    for (unsigned k=Fake::device; k<=Fake::truncate_; ++k) {
        Fake g; g.fail = Fake::Fail(k);
        Draw d(1,1,1,0,triangle());
        Recorder r;
        auto t = target;
        assert(r.record(g,d,t,stock) != Reason::ready);
        assert(g.chunk.count == 0 && g.chunk.write == g.out && !g.inside && g.starts == g.ends);
        for (auto b : g.out) assert(!b);
        t.completed = t.number++;
        r.collect(g,t,drop); g.clean(); assert(!r.pending());
    }
    Fake g;
    Recorder r;
    Draw d(1,1,1,0,triangle());
    for (int i=0;i<4;++i) {
        auto t=target;
        if (!i) t.samples = 4;
        if (i==1) t.format = kMotionFormat;
        if (i==2) t.writable = false;
        if (i==3) t.colour.graph++;
        assert(r.record(g,d,t,stock) == Reason::target);
    }
    g.chunk.next = &g.chunk; assert(r.record(g,d,target,stock) == Reason::command);
    g.clear(); g.chunk.count = UINT64_MAX; assert(r.record(g,d,target,stock) == Reason::command);
    g.clean();
}
void final_frame() {
    Fake g;
    Recorder r;
    Draw d(11,1,1,0,triangle());
    assert(r.record(g,d,target,stock) == Reason::ready);
#ifdef KILN_COUNT_NEW
    g.clear();
    const auto before = allocations;
    assert(r.record(g,d,target,stock) == Reason::ready);
    assert(allocations == before);
#endif
    d.live = false;
    r.collect(g,target,drop);
    r.closing(g,0,1,2);
    r.closing(g,4,1,2);
    r.closing(g,3,2,1);
    assert(g.images == 1 && g.pipelines == 1);
    r.closing(g,3,1,2);
    r.closing(g,3,1,2);
    assert(!r.pending() && g.freed == 1);
    g.clean();
}
// kiln#528: a model stood upside down and moved against the look. The game's camera has y up (projection[5] = cot(fov/2)),
// every pass starts with the viewport 0, 0, width, height, where clip y = -1 is the top row, and the game's own scene
// programs turn y over just before they write the position.
void upright() {
    constexpr float cot = 1.5f, near = .1f, far = 1000;
    auto t = target;
    t.camera.projection = {};
    auto& p = t.camera.projection.v;
    p[0] = cot * float(t.height) / float(t.width); p[5] = cot; p[11] = 1;
    p[10] = -near / (far - near); p[14] = near * far / (far - near);
    const auto row = [&](const Vertex& v) { return (v.clip[1] / v.clip[3] * .5f + .5f) * float(t.height); };
    auto data = std::make_shared<Geometry>();
    auto model = triangle(0,data);
    // 1 m above the look, on it and 1 m below it, all 5 m ahead
    data->vertices = {{{0,1,5,1},{0,0},{1,1,1,1}},{{1,0,5,1},{1,0},{1,1,1,1}},{{0,-1,5,1},{0,1},{1,1,1,1}}};
    data->indices = {0,1,2};
    const auto drawn = [&](const Target& to) {
        Fake g;
        g.motion = to.pass == Pass::motion;
        Recorder r;
        Draw d(1,1,1,0,model);
        assert(r.record(g,d,to,stock) == Reason::ready);
        std::array<Vertex,3> out{};
        std::memcpy(out.data(),g.memory,sizeof out);
        r.closing(g,3,1,2);
        g.clean();
        return out;
    };
    const auto level = drawn(t);
    const float high = row(level[0]), middle = row(level[1]), low = row(level[2]);
    std::printf("mesh: 1 m above, on and below the look: rows %.0f, %.0f and %.0f of %u\n",high,middle,low,t.height);
    assert(std::abs(high - 252) < .01f && std::abs(middle - 360) < .01f && std::abs(low - 468) < .01f);
    // The look goes up by 0.1: what stands in the world goes down on the screen.
    auto up = t;
    auto& v = up.camera.view.v;
    v[5] = v[10] = std::cos(.1f); v[6] = std::sin(.1f); v[9] = -v[6];
    assert(row(drawn(up)[1]) > middle + 50);
    // Nothing moved: mesh.frag's velocity (previous minus current, both from the top left) is 0. The previous position stays y up.
    auto still = t;
    still.pass = Pass::motion; still.format = 83; still.depth = {3,5}; still.previous = still.camera;
    for (const auto& m : drawn(still)) {
        const float x = m.tint[0] / m.tint[2] * .5f + .5f, y = m.tint[1] / m.tint[2] * -.5f + .5f;
        assert(std::abs(x - (m.clip[0] / m.clip[3] * .5f + .5f)) < 1e-5f && std::abs(y - row(m) / float(t.height)) < 1e-5f);
    }
    // Each frame has its own temporal offset. mesh.frag takes the pixel it shades from the previous position it is given,
    // and both carry this frame's offset, so the motion of a still model stays 0: motion without the offset.
    auto shaken = still;
    add_jitter(shaken.camera, {.375f, -.25f}, t.width, t.height);
    add_jitter(shaken.previous, {-.5f, .4375f}, t.width, t.height);
    for (const auto& m : drawn(shaken)) {
        const float x = m.tint[0] / m.tint[2] * .5f + .5f, y = m.tint[1] / m.tint[2] * -.5f + .5f;
        assert(std::abs(x - (m.clip[0] / m.clip[3] * .5f + .5f)) < 1e-5f && std::abs(y - row(m) / float(t.height)) < 1e-5f);
    }
    std::puts("mesh: models stand upright, move with the world and keep still in the motion picture");
}
// kiln#528: the state's matrices are the frame before's while the game draws, so a picture trailed as the camera turned. With
// the draw's own input a point lands where Kiln's world labels (render_math.h, seen in the game) put it, on every frame.
void this_frames_camera() {
    constexpr float width = 1280, height = 720, near = .1f, far = 1000;
    const auto turned = [](double yaw, double pitch) {  // y up, left-handed: right and up are positive
        const double a = std::sin(yaw / 2), b = std::cos(yaw / 2), c = std::sin(-pitch / 2), d = std::cos(-pitch / 2);
        return std::array<float,4>{float(b * c), float(a * d), float(-a * c), float(b * d)};
    };
    const auto camera = [&](double x, double y, double z, double yaw, double pitch, float fov) {
        kphoto::View v{};
        const double at[3] = {x, y, z};
        for (int i = 0; i < 3; ++i) v.position[i] = int64_t(std::llround(at[i] * 4294967296.0)), v.scale[i] = 1;
        const auto q = turned(yaw, pitch);
        std::copy(q.begin(), q.end(), v.rotation);
        v.near_plane = near; v.far_plane = far; v.fov = fov;
        return v;
    };
    Projection state{};  // what the last frame left, at a lens of 60 degrees
    auto& p = state.projection.v;
    p[5] = 1 / std::tan(.5235988f); p[0] = p[5] * height / width; p[10] = -near / (far - near); p[11] = 1;
    p[14] = near * far / (far - near); p[15] = 0;
    const double eye[3] = {1204.25, 87.5, -3310.75};
    assert(this_frame(camera(eye[0], eye[1], eye[2], 0, 0, 1.0471976f), state));
    double worst = 0, behind = 0;
    for (double yaw : {-2.8, -.6, 0., .03, .6, 1.5}) for (double pitch : {-.5, -.1, 0., .3}) for (float fov : {1.0471976f, .7f}) {
        const auto in = camera(eye[0] + yaw, eye[1] + pitch, eye[2], yaw, pitch, fov);
        krender::Camera label{{eye[0] + yaw, eye[1] + pitch, eye[2]}, {}, fov, near};
        std::copy(std::begin(in.rotation), std::end(in.rotation), label.rot);
        // 5 m ahead, a little to the right and above
        double ahead[3], local[3] = {.8, .6, 5};
        krender::quat_rotate(label.rot, local, ahead);
        const double world[3] = {label.pos[0] + ahead[0], label.pos[1] + ahead[1], label.pos[2] + ahead[2]};
        float want[3];
        assert(krender::project(label, world, width, height, want));
        const auto off = [&](const Projection& c) {
            Vertex v{{float(world[0]), float(world[1]), float(world[2]), 1}, {}, {}}, out{};
            assert(c.project(Matrix::identity(), v, out));
            const double x = (out.clip[0] / out.clip[3] * .5 + .5) * width, y = (.5 - out.clip[1] / out.clip[3] * .5) * height;
            return std::hypot(x - want[0], y - want[1]);
        };
        auto now = state;
        assert(this_frame(in, now));
        worst = std::max(worst, off(now));
        if (yaw == .03 && !pitch && fov > 1) behind = off(state);
        assert(now.projection.v[10] == p[10] && now.projection.v[14] == p[14]);
    }
    std::printf("mesh: this frame's camera within %.3f pixels of the labels, the frame before's %.0f pixels away at 1.7 degrees a frame\n",
                worst, behind);
    assert(worst < .5 && behind > 10);
    // no camera: nothing changes
    auto kept = state;
    kphoto::View none{};
    assert(!this_frame(none, kept) && !std::memcmp(&kept, &state, sizeof kept));
    // a picture of the map keeps its projection
    auto map = camera(0, 0, 0, 0, 0, .7f);
    map.kind = 1;
    assert(this_frame(map, kept) && !std::memcmp(&kept.projection, &state.projection, sizeof kept.projection));
}
// The frame's temporal offset (docs/re/client-upscale.md): where it lands on the screen, what of the game's pair is taken,
// and when it is used at all.
void frame_offset_check() {
    constexpr float width = 1280, height = 720;
    Projection camera{};
    camera.projection = {};   // all zeros, not the identity
    auto& p = camera.projection.v;
    p[0] = 1.5f * height / width; p[5] = 1.5f; p[10] = -.0001f; p[11] = 1; p[14] = .1f;
    // pixels from the top left, as the pass's viewport has them after Recorder turns y over
    const auto place = [&](const Projection& c) {
        Vertex v{{.4f, .3f, 3, 1}, {}, {}}, out{};
        assert(c.project(Matrix::identity(), v, out));
        return std::array<float,2>{(out.clip[0] / out.clip[3] * .5f + .5f) * width, (-out.clip[1] / out.clip[3] * .5f + .5f) * height};
    };
    auto moved = camera;
    add_jitter(moved, {.25f, -.375f}, 1280, 720);
    assert(std::abs(place(moved)[0] - place(camera)[0] - .25f) < 1e-3f);    // x right
    assert(std::abs(place(moved)[1] - place(camera)[1] + .375f) < 1e-3f);   // y down
    add_jitter(moved, {}, 1280, 720);
    assert(!std::memcmp(&moved, &camera, sizeof camera));   // none is plus zero: later passes compare cameras by their bytes

    Jitter j;
    assert(jitter_pair({.5f, -1}, 1, j) && j.x == .5f && j.y == -1);
    assert(jitter_pair({7, NAN}, 0, j) && !j.x && !j.y);    // "there is none": the floats may be anything
    assert(!jitter_pair({.5f, .5f}, 2, j) && !j.x && !j.y);
    assert(!jitter_pair({1.5f, 0}, 1, j) && !jitter_pair({0, NAN}, 1, j) && !jitter_pair({0, -INFINITY}, 1, j));

    JitterCheck check;
    const JitterCheck::Setting dlss{7, 2, {0, 1, 0, 0}}, fsr{7, 3, {0, 0, 1, 0}};
    bool differs{};
    const auto pair = [](float x, float y) { return JitterCheck::Read{true, {x, y}}; };
    const auto ask = [&](uint64_t frame, const JitterCheck::Setting& s, JitterCheck::Read stack,
                         const JitterCheck::Read* truth = nullptr) { return check.at(frame, s, stack, truth, differs); };
    const auto is = [](const Jitter& a, float x, float y) { return a.x == x && a.y == y; };
    const auto one = pair(.1f, .2f), near_one = pair(.105f, .195f), two = pair(.3f, -.4f), far_two = pair(.3f, -.38f);
    // Nothing is used before a frame of this setting has agreed with the upscaler's pair, to a hundredth of a pixel.
    assert(is(ask(1, dlss, one), 0, 0) && !check.on());
    assert(is(ask(1, dlss, one, &near_one), 0, 0) && !differs);
    assert(is(ask(2, dlss, two), .3f, -.4f) && check.on());
    assert(is(ask(2, dlss, one), .3f, -.4f));   // read once a frame: every pass gets the same camera
    assert(is(ask(2, dlss, two, &two), .3f, -.4f) && !differs);
    // Two hundredths off: this frame keeps the camera it drew its colour with, from the next on there is none.
    assert(is(ask(3, dlss, two), .3f, -.4f));
    assert(is(ask(3, dlss, two, &far_two), .3f, -.4f) && differs);
    assert(is(ask(4, dlss, two), 0, 0) && !check.on());
    assert(is(ask(4, dlss, two, &two), 0, 0) && !differs);
    assert(is(ask(5, dlss, two), 0, 0) && !check.on());   // agreeing again does not bring it back
    // Another upscaler setting proves itself, and so does the same one in another world.
    ask(6, fsr, one, &one);
    assert(!differs && is(ask(7, fsr, two), .3f, -.4f));
    auto later = dlss;
    later.session = 8;
    ask(8, later, one, &one);
    assert(is(ask(9, later, two), .3f, -.4f));
    // BeforeAA the first stage of a frame: nothing has drawn with the wrong pair yet, so nothing does.
    assert(is(ask(10, later, two, &far_two), 0, 0) && differs);
    // A pair that can't be read is not the upscaler's pair.
    auto other = fsr;
    other.session = 9;
    ask(11, other, one, &one);
    assert(is(ask(12, other, {}), 0, 0) && !check.on());
    assert(is(ask(12, other, {}, &one), 0, 0) && differs);
    assert(is(ask(13, other, one), 0, 0));
    // A setting that failed never comes back and never says so again, however many follow. After eight there is no offset at
    // all: a good setting before the eighth is used, and not after it.
    JitterCheck many;
    unsigned said = 0;
    const auto turn = [&](uint64_t frame, const JitterCheck::Setting& s, const JitterCheck::Read& truth) {
        bool now{};
        many.at(frame, s, two, nullptr, now);
        many.at(frame, s, two, &truth, now);
        said += now;
    };
    const JitterCheck::Setting good{1, 2, {0, 1, 0, 0}};
    uint64_t frame = 1;
    for (uint32_t bad = 2; bad < 9; ++bad) turn(frame++, {bad, 2, {0, 1, 0, 0}}, far_two);
    assert(said == 7);
    turn(frame++, good, two);
    assert(is(many.at(frame++, good, two, nullptr, differs), .3f, -.4f) && !differs);
    for (int again = 0; again < 3; ++again)
        for (uint32_t bad = 2; bad < 40; ++bad) turn(frame++, {bad, 2, {0, 1, 0, 0}}, far_two);
    assert(said == 8);
    for (const auto& s : {good, JitterCheck::Setting{2, 2, {0, 1, 0, 0}}, JitterCheck::Setting{50, 3, {0, 0, 1, 0}}}) {
        turn(frame++, s, two);
        assert(is(many.at(frame++, s, two, nullptr, differs), 0, 0) && !many.on() && said == 8);
    }
    std::puts("mesh: this frame's offset moves x right and y down, is used once it matched and dropped when it differs");
}
void replacement() {
    Fake g;
    Recorder r;
    Queue q;
    auto t = target;
    const auto m=triangle();
    const auto a=q.submit(11,m,2), b=q.submit(22,m,1);
    assert(a && b && a!=b && !q.submit(22,m,0,a) && !q.erase(11,b));
    std::vector<unsigned> ids;
    auto run = [&](const Draw& d) {
        g.clear();
        assert(r.record(g,d,t,stock) == Reason::ready && g.order=="DBFE");
        ids.push_back(g.sampled);
        assert(g.chunk.count == 4 && g.chunk.write == g.out + 128);
        assert(g.out[0]==16 && g.out[2]==5 && g.out[8]==14);
        assert(g.out[16]==56 && g.out[18]==7 && g.out[24]==12 && g.out[32]==17 && g.out[64]==1);
        assert(g.out[72]==32 && g.out[74]==9 && g.out[80]==16 && g.out[88]==128 && g.out[96]==120);
        assert(g.out[104]==24 && g.out[106]==13 && g.out[108]==3 && g.out[112]==1);
        auto want = m->geometry->vertices[2];
        want.clip[1] = -want.clip[1];
        assert(!std::memcmp(g.memory,&want,sizeof want));
        uint32_t instance{};
        std::memcpy(&instance,g.out+120,sizeof instance);
        assert(instance==t.output_pixel);  // vkCmdDraw's firstInstance, which mesh.vert reads
    };
    q.each(t.number,run);
    assert((ids==std::vector<unsigned>{71,72}));
    ++t.number;
    t.output_pixel=21845;
    q.each(t.number,[&](const Draw& d){
        if (d.id==a) {
            std::thread update([&]{ assert(q.submit(11,triangle(1),1,a)==a); });
            update.join();
            assert(!d.live && r.record(g,d,t,stock)==Reason::dead);
        }
    });
    q.each(t.number,run);
    assert((ids==std::vector<unsigned>{71,72,73,71}));
    assert(q.erase(11) && q.erase(22) && !q.active());
    unsigned calls = g.read;
    q.each(t.number,run);
    assert(g.read==calls && r.pending());
    r.collect(g,t,drop); assert(!g.freed);
    t.completed=10; r.collect(g,t,drop); assert(g.freed==1 && g.images==2);
    t.completed=11; ++t.number;
    auto wrong=t; ++wrong.backend; r.collect(g,wrong,drop); assert(g.freed==1);
    r.collect(g,t,drop); assert(g.freed==3 && !r.pending()); g.clean();
}
}
int main() {
    idle(); check_inputs(); upright(); this_frames_camera(); frame_offset_check(); faults(); replacement(); final_frame();
    std::puts("mesh: 128 byte draw, 18 failure sites, concurrent replacement, ordered owners and completion passed");
}
