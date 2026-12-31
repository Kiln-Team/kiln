// SPDX-License-Identifier: MIT
// gate: binder localRender (the player's own picture between the world and the UI: the pass description's first image and
// encoding, the local player's drawn position; nothing of it reaches another player)
// The finished picture (kiln.internal.ui.finished, sigdb feature render.finished_frame, since 1.1.1; docs/re/frame-order.md).
//
// render/PostUpscale is the last step on the world's picture and is called once a frame, for every upscaler and for none. The
// frame stages (frame_stages.cpp, Place::finished) call visit() right behind it, for the player's own view only: a photo, a
// second view and a preview never get here. visit() writes two commands of Kiln's into the pass's list, each in the order
// the depth tap keeps (faces_depth.cpp): declare the image, flush, resolve its view, the executor's link, the command.
//  - The first declares the picture as read, the second as written by a compute step. Both uses exist in the game's own frame.
//  - The view comes from the game's texture object each time and is never kept: in HDR the image may be a new one every frame.
// The executor hands each command to execute(), which calls kiln.screen's callback inside the game's command buffer.
//
// The depth comes earlier, with the tap's own command (depth()). Camera and player are taken where the game prepares the
// view of the frame it then records, on that same thread (render.cpp on_frame_ready), so they always fit that frame.
//
// Nothing is linked, read or written while nobody wants it. A fault turns it off for the session, with one line in the log.
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <shared_mutex>

#include "faces.h"
#include "finished_frame.h"
#include "finished_frame_internal.h"
#include "game_functions/world.g.h"
#include "render_math.h"
#include "services/kiln_client.h"
#include "ui.h"
#include "vk_work_gate.h"
#include "work_time.h"

namespace kui::finished_frame {
namespace {

using DepthFn = void(KILN_CALL*)(const KilnFinishedDepth*, void*);
using PictureFn = void(KILN_CALL*)(const KilnFinishedPicture*, void*);
struct Sink {
    DepthFn depth = nullptr;
    PictureFn picture = nullptr;
    void* user = nullptr;
};
std::shared_mutex g_sink_mu;  // shared around a callback, so attach(nullptr) returns once none runs
Sink g_sink;

std::atomic<bool> g_known{false};  // sigdb has the place
std::atomic<bool> g_off{false};    // a fault: off for the session
int64_t g_encoding = 0;            // set before g_known
const KilnClientApi* g_client = nullptr;

std::mutex g_want_mu;  // one want() at a time
std::atomic<uint32_t> g_want{0};
std::atomic<KilnHandle> g_watch{0};
std::atomic<uint64_t> g_drawn{0};

std::mutex g_mu;  // the texts, the place, the ring
char g_why[160] = "";      // why it is off
char g_picture_note[160] = "", g_depth_note[160] = "";  // what the last frame lacked
Place g_place;
struct Step {
    uint32_t seq = 0;
    KilnFinishedPicture picture{};
};
constexpr uint32_t kSteps = 16;  // two a frame, far more than the frames between recording and executing
Step g_steps[kSteps];
uint32_t g_seq = 0;

void note(char (&to)[160], const char* text) {
    std::lock_guard lk(g_mu);
    std::snprintf(to, sizeof to, "%s", text);
}
void stop(const char* why) {
    if (g_off.exchange(true)) return;
    note(g_why, why);
    g_want.store(0);
    faces_depth::effects_wanted(false);
    if (const KilnHandle watch = g_watch.exchange(0)) stages::read(g_owner, watch, nullptr);  // allowed inside a link
    logf(KILN_LOG_ERROR, "render: %s: effects between the world and the HUD are off for this session", why);
}

bool copy_guarded(void* dst, const void* src, size_t n) {
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
template <class T>
bool call_guarded(void(KILN_CALL* fn)(const T*, void*), const T* what, void* user) {
    __try {
        fn(what, user);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The local player where the game draws them: the first WorldTransform of keen::ecs::RenderTransform, as kiln.camera reads it
// (native/services/camera/local.cpp). Another size: not read.
constexpr uint32_t kRenderTransform = 0x3b8476dd;  // FNV-1a-32 of the qualified name
constexpr uint64_t kRenderTransformSize = 176;     // kiln-game-value: kiln.types RenderTransform.transform (checked against the slice's size)
constexpr double kCentre = 1.0;                    // kiln-game-value: not a game value: Kiln measures from 1 m above the feet
struct Slice {
    const void* data;
    uint64_t size;
};
bool component(void* world, uint32_t entity, int64_t (*out)[3]) {
    __try {
        Slice s{nullptr, 0};
        if (!kiln::gate::functions::world::getComponent::call(g_owner, &s, world, kRenderTransform, entity).ok()) return false;
        if (!s.data || s.size != kRenderTransformSize) return false;
        std::memcpy(out, s.data, sizeof *out);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool player_at(int64_t (&out)[3]) {
    KilnClientState st{};
    st.size = sizeof st;
    if (!g_client || g_client->state(&st) != KILN_OK || !(st.flags & KILN_CLIENT_LOCAL_PLAYER) || !st.local_player) return false;
    const auto world = static_cast<uintptr_t>(g_api->world(KILN_WORLD_CLIENT));
    return world && component(reinterpret_cast<void*>(world), st.local_player, &out);
}

// The formats the game's target has: 8 or 10 bits with the UI on the same image, half floats in HDR.
bool format_ok(uint8_t format, bool hdr) {
    if (hdr) return format == VK_FORMAT_R16G16B16A16_SFLOAT;
    return format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
           format == VK_FORMAT_A2R10G10B10_UNORM_PACK32;
}

KilnResult KILN_CALL attach(DepthFn depth, PictureFn picture, void* user) {
    if (!depth != !picture) return KILN_ERR_INVALID_ARGUMENT;
    std::unique_lock lk(g_sink_mu);
    if (picture && g_sink.picture) return KILN_ERR_INVALID_ARGUMENT;
    g_sink = {depth, picture, user};
    return KILN_OK;
}

KilnResult KILN_CALL want(uint32_t bits) {
    bits &= KILN_FINISHED_PICTURE | KILN_FINISHED_DEPTH | KILN_FINISHED_PLAYER;
    std::lock_guard one(g_want_mu);
    char why[160];
    if (bits && (!g_known.load(std::memory_order_acquire) || g_off.load() || !faces_depth::commands_ok(why))) return KILN_ERR_UNAVAILABLE;
    if (bits == g_want.load(std::memory_order_relaxed)) return KILN_OK;
    KilnResult rc = KILN_OK;
    if (bits && !g_watch.load()) {
        faces_depth::want();
        KilnHandle watch = 0;
        rc = stages::watch_finished(&watch);
        g_watch.store(watch);
        if (rc != KILN_OK) bits = 0;
    }
    g_want.store(bits, std::memory_order_release);
    faces_depth::effects_wanted((bits & KILN_FINISHED_DEPTH) != 0);
    if (!bits)
        if (const KilnHandle watch = g_watch.exchange(0)) stages::read(g_owner, watch, nullptr);
    return rc;
}

KilnResult KILN_CALL state(KilnFinishedFrameState* out) {
    if (!out || out->size < sizeof *out) return KILN_ERR_INVALID_ARGUMENT;
    *out = {};
    out->size = sizeof *out;
    out->frame = g_drawn.load(std::memory_order_relaxed);
    if (!g_known.load(std::memory_order_acquire)) {
        std::snprintf(out->reason, sizeof out->reason, "this game version has no known place between the world and the HUD (sigdb feature render.finished_frame is off)");
        return KILN_OK;
    }
    if (g_off.load()) {
        std::lock_guard lk(g_mu);
        std::snprintf(out->reason, sizeof out->reason, "%s", g_why);
        return KILN_OK;
    }
    if (!faces_depth::commands_ok(out->reason)) return KILN_OK;
    if (const KilnHandle watch = g_watch.load()) {
        if (!faces_depth::commands_on(out->reason)) return KILN_OK;
        KilnRenderStages s{};
        s.size = sizeof s;
        if (stages::read(g_owner, watch, &s) == KILN_OK) {
            if (!s.supported) {
                std::snprintf(out->reason, sizeof out->reason, "the link on the game's last picture pass could not be installed");
                return KILN_OK;
            }
            if (!s.available) std::snprintf(out->reason, sizeof out->reason, "%.150s", s.detail);
        }
        if (!*out->reason) {
            std::lock_guard lk(g_mu);
            const bool depth = g_want.load(std::memory_order_relaxed) & KILN_FINISHED_DEPTH;
            std::snprintf(out->reason, sizeof out->reason, "%s", *g_picture_note ? g_picture_note : depth ? g_depth_note : "");
        }
    }
    out->available = 1;
    return KILN_OK;
}

constexpr KilnFinishedFrameApi kTable = {{sizeof(KilnFinishedFrameApi), KILN_FINISHED_FRAME_VERSION}, &attach, &want, &state};

}  // namespace

const void* table() { return &kTable; }

void ready() {
    if (!g_api || !g_api->feature || !g_api->constant) return;
    constexpr char feature[] = "render.finished_frame", encoding[] = "stages/finished.encoding";
    if (!g_api->feature({feature, sizeof feature - 1}) || g_api->constant({encoding, sizeof encoding - 1}, &g_encoding) != KILN_OK ||
        g_encoding <= 0 || g_encoding > 0x400)
        return;
    if (g_api->service) {
        const auto* c = static_cast<const KilnClientApi*>(g_api->service({KILN_CLIENT_SERVICE, sizeof KILN_CLIENT_SERVICE - 1}, 1));
        if (c && c->header.size >= offsetof(KilnClientApi, state) + sizeof c->state) g_client = c;
    }
    g_known.store(true, std::memory_order_release);
}

void shutdown() {
    want(0);
    std::unique_lock lk(g_sink_mu);
    g_sink = {};
}

bool wants_camera() { return (g_want.load(std::memory_order_acquire) & KILN_FINISHED_DEPTH) != 0; }

void camera(const int64_t (&position)[3], const float (&rotation)[4], float fov_y, float aspect) {
    Place p;
    p.number = 1;  // a camera is there; take() puts the frame's number
    p.tan_y = std::tan(fov_y * 0.5f);
    p.tan_x = p.tan_y * aspect;
    int64_t at[3];
    if ((g_want.load(std::memory_order_relaxed) & KILN_FINISHED_PLAYER) && player_at(at)) {
        krender::Camera c{};
        std::memcpy(c.rot, rotation, sizeof c.rot);
        double to[3], out[3];
        for (int i = 0; i < 3; ++i) to[i] = static_cast<double>(at[i] - position[i]) * (1.0 / 4294967296.0);
        to[1] += kCentre;
        krender::to_camera(c, to, out);
        for (int i = 0; i < 3; ++i) p.centre[i] = static_cast<float>(out[i]);
        p.player = true;
    }
    std::lock_guard lk(g_mu);
    g_place = p;
}

void take(bool depth, const char* why, const stages::Frame& f, Place& out) {
    std::lock_guard lk(g_mu);
    const Place p = std::exchange(g_place, Place{});
    if (!depth || !p.number) {
        std::snprintf(g_depth_note, sizeof g_depth_note, "effects with a distance were left out: %.110s",
                      !depth ? why : "the frame's camera is not known");
        return;
    }
    g_depth_note[0] = 0;
    out = p;
    out.number = f.number;
    out.completed = f.completed;
}

void visit(const stages::Frame& f, const stages::Stage& s) {
    if (!(g_want.load(std::memory_order_acquire) & KILN_FINISHED_PICTURE) || g_off.load(std::memory_order_relaxed) || vkwork::gate.stopped()) return;
    char why[160];
    if (!faces_depth::commands_on(why)) return note(g_picture_note, why);
    const work_time::Own time(work_time::Part::pictures);
    uint8_t encoding = 0;
    if (!copy_guarded(&encoding, static_cast<const uint8_t*>(s.description) + g_encoding, sizeof encoding))
        return stop("the finished picture's description could not be read");
    uint8_t handle[16];
    static_assert(sizeof s.colour == sizeof handle);
    std::memcpy(handle, &s.colour, sizeof handle);
    for (const uint32_t step : {KILN_FINISHED_READ, KILN_FINISHED_WRITE}) {
        const KilnResult used = faces_depth::use(s.scope, handle, step == KILN_FINISHED_WRITE);
        if (used == KILN_ERR_REVOKED) return;  // kiln.ui is going
        if (used != KILN_OK) return stop("a fault in the game's own declare or flush of the finished picture");
        VkImageView view = VK_NULL_HANDLE;
        uint32_t w = 0, h = 0;
        uint8_t format = 0;
        if (!faces_depth::texture(handle, &view, &w, &h, &format)) return note(g_picture_note, "the finished picture could not be read");
        if (!w || !h || w > 16384 || h > 16384 || !format_ok(format, encoding != 0)) {
            std::snprintf(why, sizeof why, "the finished picture is not one Kiln draws on (%u x %u, format %u, encoding %u)", w, h, format, encoding);
            return note(g_picture_note, why);
        }
        KilnFinishedPicture p{};
        p.size = sizeof p;
        p.step = step;
        p.frame = f.number;
        p.completed = f.completed;
        p.view = view;
        p.width = w;
        p.height = h;
        p.format = format;
        p.hdr = encoding != 0;
        uint32_t seq, slot;
        {
            std::lock_guard lk(g_mu);
            seq = ++g_seq;
            slot = seq % kSteps;
            g_steps[slot] = {seq, p};
        }
        const KilnResult written = faces_depth::command(s.scope, seq, slot);
        if (written == KILN_ERR_REVOKED) return;
        if (written != KILN_OK) return stop("Kiln's command could not be written behind the finished picture");
    }
    note(g_picture_note, "");
}

void depth(VkCommandBuffer cb, VkImageView view, const kfaces::DepthFrame& d, const Place& p) {
    if (!cb || g_off.load(std::memory_order_relaxed) || !(g_want.load(std::memory_order_acquire) & KILN_FINISHED_DEPTH)) return;
    const auto work = vkwork::gate.enter();
    if (!work) return;
    KilnFinishedDepth out{};
    out.size = sizeof out;
    out.player = p.player;
    out.frame = p.number;
    out.completed = p.completed;
    out.cmd = cb;
    out.view = view;
    out.width = d.render_w;
    out.height = d.render_h;
    out.tex_width = d.tex_w;
    out.tex_height = d.tex_h;
    out.near_plane = d.near_plane;
    out.far_plane = d.far_plane;
    out.jitter[0] = d.jitter_x;
    out.jitter[1] = d.jitter_y;
    out.tan_x = p.tan_x;
    out.tan_y = p.tan_y;
    std::memcpy(out.centre, p.centre, sizeof out.centre);
    bool ok = true;
    {
        std::shared_lock lk(g_sink_mu);
        if (g_sink.depth) ok = call_guarded(g_sink.depth, &out, g_sink.user);
    }
    if (!ok) stop("a fault while recording Kiln's step on the scene depth");
}

void execute(VkCommandBuffer cb, uint32_t seq, uint32_t slot) {
    if (!cb || g_off.load(std::memory_order_relaxed)) return;
    KilnFinishedPicture p;
    {
        std::lock_guard lk(g_mu);
        const Step& s = g_steps[slot % kSteps];
        if (s.seq != seq) return;
        p = s.picture;
    }
    const auto work = vkwork::gate.enter();
    if (!work) return;
    const work_time::Own time(work_time::Part::copies, p.frame);
    p.cmd = cb;
    bool ok = true;
    {
        std::shared_lock lk(g_sink_mu);
        if (g_sink.picture) ok = call_guarded(g_sink.picture, &p, g_sink.user);
    }
    if (!ok) return stop("a fault while recording Kiln's effect on the finished picture");
    if (p.step == KILN_FINISHED_WRITE) g_drawn.store(p.frame, std::memory_order_relaxed);
}

}  // namespace kui::finished_frame
