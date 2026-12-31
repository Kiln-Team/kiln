// SPDX-License-Identifier: MIT
// kiln.screen's table and its present (screen.cpp) with kiln.ui played by this test, on a clock it sets: which of the two places an effect goes
// to, what is asked of kiln.ui for it and when that ends, and what a caller built before 1.1.1 gets. No Vulkan: Pass and WorldPass are stand-ins.
#include "../screen.cpp"

namespace fake {
int checks = 0, failures = 0;
void check(bool ok, const char* what) {
    ++checks;
    if (ok) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}

std::vector<std::string> said;
int logged(const char* part) {
    return static_cast<int>(std::count_if(said.begin(), said.end(), [&](const std::string& l) { return l.find(part) != std::string::npos; }));
}

// the passes
bool pass_off = false, world_off = false;
int prepared = 0, drawn = 0, world_prepared = 0, released = 0, world_gone = 0;
bool may_release = true;
double seen = 0;
kscreen::GpuFrame last{};

// kiln.ui
KilnUiPreOverlayFn present = nullptr;
KilnUiSwapchainGoneFn gone = nullptr;
uint32_t demand = 0;
int wants = 0;
uint32_t bits = 0;
bool available = true, want_ok = true;
void(KILN_CALL* picture)(const KilnFinishedPicture*, void*) = nullptr;
void(KILN_CALL* depth)(const KilnFinishedDepth*, void*) = nullptr;
kscreen::Layers measured;  // by the world's pass in this frame

KilnResult KILN_CALL attach(void(KILN_CALL* d)(const KilnFinishedDepth*, void*), void(KILN_CALL* p)(const KilnFinishedPicture*, void*), void*) {
    depth = d;
    picture = p;
    return KILN_OK;
}
KilnResult KILN_CALL want(uint32_t b) {
    ++wants;
    if (b && !want_ok) return KILN_ERR_UNAVAILABLE;
    bits = b;
    return KILN_OK;
}
KilnResult KILN_CALL state(KilnFinishedFrameState* s) {
    s->available = available;
    std::snprintf(s->reason, sizeof s->reason, "%s", available ? "" : "a reason of kiln.ui's");
    return KILN_OK;
}
const KilnFinishedFrameApi finished = {{sizeof(KilnFinishedFrameApi), 1}, &attach, &want, &state};
bool has_finished = true;
KilnUiApi ui{};
KilnRenderApi render{};
KilnResult KILN_CALL gpu_frames(KilnRenderGpuFrames* f) {
    f->available = 1;
    f->completed = 77;
    return KILN_OK;
}

const void* KILN_CALL service(KilnStr name, uint32_t) {
    const std::string_view n(name.ptr, name.len);
    if (n == KILN_UI_SERVICE) return &ui;
    if (n == KILN_RENDER_SERVICE) return &render;
    if (n == KILN_FINISHED_FRAME_SERVICE && has_finished) return &finished;
    return nullptr;
}

void at(double seconds) { g_test_microseconds = static_cast<long long>(seconds * 1e6); }
// one frame of the game: its finished picture, when it draws a world, and its present
bool frame(double seconds, bool with_world = true) {
    at(seconds);
    if (with_world && bits & KILN_FINISHED_DEPTH) {
        KilnFinishedDepth d{};
        depth(&d, nullptr);
    }
    if (with_world && bits) {
        KilnFinishedPicture p{};
        p.step = KILN_FINISHED_READ;
        picture(&p, nullptr);
    }
    if (!demand) return false;
    KilnUiPreOverlay p{};
    void* out = nullptr;
    return present(&p, &out, nullptr);
}
}  // namespace fake

namespace kscreen {
struct Pass::Impl {};
Pass::Pass(LogFn) {}
Pass::~Pass() = default;
bool Pass::prepare(const KilnUiPreOverlay&, bool) { return ++fake::prepared, true; }
bool Pass::backdrop_ready() const { return false; }
bool Pass::present(const KilnUiPreOverlay&, GpuFrame& f, const BackdropFrame&, void**) { return fake::last = f, ++fake::drawn, true; }
void Pass::gone(void*, void*) {}
bool Pass::release_when_idle() { return true; }
bool Pass::off() const { return fake::pass_off; }
bool Pass::backdrop_off() const { return false; }
PassStatus Pass::status() const {
    PassStatus s;
    s.off = fake::pass_off;
    s.reason = "the pass is off";
    return s;
}
uint32_t Pass::drawn_mode() const { return 0; }
bool Pass::backdrop_stepped_aside() const { return false; }
void Pass::set_backdrop_exposure(bool) {}
void Pass::set_backdrop_smoothing(float) {}

struct WorldPass::Impl {};
WorldPass::WorldPass(LogFn, Clock) {}
WorldPass::~WorldPass() = default;
void WorldPass::prepare(const KilnUiPreOverlay&) { ++fake::world_prepared; }
void WorldPass::depth(const KilnFinishedDepth&, const Mixer& m) { fake::measured = m.distances(); }
void WorldPass::picture(const KilnFinishedPicture&, Mixer& m) {
    fake::seen = now_seconds();
    fake::last = {};
    m.compose_world(fake::seen, std::exchange(fake::measured, {}), fake::last);
}
bool WorldPass::release(uint64_t completed) { return completed == 77 && fake::may_release && ++fake::released; }
void WorldPass::gone(void*) { ++fake::world_gone; }
bool WorldPass::off() const { return fake::world_off; }
double WorldPass::last_picture() const { return fake::seen; }
WorldStatus WorldPass::status() const {
    WorldStatus s;
    s.reason = "the world's pass is off";
    s.frames = 5;
    s.width = 640;
    s.height = 360;
    s.gpu_ms = 0.25f;
    return s;
}
}  // namespace kscreen

int main() {
    using namespace fake;
    KilnApi api{};
    api.size = sizeof api;
    api.abi_version = KILN_ABI_VERSION;
    api.log = [](KilnOwner, int32_t, KilnStr t) { said.emplace_back(t.ptr, t.len); };
    api.side = []() -> uint32_t { return KILN_SIDE_CLIENT; };
    api.service = &service;
    api.path = [](int32_t, char*, size_t, size_t*) -> KilnResult { return KILN_ERR_NOT_FOUND; };
    static const KilnScreenApi* t = nullptr;
    api.register_service = [](KilnOwner, KilnStr, const void* table) -> KilnResult { return t = static_cast<const KilnScreenApi*>(table), KILN_OK; };
    ui.header.size = sizeof ui;
    ui.subscribe_pre_overlay = [](KilnOwner, KilnUiPreOverlayFn f, KilnUiSwapchainGoneFn g, void*, KilnHandle*) -> KilnResult {
        present = f;
        fake::gone = g;
        return KILN_OK;
    };
    ui.set_pre_overlay_demand = [](uint32_t n) { demand = n; };
    ui.add_swapchain_usage = [](uint32_t) {};
    render.header.size = sizeof render;
    render.gpu_frames = &gpu_frames;
    KilnPluginInfo info{};
    at(100);
    check(kiln_plugin_main(&api, 1, &info) == KILN_OK && t && t->header.size == 88, "the service is there");
    info.on_ready(nullptr);

    KilnScreenEffect e = kiln_screen_effect_defaults();
    e.exposure = 1;
    KilnScreenStatus s{};
    s.size = sizeof s;
    {   // as every mod before 1.1.1 plays
        KilnScreenEffect old = e;
        old.size = 100;
        old.place = KILN_SCREEN_PLACE_WORLD;  // behind what it hands over
        const uint32_t h = t->play(2, &old);
        check(h && demand == 1 && frame(100.1) && drawn == 1 && last.count == 1, "an effect as before: drawn at the present");
        KilnScreenStatus was{};
        std::memset(&was, 0x5a, sizeof was);
        was.size = 192;
        check(t->status(&was) == KILN_OK && was.playing == 1 && !*was.reason && was.world_playing == 0x5a5a5a5a && was.size == 192, "a status of the old size: nothing behind it is written");
        t->stop(h, 1);
        for (double at = 100.2; at < 104; at += 0.1) frame(at);
        check(demand == 0, "and nothing is asked for a few seconds later");
        check(wants == 0 && world_prepared == 0 && released == 0, "without an effect in the world kiln.ui is asked for nothing there");
    }
    e.place = KILN_SCREEN_PLACE_WORLD;
    e.fade_out = 1;
    {
        prepared = drawn = 0;
        const uint32_t h = t->play(2, &e);
        check(h && bits == KILN_FINISHED_PICTURE && demand == 1, "in the world: the picture is asked for, and the present");
        check(!frame(110) && last.count == 1 && prepared == 0 && drawn == 0 && world_prepared == 1, "drawn in the game's frame, the present stays the game's");
        check(t->status(&s) == KILN_OK && s.world_available == 1 && s.world_playing == 1 && s.playing == 1 && s.world_frames == 5 && s.world_width == 640 &&
                  s.world_height == 360 && s.world_gpu_ms == 0.25f && !*s.world_reason, "and the status says so");
        KilnScreenEffect got{};
        got.size = sizeof got;
        check(t->effect_of(h, &got) == KILN_OK && got.place == KILN_SCREEN_PLACE_WORLD && got.exposure == 1 && got.fade_out == 1 && got.size == sizeof got, "effect_of reads it back");
        got = {};
        got.size = 100;
        check(t->effect_of(h, &got) == KILN_OK && got.place == 0 && got.exposure == 1 && got.size == 100, "as much as fits");
        got.size = 99;
        check(t->effect_of(h, &got) == KILN_ERR_INVALID_ARGUMENT && t->effect_of(9999, nullptr) == KILN_ERR_INVALID_ARGUMENT, "too small: refused");

        e.place = KILN_SCREEN_PLACE_SCREEN;
        const uint32_t over = t->play(2, &e);
        check(frame(110.1) && drawn == 1 && last.count == 1, "one over everything beside it: both draw");
        t->stop(over, 1);
        e.place = KILN_SCREEN_PLACE_WORLD;

        t->stop(h, 0);
        frame(110.2);
        frame(110.7);
        check(t->is_playing(h) == 1 && last.count == 1, "stopped: it fades");
        frame(111.0, false);
        frame(111.6, false);
        check(t->is_playing(h) == 0, "and ends though the game draws no world meanwhile");
        const uint32_t many = wants;
        frame(112);
        check(bits == KILN_FINISHED_PICTURE && demand == 1 && static_cast<uint32_t>(wants) == many, "for a few seconds all stays as it is");
        may_release = false;
        frame(115.1);
        check(bits == 0 && demand == 1, "then nothing is wanted, but the images still wait for the GPU");
        may_release = true;
        frame(115.2);
        check(released == 1 && demand == 0, "and when they are free the present isn't asked for either");
        const int before = world_prepared;
        frame(116);
        check(world_prepared == before && !frame(117), "nothing runs any more");
    }
    {   // a distance: the depth, and the player's place when it is measured from there, for as long as one needs them
        frame(117.1);
        const uint32_t h = t->play(2, &e);
        check(bits == KILN_FINISHED_PICTURE, "without a distance no depth is asked for");
        KilnScreenEffect d = e;
        d.distance_from = 20;
        d.distance_full = 40;
        d.distance_around = KILN_SCREEN_AROUND_CAMERA;
        const uint32_t camera = t->play(2, &d);
        check(camera && bits == (KILN_FINISHED_PICTURE | KILN_FINISHED_DEPTH), "from the camera: the depth");
        frame(117.2);
        check(last.count == 2 && last.effects[1].shape[2] == 1, "and it is drawn through its distance");
        d.distance_around = KILN_SCREEN_AROUND_PLAYER;
        const uint32_t player = t->play(2, &d);
        const uint32_t all = KILN_FINISHED_PICTURE | KILN_FINISHED_DEPTH | KILN_FINISHED_PLAYER;
        check(player && bits == all, "from the player: the player's place as well");
        const int many = wants;
        for (double at = 117.3; at < 121; at += 0.1) frame(at);
        check(wants == many, "nothing is asked for again while nothing changes");
        t->stop(player, 1);
        t->stop(camera, 1);
        frame(121.1);
        check(bits == all, "they end: for a few seconds all stays as it is");
        for (double at = 121.2; at < 125; at += 0.1) frame(at);
        check(bits == KILN_FINISHED_PICTURE && wants == many + 1 && t->is_playing(h) == 1, "then the picture alone is wanted");
        want_ok = false;
        check(t->play(2, &d) == 0 && t->is_playing(h) == 1 && bits == KILN_FINISHED_PICTURE, "the depth can't be had: that one is refused, the other plays on");
        want_ok = true;
        KilnScreenEffect got{};
        got.size = sizeof got;
        const uint32_t again = t->play(2, &d);
        check(t->effect_of(again, &got) == KILN_OK && got.distance_from == 20 && got.distance_full == 40 && got.distance_sky == 1 && got.distance_around == KILN_SCREEN_AROUND_PLAYER, "and it reads back");
        t->stop_owner(2, 1);
        for (double at = 125; at < 130; at += 0.1) frame(at);
        check(!bits && demand == 0, "at the end nothing is wanted");
    }
    {   // the two places don't depend on each other
        pass_off = true;
        const uint32_t h = t->play(2, &e);
        frame(130);
        check(h && last.count == 1 && demand == 1 && t->is_playing(h) == 1, "the present's pass is off: the world's effect plays on");
        KilnScreenEffect over = e;
        over.place = KILN_SCREEN_PLACE_SCREEN;
        check(t->play(2, &over) == 0, "one over everything is refused then");
        pass_off = false;
        world_off = true;
        const int lines = logged("ended:");
        frame(131.5);
        check(t->is_playing(h) == 0 && logged("ended:") == lines + 1 && logged("the world's pass is off"), "the world's pass fails: its effects end, with one line why");
        check(t->play(2, &e) == 0 && t->play(2, &e) == 0 && logged("no effect can play between") == 1, "a play there is refused, with one line for all of them");
        check(t->status(&s) == KILN_OK && !s.world_available && std::string(s.world_reason) == "the world's pass is off" && s.enabled, "the status has the reason");
        check(t->play(2, &over) != 0, "one over everything plays");
        t->stop_owner(2, 1);
        world_off = false;
    }
    {   // kiln.ui can't
        for (double at = 131.6; at < 135; at += 0.1) frame(at);
        available = false;
        check(t->play(2, &e) == 0 && t->status(&s) == KILN_OK && !s.world_available && std::string(s.world_reason) == "a reason of kiln.ui's", "a game version without the place: refused");
        available = true;
        want_ok = false;
        check(t->play(2, &e) == 0 && g_mixer.count() == 0, "the link can't be made: refused, and it isn't left behind");
        want_ok = true;
        const uint32_t h = t->play(2, &e);
        frame(135);
        available = false;
        frame(136.5);
        check(h && t->is_playing(h) == 0, "it breaks while one plays: that one ends");
        available = true;
        for (double at = 137; at < 142; at += 0.1) frame(at);
        check(demand == 0 && bits == 0, "and nothing is asked for any more");
    }
    {   // the device goes
        fake::gone(nullptr, reinterpret_cast<void*>(1), nullptr);
        check(world_gone == 0, "a new swapchain is nothing to the world's pass");
        fake::gone(nullptr, nullptr, nullptr);
        check(world_gone == 1, "the device's end is");
    }
    {   // a play that is stopped before a present saw it leaves nothing asked for
        t->stop(t->play(2, &e), 1);
        check(bits && demand == 1, "played and stopped at once");
        for (double at = 145; at < 150; at += 0.1) frame(at);
        check(!bits && demand == 0, "the present cleans up behind it");
    }
    std::printf("service: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
