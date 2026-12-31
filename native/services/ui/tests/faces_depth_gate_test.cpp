// SPDX-License-Identifier: MIT
// faces_depth.cpp's two links over a real GameFunctionsCore, with fake game memory and fake game calls.
// What it checks:
//  - The depth command written in PassRecord's link is taken and cancelled in CmdExecute's; the game's own commands
//    still run.
//  - The CmdExecute gate (cmd_window.h).
//  - The executor link's idle drop and its re-subscribe before the next write.
//  - A world stop between a record and its execute (S1 of the 1B review).
//  - A stream the game never executes.
//  - A retiring owner, and a failed write.
//  - Two threads changing the link at once (N1).
//  - World captures (0.2.0-dev.33.x): the colour is declared with its own kind and use and copied at Kiln's command,
//    after the game's commands before the upscaler pass and before those after it (the HUD's); depth and colour share
//    one command, including when upscaling is off. Missing or unsupported inputs fail independently. Also the
//    feature's layout check; a fault in the copy stops the tap and turns world captures off.
//  - Second views (1.0): a pass nobody checked does nothing at all; a checked one feeds only its own textures, with or
//    without an upscaler, before or after the player's own pass, and never a face or an ordinary capture.
//  - Kept game pictures (1.0): without a lease nothing is asked, declared or resolved more than before; with one the
//    images are declared as a compute pass's output before the flush, resolved after it, and given up when no command
//    of theirs reached the game's list.
//  - The finished picture (1.1.1, finished_frame.cpp): its two commands and their order in the game's list, the depth
//    handed over at the tap's own command without a copy, camera and player of that same frame, what a frame lacks, a
//    fault, and nothing at all while nobody wants it.
// Host only (ASan/UBSan): the guarded reads are plain reads here (stubs/windows.h). PassRecord and CmdExecute are driven
// with invoke_for_test (the subscribers without the game's code). CmdExecute's fake stands in for the game's executor.
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "services/game_functions_core.h"

#include "../faces_depth.cpp"
#include "../finished_frame.cpp"
#include "gf_lookup_count.h"

// ---- kiln-ui's globals and faces.cpp's side, as faces_depth.cpp uses them ----
namespace fdt {
int g_error_logs = 0;
std::vector<uint32_t> g_copies;  // the seq of each depth copy recorded (faces.cpp copy_depth)
kfaces::DepthFrame g_last_frame{};
// render_texture.cpp's side (defined after the game below)
bool g_want_world = false;
bool g_world_faults = false;
struct WorldCall {
    size_t ran_before = 0;  // the game's commands run when the copy was recorded
    kui::rtex::WorldSource src;
    kui::rtex::PictureWrites pictures;
};
// scene_picture.cpp's side: the real rules over a fake game that numbers its images.
struct PictureEngine final : kpicture::Engine {
    uint64_t next = 0x100;
    kpicture::Call allocate(uint64_t graph, uint32_t, uint32_t, bool, kpicture::Ref* out) override {
        return *out = {graph, ++next}, kpicture::Call::ok;
    }
    kpicture::Call release(uint64_t, kpicture::Ref*) override { return kpicture::Call::ok; }
} g_picture_engine;
kpicture::Core g_pictures(g_picture_engine);
std::vector<KilnHandle> g_due;     // what the pass being recorded would copy, for view g_due_view
uint64_t g_due_view = 0;
int g_due_asked = 0, g_view_asked = 0;
std::vector<std::string> g_view_no_source;
bool g_second_checked = true;      // secondary_colour agrees that the pass is that view's own
bool g_second_smoothed = false;    // its smoothing wrote another image than the one it read
std::vector<WorldCall> g_world;
std::vector<std::string> g_no_source;
struct SourceState {
    int calls = 0;
    bool feature = false, ok = false;
    std::string why;
} g_source;
}  // namespace fdt
namespace kui {
const KilnApi* g_api = nullptr;
KilnOwner g_owner = 0;
void logf(int level, const char*, ...) {
    if (level == KILN_LOG_ERROR) ++fdt::g_error_logs;
}
namespace faces {
bool copy_depth(VkCommandBuffer, VkImageView view, const kfaces::DepthFrame& frame, uint32_t seq) {
    if (reinterpret_cast<uintptr_t>(view) != 0xD00D) return false;
    fdt::g_copies.push_back(seq);
    fdt::g_last_frame = frame;
    return true;
}
void depth_changed() {}
}  // namespace faces
}  // namespace kui

namespace fdt {

namespace gf = kiln::gate::functions;

int g_fail = 0, g_checks = 0;
void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_fail;
        std::printf("FAIL %s\n", what);
    }
}

constexpr KilnOwner kOwner = 77;

// ---- the gf core's host side ----
struct HookLog {
    std::map<std::string, uintptr_t> symbols;
    std::set<std::string> features;
    std::set<KilnOwner> dead;  // owners kiln-core has marked retiring (their links not yet removed)
    KilnHandle next = 500;
};
kiln::gate::GameFunctionsEnv make_env(HookLog* log) {
    kiln::gate::GameFunctionsEnv e{};
    e.side = KILN_SIDE_CLIENT;
    e.image_base = 0x140000000ull;
    e.image_size = 0x10000000ull;
    e.ctx = log;
    e.resolve_symbol = [](void* ctx, std::string_view name, uintptr_t* out) -> bool {
        auto* l = static_cast<HookLog*>(ctx);
        const auto it = l->symbols.find(std::string(name));
        if (it == l->symbols.end()) return false;
        *out = it->second;
        return true;
    };
    e.feature_on = [](void* ctx, std::string_view cap) -> bool {
        return static_cast<HookLog*>(ctx)->features.count(std::string(cap)) != 0;
    };
    e.owner_alive = [](void* ctx, KilnOwner o) -> bool { return o == 0 || static_cast<HookLog*>(ctx)->dead.count(o) == 0; };
    e.owner_name = [](void*, KilnOwner o) -> std::string { return "owner:" + std::to_string(o); };
    e.owner_is_advanced_mod = [](void*, KilnOwner) -> bool { return false; };
    e.install_entry_hook = [](void* ctx, uint32_t, uintptr_t, uint32_t, uint32_t, bool, KilnTypedFn, void*,
                              KilnHandle* out) -> KilnResult {
        if (out) *out = static_cast<HookLog*>(ctx)->next++;
        return KILN_OK;
    };
    e.install_tap_hook = [](void* ctx, uint32_t, uint32_t, uintptr_t, bool, KilnMidFn, void*, KilnHandle* out) -> KilnResult {
        if (out) *out = static_cast<HookLog*>(ctx)->next++;
        return KILN_OK;
    };
    e.guarded_invoke_sub = [](void*, KilnGameFuncFn fn, KilnGameFuncCall* call, void* user, volatile const bool*) -> bool {
        fn(call, user);
        return true;
    };
    return e;
}

// ---- kiln-core's API for start(): sigdb's constants and the feature ----
std::map<std::string, int64_t> g_consts = {
    {"upscale/client.in.depth", 0x20},       {"upscale/client.in.render", 0x70},      {"upscale/client.in.near", 0x90},
    {"upscale/client.in.far", 0x94},         {"upscale/client.fsr.input_kind", 7},    {"upscale/client.fsr.input_use", 0x8490},
    {"upscale/client.flush.mask_lo", 0xffffffffll}, {"upscale/client.flush.mask_hi", 7}, {"upscale/client.chunk.write", 0x08},
    {"upscale/client.chunk.end", 0x10},      {"upscale/client.chunk.count", 0x18},    {"upscale/client.cmd.type_at", 2},
    {"upscale/client.cmd.last", 0x30},       {"upscale/client.ctx.writer", 0x10},     {"upscale/client.writer.chunk", 0x28},
    {"upscale/client.tex.view", 0x38},       {"upscale/client.tex.width", 0x10},      {"upscale/client.tex.height", 0x14},
    {"upscale/client.tex.format", 0x21},     {"upscale/client.in.color", 0x10},       {"upscale/client.fsr.color_kind", 7},
    {"upscale/client.fsr.color_use", 0x8490}, {"upscale/client.fsr.output_kind", 1},
    {"upscale/client.fsr.output_use", 0x20000000},  {"mesh/input.exposure", 0xa0}};
KilnClientApi g_client_api{};
std::set<std::string> g_features = {"ui.world_faces.depth", "render.capture_world", "render.scene_picture"};
KilnResult KILN_CALL fake_constant(KilnStr n, int64_t* out) {
    const auto it = g_consts.find(std::string(n.ptr, n.len));
    if (it == g_consts.end()) return KILN_ERR_NOT_FOUND;
    *out = it->second;
    return KILN_OK;
}
bool KILN_CALL fake_feature(KilnStr n) { return g_features.count(std::string(n.ptr, n.len)) != 0; }

// ---- the game's memory: the pass context, its writer, the command chunks, the upscaler inputs, the depth texture ----
template <class T>
void put(uint8_t* b, size_t off, T v) {
    std::memcpy(b + off, &v, sizeof v);
}
template <class T>
T get(const uint8_t* b, size_t off) {
    T v{};
    std::memcpy(&v, b + off, sizeof v);
    return v;
}
struct Chunk {
    alignas(16) uint8_t head[0x40]{};  // next +0, write +8, end +0x10, count +0x18
    alignas(16) uint8_t data[0x200]{};
};
struct Game {
    alignas(16) uint8_t ctx[0x40]{};
    alignas(16) uint8_t writer[0x40]{};  // allocator +0, current chunk +0x28
    std::deque<Chunk> chunks;            // stable addresses
    alignas(16) uint8_t state[8]{};
    alignas(16) uint8_t input[0x100]{};
    alignas(16) uint8_t tex[0x80]{};
    alignas(16) uint8_t color[0x80]{};  // the colour input's texture (its handle starts 0xC0)
    alignas(16) uint8_t allocator[8]{};
    bool alloc_fails = false;
    // the kept pictures' images, by the slot in their handle; `depth_id`: the slots that are depth images
    alignas(16) uint8_t picture[0x80]{}, picture_depth[0x80]{};
    std::set<uint64_t> depth_ids;
    std::vector<uint64_t> resolved_pictures;  // each slot resolved, with the flushes before it
    uint32_t resolved_before_flush = 0;
    uint32_t declares = 0, flushes = 0;
    std::vector<std::pair<uint8_t, uint8_t>> declared;  // (the handle's first byte, the kind) of each DeclareUse
    std::vector<uint64_t> declared_use;
    std::vector<uint64_t> declared_id;
    uint64_t flush_mask = 0;
    std::vector<uint8_t> game_ran;  // the types of the commands the game's executor ran
    // the finished picture (its handle starts 0xF0): another view at every resolve, as a swap chain image has
    alignas(16) uint8_t target[0x80]{};
    uint64_t target_views = 0xF000;
    std::string order;  // what Kiln called for it: d(eclare) f(lush) r(esolve)
};
Game g_game;

Chunk* new_chunk(size_t room) {
    Chunk& c = g_game.chunks.emplace_back();
    put<uint8_t*>(c.head, 0x08, c.data);
    put<uint8_t*>(c.head, 0x10, c.data + room);
    return &c;
}
// A frame's command list: a fresh chunk as the writer's current one (room: how many bytes fit).
Chunk* begin_frame(size_t room = sizeof(Chunk::data)) {
    Chunk* c = new_chunk(room);
    put<uint8_t*>(g_game.writer, 0x28, c->head);
    return c;
}
// One of the game's own commands (16 bytes, its type at +2) into the writer's current chunk.
void game_cmd(uint8_t type) {
    uint8_t* chunk = get<uint8_t*>(g_game.writer, 0x28);
    uint8_t* wp = get<uint8_t*>(chunk, 0x08);
    uint8_t cmd[16]{};
    put<uint16_t>(cmd, 0, 16);
    cmd[2] = type;
    std::memcpy(wp, cmd, sizeof cmd);
    put<uint8_t*>(chunk, 0x08, wp + sizeof cmd);
    put<uint64_t>(chunk, 0x18, get<uint64_t>(chunk, 0x18) + 1);
}
const KilnGateFunctionsApi* g_gf = nullptr;
// kiln.gate.functions for depth_gf_api()'s fallback (bind_from); the table is bound throughout, so it is never asked
const void* KILN_CALL fake_service(KilnStr n, uint32_t) {
    if (std::string_view(n.ptr, n.len) == KILN_CLIENT_SERVICE) return &g_client_api;
    if (std::string_view(n.ptr, n.len) != KILN_GATE_FUNCTIONS_SERVICE) return nullptr;
    kiln_test::note_gf_lookup();
    return g_gf;
}
// PassRecord on the game's render thread: the game's command before the upscaler pass, the pass (Kiln's link runs
// after it), the game's command after it.
Chunk* record_frame() {
    Chunk* first = begin_frame();
    game_cmd(0x05);
    gf::render::passRecord::invoke_for_test(g_gf, g_game.ctx, g_game.state, g_game.input);
    game_cmd(0x06);
    return first;
}
// The game's executor over one frame's chunks (following each chunk's next pointer).
void execute(Chunk* first) {
    for (uint8_t* chunk = first->head; chunk; chunk = get<uint8_t*>(chunk, 0)) {
        Chunk* c = nullptr;
        for (auto& k : g_game.chunks)
            if (k.head == chunk) c = &k;
        uint8_t* end = get<uint8_t*>(chunk, 0x08);
        for (uint8_t* cmd = c->data; cmd < end; cmd += get<uint16_t>(cmd, 0))
            gf::render::cmdExecute::invoke_for_test(g_gf, g_game.state, nullptr, reinterpret_cast<void*>(0xCB), cmd);
    }
}
uint32_t kiln_cmds(Chunk* first, uint8_t type = kfaces::kTapType) {
    uint32_t n = 0;
    for (uint8_t* chunk = first->head; chunk; chunk = get<uint8_t*>(chunk, 0)) {
        Chunk* c = nullptr;
        for (auto& k : g_game.chunks)
            if (k.head == chunk) c = &k;
        uint8_t* end = get<uint8_t*>(chunk, 0x08);
        for (uint8_t* cmd = c->data; cmd < end; cmd += get<uint16_t>(cmd, 0)) n += cmd[2] == type;
    }
    return n;
}
uint32_t subs(uint32_t stable_id) {
    KilnGameFuncInfo info{};
    info.size = sizeof info;
    return g_gf->info(stable_id, &info) == KILN_OK ? info.subscriber_count : 999;
}
uint32_t exec_subs() { return subs(gf::render::cmdExecute::kStableId); }
size_t ran(uint8_t type) {
    size_t n = 0;
    for (uint8_t t : g_game.game_ran) n += t == type;
    return n;
}

void setup_game() {
    put<uint8_t*>(g_game.ctx, 0x10, g_game.writer);
    put<void*>(g_game.writer, 0, g_game.allocator);
    g_game.state[0] = 1;  // FSR 3
    for (int i = 0; i < 16; ++i) g_game.input[0x20 + i] = static_cast<uint8_t>(0xA0 + i);
    put<uint32_t>(g_game.input, 0x70, 1280);
    put<uint32_t>(g_game.input, 0x74, 720);
    put<float>(g_game.input, 0x90, 0.1f);
    put<float>(g_game.input, 0x94, 1000.0f);
    put<uint64_t>(g_game.tex, 0x38, 0xD00D);
    put<uint32_t>(g_game.tex, 0x10, 1920);
    put<uint32_t>(g_game.tex, 0x14, 1080);
    g_game.tex[0x21] = static_cast<uint8_t>(VK_FORMAT_R32_SFLOAT);
    for (int i = 0; i < 16; ++i) g_game.input[0x10 + i] = static_cast<uint8_t>(0xC0 + i);
    put<uint64_t>(g_game.color, 0x38, 0xC010);
    put<uint32_t>(g_game.color, 0x10, 1920);
    put<uint32_t>(g_game.color, 0x14, 1080);
    g_game.color[0x21] = static_cast<uint8_t>(VK_FORMAT_R16G16B16A16_SFLOAT);
    put<float>(g_game.input, 0xa0, 0.75f);
    put<uint64_t>(g_game.picture, 0x38, 0x71C);
    put<uint32_t>(g_game.picture, 0x10, 640);
    put<uint32_t>(g_game.picture, 0x14, 360);
    g_game.picture[0x21] = static_cast<uint8_t>(VK_FORMAT_R8G8B8A8_UNORM);
    std::memcpy(g_game.picture_depth, g_game.picture, sizeof g_game.picture);
    put<uint64_t>(g_game.picture_depth, 0x38, 0x71D);
    g_game.picture_depth[0x21] = static_cast<uint8_t>(VK_FORMAT_R32_SFLOAT);
}
uint64_t colour_graph() { return get<uint64_t>(g_game.input, 0x10); }
uint64_t colour_id() { return get<uint64_t>(g_game.input, 0x18); }
void clear_pass() {
    g_game.declared.clear();
    g_game.declared_use.clear();
    g_game.declared_id.clear();
    g_game.resolved_pictures.clear();
    g_game.resolved_before_flush = g_game.flushes = 0;
    g_game.game_ran.clear();
    g_world.clear();
    g_copies.clear();
    g_no_source.clear();
    g_view_no_source.clear();
    g_due_asked = g_view_asked = 0;
}
// One PassRecord inside a view's call, as frame_stages.cpp leaves it for the link.
Chunk* record_view(kui::stages::Kind kind, uint64_t view, uint64_t frame, uint64_t graph) {
    kui::stages::Borrow scope(kind);
    scope.frame.view = view;
    scope.frame.number = frame;
    scope.frame.graph = graph;
    scope.frame.session = 19;
    return record_frame();
}

// A second view's pass while faces, surfaces and ordinary captures want this frame's pictures. This part uses only what
// the tap had before second views, so it also runs against the code before them (there it fails).
void unchecked_second_view() {
    kui::faces_depth::wanted(true);
    kui::faces_depth::surfaces_wanted(true);
    g_want_world = true;
    g_world.clear();
    g_copies.clear();
    g_no_source.clear();
    const uint32_t declares = g_game.declares;
    Chunk* c{};
    {
        kui::stages::Borrow scope(kui::stages::Kind::secondary);
        c = record_frame();
        check(!kiln_cmds(c) && g_game.declares == declares, "second view nobody checked: nothing declared, no command");
        g_game.state[0] = 0;
        c = record_frame();
        g_game.state[0] = 1;
        check(!kiln_cmds(c) && g_no_source.empty(), "second view without an upscaler: the player's captures are not refused");
    }
    c = record_frame();
    execute(c);
    check(g_world.size() == 1 && g_copies.size() == 1, "the player's own pass still feeds the face and the capture");
    kui::faces_depth::wanted(false);
    kui::faces_depth::surfaces_wanted(false);
    g_want_world = false;
}

void second_view_cases() {
    using kui::stages::Kind;
    unchecked_second_view();
    const uint64_t graph = colour_graph();
    // V1. A checked second view with a texture of its own: one command, its colour, its number; no depth copy although a
    //     face wants one, and the mode without an upscaler changes nothing.
    kui::faces_depth::wanted(true);
    for (uint8_t mode : {uint8_t{1}, uint8_t{0}}) {
        clear_pass();
        g_game.state[0] = mode;
        g_due_view = 5;
        Chunk* c = record_view(Kind::secondary, 5, 40, graph);
        g_game.state[0] = 1;
        check(kiln_cmds(c) == 1 && g_game.declared.size() == 1 && g_game.declared[0].first == 0xC0, "second view: only its colour declared");
        execute(c);
        check(g_world.size() == 1 && g_world[0].src.second == 5 && g_world[0].src.render_w == 1280 && g_copies.empty() &&
                  g_no_source.empty() && g_view_no_source.empty(),
              "second view: its own picture with its number, no depth for faces");
    }
    // V2. Its smoothing wrote another image: that one, all of it.
    clear_pass();
    g_second_smoothed = true;
    Chunk* c = record_view(Kind::secondary, 5, 41, graph);
    execute(c);
    check(g_world.size() == 1 && g_world[0].src.render_w == 1920 && g_world[0].src.render_h == 1080,
          "second view with smoothing: the finished image, its whole size");
    g_second_smoothed = false;
    // V3. No texture takes the view, or the pass is not the view's own: nothing, and only that view hears why.
    clear_pass();
    c = record_view(Kind::secondary, 6, 42, graph);
    check(!kiln_cmds(c) && g_game.declared.empty() && g_view_asked == 1, "a second view nobody shows costs one question");
    g_second_checked = false;
    c = record_view(Kind::secondary, 5, 43, graph);
    check(!kiln_cmds(c) && g_view_no_source.size() == 1 && g_no_source.empty(), "another pass inside the call: refused for that view alone");
    g_second_checked = true;
    // V4. Both views in one frame, in either order, with other sizes: each picture is its own.
    g_want_world = true;
    kui::faces_depth::wanted(false);
    for (int second_first = 0; second_first < 2; ++second_first) {
        clear_pass();
        Chunk *a{}, *b{};
        const auto own = [&] { a = record_view(Kind::primary, 0, 44, graph); };
        const auto other = [&] {
            put<uint32_t>(g_game.input, 0x70, 320);
            put<uint32_t>(g_game.input, 0x74, 180);
            b = record_view(Kind::secondary, 5, 44, graph);
            put<uint32_t>(g_game.input, 0x70, 1280);
            put<uint32_t>(g_game.input, 0x74, 720);
        };
        if (second_first) other(), own();
        else own(), other();
        execute(second_first ? b : a);
        execute(second_first ? a : b);
        const auto& first = g_world.at(second_first), & second = g_world.at(1 - second_first);
        check(g_world.size() == 2 && !first.src.second && first.src.render_w == 1280 && second.src.second == 5 && second.src.render_w == 320,
              second_first ? "second view first: each command carries its own picture" : "own view first: each command carries its own picture");
    }
    g_want_world = false;
}

void kept_picture_cases() {
    using kui::stages::Kind;
    const uint64_t graph = colour_graph();
    // K0. No consumer. A capture every frame: the tap asks, declares, resolves and writes what it did before.
    g_want_world = true;
    g_due_view = 0;
    g_due = {1};
    clear_pass();
    const uint32_t before = g_picture_engine.next;
    Chunk* c = record_view(Kind::primary, 0, 50, graph);
    execute(c);
    check(!g_due_asked && g_game.declared.size() == 1 && g_game.flushes == 1 && g_game.resolved_pictures.empty() &&
              g_world.size() == 1 && !g_world[0].pictures.count && g_picture_engine.next == before,
          "no consumer: no question, no further declaration, no image");
    // K1. One texture shown by a mesh, with its depth.
    const auto lease = g_pictures.bind(kOwner, 1, 640, 360, true);
    g_pictures.pump(graph, 51, 49);
    g_pictures.pump(graph, 51, 49);
    g_game.depth_ids = {g_picture_engine.next};
    clear_pass();
    c = record_view(Kind::primary, 0, 51, graph);
    check(kiln_cmds(c) == 1 && g_game.declared.size() == 4 && g_game.flushes == 1, "kept picture: colour, scene depth and both images declared, one flush");
    check(g_game.declared.size() == 4 && g_game.declared[0].second == 7 && g_game.declared[1].first == 0xA0 && g_game.declared[1].second == 7 &&
              g_game.declared[2].second == 1 && g_game.declared[3].second == 1 && g_game.declared_use[2] == 0x20000000 &&
              g_game.declared_use[3] == 0x20000000 && g_game.declared_id[3] == g_picture_engine.next,
          "kept picture: the images are declared as a compute pass's output");
    check(g_game.resolved_pictures.size() == 2 && !g_game.resolved_before_flush, "kept picture: the views are resolved after the flush");
    execute(c);
    const auto& w = g_world.at(0).pictures;
    check(w.count == 1 && w.frame == 51 && reinterpret_cast<uintptr_t>(w.items[0].color) == 0x71C &&
              reinterpret_cast<uintptr_t>(w.items[0].depth) == 0x71D && reinterpret_cast<uintptr_t>(w.depth) == 0xD00D &&
              w.items[0].width == 640 && w.items[0].height == 360 && w.depth_w == 1920,
          "kept picture: the command carries the images, the frame and the size used");
    g_pictures.executed(w.items[0].serial);
    g_pictures.pump(graph, 52, 51);
    g_game.depth_ids.insert(g_picture_engine.next);
    kpicture::Shown shown;
    check(g_pictures.sample(lease, graph, 52, &shown, nullptr) && shown.picture.frame == 51 && shown.picture.exposure == 0.75f &&
              shown.picture.session == 19 && shown.picture.depth,
          "kept picture: its frame, session, exposure and depth stay with it");
    // K2. A pass outside a known frame, or of another graphics device: the ordinary capture goes on alone.
    for (int other = 0; other < 2; ++other) {
        clear_pass();
        c = other ? record_view(Kind::primary, 0, 52, graph + 8) : record_frame();
        execute(c);
        check(g_game.declared.size() == 1 && g_world.size() == 1 && !g_world[0].pictures.count && g_pictures.counts().made == 1,
              other ? "another device's pass: no kept picture" : "no known frame: no kept picture");
    }
    // K3. The image cannot be written as expected: that picture is given up, the capture goes on.
    clear_pass();
    g_game.picture[0x21] = static_cast<uint8_t>(VK_FORMAT_R16G16B16A16_SFLOAT);
    c = record_view(Kind::primary, 0, 53, graph);
    g_game.picture[0x21] = static_cast<uint8_t>(VK_FORMAT_R8G8B8A8_UNORM);
    execute(c);
    check(g_world.size() == 1 && !g_world[0].pictures.count && g_pictures.counts().made == 1, "an image of another format: given up, the capture stays");
    // K4. A scene depth of another size than the colour: the colour alone.
    clear_pass();
    put<uint32_t>(g_game.tex, 0x10, 640);
    c = record_view(Kind::primary, 0, 54, graph);
    put<uint32_t>(g_game.tex, 0x10, 1920);
    execute(c);
    check(g_world.size() == 1 && g_world[0].pictures.count == 1 && !g_world[0].pictures.items[0].depth && !g_world[0].pictures.depth,
          "no matched depth: the colour is kept without one");
    // K5. The second view's picture goes to its own texture with its number.
    g_pictures.pump(graph, 55, 54);
    g_due_view = 5;
    clear_pass();
    c = record_view(Kind::secondary, 5, 55, graph);
    execute(c);
    check(g_world.size() == 1 && g_world[0].pictures.count == 1 && g_world[0].src.second == 5, "second view: kept as well");
    g_due_view = 0;
    // K6. The mod goes between the record and the execute: the command still names an image that lives, and later passes
    //     ask nothing.
    g_pictures.pump(graph, 56, 55);
    clear_pass();
    c = record_view(Kind::primary, 0, 56, graph);
    g_pictures.retire(kOwner);
    g_pictures.pump(graph, 57, 54);
    check(g_pictures.counts().dying == 4, "gone while queued: both pairs wait for the GPU");
    execute(c);
    g_pictures.pump(graph, 58, 56);
    check(!g_pictures.counts().dying && !g_pictures.busy(), "gone while queued: given back after that frame");
    clear_pass();
    record_view(Kind::primary, 0, 58, graph);
    check(!g_due_asked && g_game.declared.size() == 1, "after the last one: as before the first");
    g_want_world = false;
}
// ---- the finished picture ----
int g_finished_watches = 0, g_finished_ends = 0;  // frame_stages.cpp's side
bool g_finished_supported = true;
struct FinishedCall {
    char what = 0;          // 'd'epth, 'r'ead, 'w'rite
    size_t ran_before = 0;  // the game's commands run before it
    KilnFinishedDepth depth{};
    KilnFinishedPicture picture{};
};
std::vector<FinishedCall> g_finished;
bool g_finished_throws = false;
void KILN_CALL finished_depth(const KilnFinishedDepth* d, void* user) {
    check(user == &g_finished && d->size == sizeof *d && d->cmd == reinterpret_cast<void*>(0xCB), "the depth callback gets its record");
    g_finished.push_back({'d', g_game.game_ran.size(), *d, {}});
}
void KILN_CALL finished_picture(const KilnFinishedPicture* p, void* user) {
    if (g_finished_throws) throw 1;
    check(user == &g_finished && p->size == sizeof *p && p->cmd == reinterpret_cast<void*>(0xCB), "the picture callback gets its record");
    g_finished.push_back({p->step == KILN_FINISHED_READ ? 'r' : 'w', g_game.game_ran.size(), {}, *p});
}
std::string finished_calls() {
    std::string out;
    for (const auto& c : g_finished) out += c.what;
    return out;
}
alignas(16) uint8_t g_upscale[0x100]{};  // the last picture pass's description: its target +0, its encoding +0x50
// One whole frame of the player's: the depth tap's pass, the pass that finishes the picture (0x06 before Kiln's commands),
// then the UI's (0x07).
Chunk* record_finished(uint64_t number, kui::stages::Kind kind = kui::stages::Kind::primary) {
    kui::stages::Borrow scope(kind);
    scope.frame.kind = kind;
    scope.frame.number = number;
    scope.frame.completed = number - 2;
    scope.frame.graph = colour_graph();
    Chunk* first = record_frame();
    if (kind == kui::stages::Kind::primary) {  // the stages hand over no other view
        kui::stages::Stage s{kui::stages::finished, kui::stages::Place::finished, g_game.ctx, nullptr, g_upscale, {}};
        std::memcpy(&s.colour, g_upscale, sizeof s.colour);
        kui::finished_frame::visit(scope.frame, s);
    }
    game_cmd(0x07);
    return first;
}
void clear_finished() {
    clear_pass();
    g_finished.clear();
    g_game.order.clear();
}
const KilnFinishedFrameApi& finished_api() { return *static_cast<const KilnFinishedFrameApi*>(kui::finished_frame::table()); }
std::string finished_reason(bool available) {
    KilnFinishedFrameState st{};
    st.size = sizeof st;
    check(finished_api().state(&st) == KILN_OK && st.available == (available ? 1u : 0u), "the finished picture says whether it can run");
    return st.reason;
}

void finished_cases(HookLog& log) {
    using kui::stages::Kind;
    namespace ff = kui::finished_frame;
    const auto& api = finished_api();
    // a fresh session of the tap, as in world_cases
    g_on.store(true);
    {
        std::lock_guard lk(g_mu);
        g_state.faulted = false;
    }
    kui::faces_depth::start(kui::g_api, kOwner);
    for (uint64_t i = 0; i <= kui::CmdWindow::kWindow; ++i) record_frame();
    std::memset(g_upscale, 0xF0, 16);
    put<uint32_t>(g_game.target, 0x10, 3440);
    put<uint32_t>(g_game.target, 0x14, 1440);
    g_game.target[0x21] = static_cast<uint8_t>(VK_FORMAT_B8G8R8A8_UNORM);

    // P0. A build without the place: said, nothing linked.
    ff::ready();
    check(finished_reason(false).find("render.finished_frame") != std::string::npos && api.want(KILN_FINISHED_PICTURE) == KILN_ERR_UNAVAILABLE &&
              !g_finished_watches,
          "no sigdb feature: unavailable with the reason, nothing watched");
    g_features.insert("render.finished_frame");
    g_consts["stages/finished.encoding"] = 0x50;
    ff::ready();
    check(finished_reason(true).empty(), "the place is known: it can run");
    check(api.attach(&finished_depth, nullptr, nullptr) == KILN_ERR_INVALID_ARGUMENT && api.attach(&finished_depth, &finished_picture, &g_finished) == KILN_OK &&
              api.attach(&finished_depth, &finished_picture, nullptr) == KILN_ERR_INVALID_ARGUMENT,
          "one consumer, with both callbacks");

    // P1. Nobody wants it (a player without such a mod): no link, no question, no call of the game's, no command.
    clear_finished();
    const uint32_t declares = g_game.declares;
    Chunk* c = record_finished(100);
    check(!g_finished_watches && !exec_subs() && !ff::wants_camera() && g_game.declares == declares && g_game.order.empty() && !kiln_cmds(c) &&
              !kiln_cmds(c, kfaces::kFinishedType),
          "nobody wants it: no link, no call of the game's, no command");

    // P2. The picture alone. Two commands behind the pass, before the UI's; the depth isn't touched.
    check(api.want(KILN_FINISHED_PICTURE) == KILN_OK && api.want(KILN_FINISHED_PICTURE) == KILN_OK && g_finished_watches == 1 && !ff::wants_camera(),
          "wanted: one watch, no camera");
    c = record_finished(101);
    check(g_game.order == "dfrdfr", "declare, flush, resolve, for each of the two steps");
    check(g_game.declared.size() == 2 && g_game.declared[0] == std::pair<uint8_t, uint8_t>(0xF0, 7) && g_game.declared_use[0] == 0x8490 &&
              g_game.declared[1] == std::pair<uint8_t, uint8_t>(0xF0, 1) && g_game.declared_use[1] == 0x20000000 && g_game.flush_mask == 0x7ffffffffull,
          "the target is declared as read by a compute step, then as written by one");
    check(!kiln_cmds(c) && kiln_cmds(c, kfaces::kFinishedType) == 2 && exec_subs() == 1, "two commands of its own, none for the depth");
    execute(c);
    check(finished_calls() == "rw" && g_finished[0].ran_before == 2 && g_finished[1].ran_before == 2 && !ran(kfaces::kFinishedType) && ran(0x07) == 1,
          "both run behind the game's picture and before its UI, and the game never sees them");
    {
        const auto &r = g_finished.at(0).picture, &w = g_finished.at(1).picture;
        check(r.frame == 101 && r.completed == 99 && w.frame == 101 && r.width == 3440 && r.height == 1440 &&
                  r.format == VK_FORMAT_B8G8R8A8_UNORM && !r.hdr && r.view != w.view && r.view && w.view,
              "frame, size and format; each step gets the view resolved after its own flush");
        KilnFinishedFrameState st{};
        st.size = sizeof st;
        check(api.state(&st) == KILN_OK && st.frame == 101 && !*st.reason, "the state names the last frame");
    }

    // P3. With the depth and the player. The tap's one command hands the depth over; nothing is copied for faces.
    const int64_t metre = int64_t{1} << 32;
    const float half = std::sqrt(0.5f);
    const int64_t eye[3] = {1000 * metre, 50 * metre, -300 * metre};
    const float right[4] = {0, half, 0, half};  // the camera looks along +x
    check(api.want(KILN_FINISHED_PICTURE | KILN_FINISHED_DEPTH | KILN_FINISHED_PLAYER) == KILN_OK && g_finished_watches == 1 && ff::wants_camera(),
          "more is wanted: the same watch, and the camera");
    ff::camera(eye, right, 1.5707964f, 2.0f);
    g_game.input[8] = 1;
    put<float>(g_game.input, 0, -0.25f);
    put<float>(g_game.input, 4, 0.125f);
    clear_finished();
    c = record_finished(102);
    g_game.input[8] = 0;
    check(kiln_cmds(c) == 1 && kiln_cmds(c, kfaces::kFinishedType) == 2 && g_game.declared.size() == 3 && g_game.declared[0].first == 0xA0,
          "with a distance: the depth is declared at the tap");
    ff::camera(eye, right, 0.5f, 1.0f);  // the next frame's camera, before this one runs
    execute(c);
    check(finished_calls() == "drw" && g_finished[0].ran_before == 1 && g_copies.empty(), "the depth comes first, before the upscaler, without a copy");
    {
        const auto& d = g_finished.at(0).depth;
        check(d.frame == 102 && d.completed == 100 && d.view == reinterpret_cast<void*>(0xD00D) && d.width == 1280 && d.height == 720 &&
                  d.tex_width == 1920 && d.tex_height == 1080 && d.near_plane == 0.1f && d.far_plane == 1000.0f && d.jitter[0] == -0.25f && d.jitter[1] == 0.125f,
              "the depth's sizes, planes and jitter");
        check(std::fabs(d.tan_y - 1) < 1e-5f && std::fabs(d.tan_x - 2) < 1e-5f, "the camera of the frame that was recorded, not the next one's");
        // the player stands 4 m east and 2 m south of the camera, feet 3 m below it: 4 m ahead, 2 m to the right, 2 m down
        check(d.player == 1 && std::fabs(d.centre[0] - 2) < 1e-4f && std::fabs(d.centre[1] + 2) < 1e-4f && std::fabs(d.centre[2] - 4) < 1e-4f,
              "the player's centre, 1 m above the feet, as the camera sees it");
    }
    // a batch wants the depth in the same frame: one command, both get it
    kui::faces_depth::wanted(true);
    ff::camera(eye, right, 1, 1);
    clear_finished();
    c = record_finished(103);
    execute(c);
    check(kiln_cmds(c) == 1 && finished_calls() == "drw" && g_copies.size() == 1, "a batch and an effect share the tap's command");
    kui::faces_depth::wanted(false);

    // P4. What a frame can lack: its camera, its depth, the player. The picture's two steps still come.
    clear_finished();
    c = record_finished(104);
    execute(c);
    check(finished_calls() == "rw" && !kiln_cmds(c) && finished_reason(true).find("camera") != std::string::npos,
          "a frame without its camera: no depth, and the reason");
    ff::camera(eye, right, 1, 1);
    g_game.tex[0x21] = VK_FORMAT_UNDEFINED;
    clear_finished();
    execute(record_finished(105));
    g_game.tex[0x21] = VK_FORMAT_R32_SFLOAT;
    check(finished_calls() == "rw" && finished_reason(true).find("distance") != std::string::npos, "no depth for the frame: the same");
    clear_finished();
    execute(record_finished(106));
    check(finished_calls() == "rw", "a camera is spent by the frame it was for");
    g_client_api.state = [](KilnClientState* st) -> KilnResult { return st->flags = 0, KILN_OK; };
    ff::camera(eye, right, 1, 1);
    clear_finished();
    execute(record_finished(107));
    check(finished_calls() == "drw" && !g_finished[0].depth.player && !g_finished[0].depth.centre[2] && finished_reason(true).empty(),
          "no player: the camera is the centre");

    // P5. No other view: a photo, a second view and a preview declare nothing.
    for (const Kind kind : {Kind::photo, Kind::secondary, Kind::preview, Kind::unknown}) {
        ff::camera(eye, right, 1, 1);
        clear_finished();
        c = record_finished(108, kind);
        execute(c);
        check(!kiln_cmds(c) && !kiln_cmds(c, kfaces::kFinishedType) && g_game.declared.empty() && g_finished.empty(), "another view: nothing");
    }

    // P6. The encodings and the formats.
    check(api.want(KILN_FINISHED_PICTURE) == KILN_OK && !ff::wants_camera(), "the last distance went: no camera any more");
    for (const uint8_t encoding : {uint8_t{1}, uint8_t{2}}) {
        g_upscale[0x50] = encoding;
        g_game.target[0x21] = static_cast<uint8_t>(VK_FORMAT_R16G16B16A16_SFLOAT);
        clear_finished();
        execute(record_finished(110));
        check(finished_calls() == "rw" && g_finished[0].picture.hdr == 1 && g_finished[0].picture.format == VK_FORMAT_R16G16B16A16_SFLOAT, "HDR is told apart");
        g_game.target[0x21] = static_cast<uint8_t>(VK_FORMAT_B8G8R8A8_UNORM);
        clear_finished();
        c = record_finished(111);
        check(!kiln_cmds(c, kfaces::kFinishedType) && finished_reason(true).find("format") != std::string::npos, "8 bits said to be HDR: left alone, and said");
        execute(c);
    }
    g_upscale[0x50] = 0;

    // P7. A command run again late, when its place in the ring holds another frame's.
    clear_finished();
    Chunk* old = record_finished(120);
    for (int i = 0; i < 8; ++i) c = record_finished(121 + i);
    execute(old);
    check(g_finished.empty() && !ran(kfaces::kFinishedType), "an overwritten step is taken and draws nothing");
    execute(c);
    check(finished_calls() == "rw" && g_finished[0].picture.frame == 128, "the newest one draws");

    // P8. The last effect ends between recording and execution: the commands are still taken, then everything goes.
    clear_finished();
    c = record_finished(130);
    check(api.want(0) == KILN_OK && g_finished_ends == 1, "nobody wants it any more: the watch ends");
    check(api.attach(nullptr, nullptr, nullptr) == KILN_OK, "the consumer goes");
    execute(c);
    check(g_finished.empty() && !ran(kfaces::kFinishedType), "what was recorded is taken and draws nothing");
    clear_finished();
    for (uint64_t i = 0; i <= kui::CmdWindow::kWindow; ++i) c = record_finished(131 + i);
    check(!exec_subs() && g_game.order.empty() && !kiln_cmds(c, kfaces::kFinishedType), "then the executor's link goes and nothing is called");
    check(api.attach(&finished_depth, &finished_picture, &g_finished) == KILN_OK, "a consumer can come again");

    // P9. The stages could not link.
    g_finished_supported = false;
    check(api.want(KILN_FINISHED_PICTURE) == KILN_OK && finished_reason(false).find("link") != std::string::npos, "no link on the pass: unavailable with the reason");
    g_finished_supported = true;

    // P10. kiln.ui is going: no command, no error.
    const int errors = g_error_logs;
    log.dead.insert(kOwner);
    c = record_finished(140);
    log.dead.erase(kOwner);
    check(!kiln_cmds(c, kfaces::kFinishedType) && g_error_logs == errors && finished_reason(true).empty(), "a retiring owner: no command, no fault");

    // P11. A fault in the consumer: off for the session, said once; the game's commands go on.
    clear_finished();
    g_finished_throws = true;
    c = record_finished(141);
    execute(c);
    g_finished_throws = false;
    check(g_error_logs == errors + 1 && !ran(kfaces::kFinishedType) && ran(0x07) == 1, "a fault while drawing: one line, the frame goes on");
    check(finished_reason(false).find("fault") != std::string::npos && api.want(KILN_FINISHED_PICTURE) == KILN_ERR_UNAVAILABLE, "it stays off, and says why");
    clear_finished();
    c = record_finished(142);
    execute(c);
    check(g_finished.empty() && g_game.order.empty() && g_error_logs == errors + 1, "nothing is asked of the game any more");

    // P12. The game has no room for the command.
    ff::g_off.store(false);
    check(api.want(KILN_FINISHED_PICTURE) == KILN_OK, "(a new session)");
    for (uint64_t i = 0; i <= kui::CmdWindow::kWindow; ++i) record_frame();
    begin_frame(16);
    g_game.alloc_fails = true;
    {
        kui::stages::Borrow scope(Kind::primary);
        scope.frame.number = 150;
        kui::stages::Stage s{kui::stages::finished, kui::stages::Place::finished, g_game.ctx, nullptr, g_upscale, {}};
        std::memcpy(&s.colour, g_upscale, sizeof s.colour);
        ff::visit(scope.frame, s);
    }
    g_game.alloc_fails = false;
    check(finished_reason(false).find("command") != std::string::npos && g_error_logs == errors + 2, "no room for the command: off, said once");
    ff::g_off.store(false);
    ff::shutdown();
    for (uint64_t i = 0; i <= kui::CmdWindow::kWindow; ++i) record_frame();
}
// The command cannot be written: nothing of it may look like a picture later. Stops the tap for good, so it runs last.
void lost_picture_command() {
    const uint64_t graph = colour_graph();
    g_on.store(true);
    {
        std::lock_guard lk(g_mu);
        g_state.faulted = false;
    }
    kui::faces_depth::start(kui::g_api, kOwner);
    g_want_world = true;
    g_due = {2};
    g_due_view = 0;
    const auto lease = g_pictures.bind(kOwner + 1, 2, 640, 360, false);
    g_pictures.pump(graph, 60, 58);
    begin_frame(16);
    g_game.alloc_fails = true;
    {
        kui::stages::Borrow scope(kui::stages::Kind::primary);
        scope.frame.number = 60;
        scope.frame.graph = graph;
        gf::render::passRecord::invoke_for_test(g_gf, g_game.ctx, g_game.state, g_game.input);
    }
    g_game.alloc_fails = false;
    check(kui::faces_depth::state().faulted && !g_pictures.counts().made, "a command that was not written leaves no picture");
    g_pictures.unbind(lease);
    g_want_world = false;
}

// World captures on the tap (after case 9 the tap is stopped: these run on a fresh start of the same links).
void world_cases() {
    // a fresh session of the tap: the links stay in (want() installed them once); start() checks the layout again
    g_on.store(true);
    {
        std::lock_guard lk(g_mu);
        g_state.faulted = false;
    }
    kui::faces_depth::wanted(false);
    kui::faces_depth::surfaces_wanted(false);
    for (uint64_t i = 0; i <= kui::CmdWindow::kWindow; ++i) record_frame();

    // W1. Only a world capture due: one command; the colour declared (handle 0xC0) with the FSR branch's kind and use;
    //     no depth declared or copied; the copy recorded at Kiln's command: after the game's command before the pass
    //     (0x05) and before the one after it (0x06, the HUD's place).
    g_want_world = true;
    g_game.declared.clear();
    g_game.declared_use.clear();
    g_game.game_ran.clear();
    g_copies.clear();
    g_world.clear();
    Chunk* w1 = record_frame();
    check(kiln_cmds(w1) == 1 && g_game.declared.size() == 1 && g_game.declared[0].first == 0xC0 && g_game.declared[0].second == 7 &&
              g_game.declared_use[0] == 0x8490,
          "world only: one command, the colour declared with its kind and use, the depth not declared");
    execute(w1);
    check(g_world.size() == 1 && g_copies.empty() && ran(kfaces::kTapType) == 0, "world only: one world copy, no depth copy, the command cancelled");
    check(g_world.size() == 1 && g_world[0].ran_before == 1 && ran(0x06) == 1,
          "world only: the copy is recorded after the game's earlier command and before the HUD's (pass order)");
    check(g_world.size() == 1 && reinterpret_cast<uintptr_t>(g_world[0].src.view) == 0xC010 && g_world[0].src.render_w == 1280 &&
              g_world[0].src.render_h == 720 && g_world[0].src.tex_w == 1920 && g_world[0].src.tex_h == 1080 &&
              g_world[0].src.format == VK_FORMAT_R16G16B16A16_SFLOAT,
          "world only: the colour's view, render size, size and format reach the copy");

    // The primary photo tag travels through the command, never through executor TLS.
    Chunk* picture{};
    {
        kui::stages::Borrow scope(kui::stages::Kind::photo);
        scope.frame.photo = 56;
        scope.frame.session = 19;
        scope.frame.number = 38;
        scope.frame.area_ready = true;
        check(!kiln_cmds(record_frame()), "no photo without the original recorder witness");
        kui::stages::photo_pass = {&scope.frame, g_game.ctx, g_game.state, g_game.input};
        picture = record_frame();
        kui::stages::photo_pass = {};
    }
    g_world.clear();
    execute(picture);
    check(g_world.size() == 1 && g_world[0].src.photo == 56 && g_world[0].src.frame == 38,
          "photo carries generation and frame after leaving its primary view");
    // The same ring slot now names unrelated colour. A delayed executor
    // must consume the old command without recording the replacement.
    Chunk* replacement{};
    for (uint32_t i = 0; i < kRecords; ++i) replacement = record_frame();
    g_world.clear();
    execute(picture);
    check(g_world.empty() && !ran(kfaces::kTapType), "overwritten photo command cannot spend the replacement slot");
    execute(replacement);
    check(g_world.size() == 1 && !g_world[0].src.photo, "the replacement's own command still works");
    {
        kui::photo::Visit visit{};
        visit.frame.kind = kui::stages::Kind::photo;
        visit.frame.photo = 87;
        visit.frame.number = 311;
        visit.nonce = 99;
        visit.projected = visit.inside = true;
        kui::stages::Scope scope(&visit.frame);
        kui::photo::visiting = &visit;
        auto& pass = kui::stages::photo_pass;
        pass = {&visit.frame, g_game.ctx, g_game.state, g_game.input};
        check(!kiln_cmds(record_frame()) && visit.failed, "a different AA input cannot be copied");
        visit.failed = false;
        std::memcpy(&pass.colour, g_game.input + 0x10, sizeof pass.colour);
        picture = record_frame();
        pass = {};
        kui::photo::visiting = nullptr;
    }
    g_world.clear();
    execute(picture);
    check(g_world.size() == 1 && g_world[0].src.photo == 87 && g_world[0].src.frame == 311 && g_world[0].src.nonce == 99,
          "the exact colour command retains the draw nonce after its scope exits");

    // W2. Depth and colour in the same frame: both declared, one command, both copies.
    kui::faces_depth::wanted(true);
    g_game.declared.clear();
    g_world.clear();
    g_copies.clear();
    Chunk* w2 = record_frame();
    check(kiln_cmds(w2) == 1 && g_game.declared.size() == 2 && g_game.declared[0].first == 0xA0 && g_game.declared[1].first == 0xC0,
          "depth and world: both inputs declared, one command");
    execute(w2);
    check(g_copies.size() == 1 && g_world.size() == 1, "depth and world: both copies at the one command");

    // W3. A scene surface wants the depth (no batch): the depth part runs.
    kui::faces_depth::wanted(false);
    kui::faces_depth::surfaces_wanted(true);
    g_want_world = false;
    g_copies.clear();
    Chunk* w3 = record_frame();
    execute(w3);
    check(kiln_cmds(w3) == 1 && g_copies.size() == 1 && g_world.size() == 1, "surfaces want depth: the depth copy runs, no world copy");
    kui::faces_depth::surfaces_wanted(false);

    // W4. The caller still supplies the world inputs when PassRecord itself returns immediately.
    g_game.state[0] = 0;
    g_want_world = true;
    g_no_source.clear();
    g_world.clear();
    g_copies.clear();
    g_game.declared.clear();
    g_game.declared_use.clear();
    g_game.game_ran.clear();
    const auto flushes = g_game.flushes;
    kui::faces_depth::surfaces_wanted(true);
    g_game.tex[0x21] = VK_FORMAT_D32_SFLOAT;
    put<float>(g_game.input, 0, -0.25f);
    put<float>(g_game.input, 4, 0.375f);
    g_game.input[8] = 1;
    Chunk* w4 = record_frame();
    check(kiln_cmds(w4) == 1 && g_game.flushes == flushes + 1 && g_game.declared.size() == 2 &&
              g_game.declared[0].first == 0xA0 && g_game.declared[0].second == 7 && g_game.declared_use[0] == 0x8490 &&
              g_game.declared[1].first == 0xC0 && g_game.declared[1].second == 7 && g_game.declared_use[1] == 0x8490,
          "TAA: declare scene depth and colour, flush once and write one command");
    execute(w4);
    check(g_no_source.empty() && g_world.size() == 1 && g_world[0].ran_before == 1 && ran(0x06) == 1 &&
              reinterpret_cast<uintptr_t>(g_world[0].src.view) == 0xC010 && g_world[0].src.render_w == 1280 &&
              g_world[0].src.render_h == 720, "TAA: capture the lit scene before the HUD");
    check(g_copies.size() == 1 && g_last_frame.render_w == 1280 && g_last_frame.render_h == 720 &&
              g_last_frame.near_plane == 0.1f && g_last_frame.far_plane == 1000.0f &&
              g_last_frame.jitter_x == -0.25f && g_last_frame.jitter_y == 0.375f,
          "TAA: copy the D32 render rectangle with its planes and jitter for a surface");
    kui::faces_depth::surfaces_wanted(false);
    kui::faces_depth::wanted(true);
    g_game.input[8] = 0;
    g_game.tex[0x21] = VK_FORMAT_R32_SFLOAT;
    g_want_world = false;
    g_copies.clear();
    execute(record_frame());
    check(g_copies.size() == 1 && g_last_frame.jitter_x == 0 && g_last_frame.jitter_y == 0,
          "AA off: a ring gets R32 scene depth without stale jitter");

    g_want_world = true;
    g_world.clear();
    g_copies.clear();
    g_game.tex[0x21] = VK_FORMAT_R8_UNORM;
    execute(record_frame());
    check(g_copies.empty() && g_world.size() == 1 && g_no_source.empty(), "unknown depth does not lose a valid world capture");
    const auto depth_owner = get<uint64_t>(g_game.input, 0x20);
    const auto color_owner = get<uint64_t>(g_game.input, 0x10);
    put<uint64_t>(g_game.input, 0x20, 0);
    put<uint64_t>(g_game.input, 0x10, 0);
    g_game.tex[0x21] = VK_FORMAT_D32_SFLOAT;
    g_no_source.clear();
    g_game.declared.clear();
    check(kiln_cmds(record_frame()) == 0 && g_game.declared.empty() && g_no_source.size() == 1,
          "no scene handles: refuse the capture and leave the frame alone");
    put<uint64_t>(g_game.input, 0x20, depth_owner);
    put<uint64_t>(g_game.input, 0x10, color_owner);
    g_game.state[0] = 1;
    g_want_world = false;
    check(kiln_cmds(record_frame()) == 0, "upscaler setup: still skip the first D32 frame");
    g_game.tex[0x21] = VK_FORMAT_R32_SFLOAT;
    g_want_world = true;

    // W5. A colour in a format the copy does not read: refused; the depth part of the same frame still runs.
    g_game.color[0x21] = static_cast<uint8_t>(VK_FORMAT_R8G8B8A8_UNORM);
    kui::faces_depth::wanted(true);
    g_no_source.clear();
    g_game.declared.clear();
    Chunk* w5 = record_frame();
    check(g_no_source.size() == 1 && kiln_cmds(w5) == 1 && g_game.declared.size() == 1 && g_game.declared[0].first == 0xA0,
          "an unread colour format: the world capture is refused, the depth still declared and copied");
    execute(w5);
    g_game.color[0x21] = static_cast<uint8_t>(VK_FORMAT_R16G16B16A16_SFLOAT);
    // a render size larger than the colour texture
    put<uint32_t>(g_game.input, 0x70, 4000);
    g_no_source.clear();
    kui::faces_depth::wanted(false);
    Chunk* w5b = record_frame();
    check(g_no_source.size() == 1 && kiln_cmds(w5b) == 0, "a render size past the colour texture: refused, no command");
    put<uint32_t>(g_game.input, 0x70, 1280);

    g_want_world = false;
    second_view_cases();
    kept_picture_cases();
    g_want_world = true;

    // W6. A fault in the world copy stops the tap for the session and turns world captures off (the row says why).
    g_world_faults = true;
    const int calls = g_source.calls;
    Chunk* w6 = record_frame();
    execute(w6);
    check(kui::faces_depth::state().faulted && !g_on.load() && g_source.calls == calls + 1 && !g_source.ok,
          "a fault in the world copy stops the tap and turns world captures off");
    g_world_faults = false;
    g_want_world = false;
    for (uint64_t i = 0; i <= kui::CmdWindow::kWindow; ++i) record_frame();
}

void run() {
    HookLog log;
    log.symbols = {{"upscale/client.PassRecord", 0x14011c020ull},   {"upscale/client.CmdExecute", 0x14101f9e0ull},
                   {"upscale/client.DeclareUse", 0x14004edd0ull},   {"upscale/client.FlushBarriers", 0x140049940ull},
                   {"upscale/client.CmdChunkAlloc", 0x140fe8b40ull}, {"upscale/client.ResolveHandle", 0x141056d40ull},
                   {"GetComponent", 0x140200000ull}};
    log.features = {"ui.world_faces.depth"};
    kiln::gate::GameFunctionsCore core(make_env(&log));
    g_gf = core.table();
    gf::bind(g_gf);
    KilnApi api{};
    api.size = sizeof api;
    api.constant = &fake_constant;
    api.feature = &fake_feature;
    api.service = &fake_service;
    api.world = [](uint32_t kind) -> uintptr_t { return kind == KILN_WORLD_CLIENT ? 0x3000 : 0; };
    g_client_api.header.size = sizeof g_client_api;
    g_client_api.state = [](KilnClientState* st) -> KilnResult {
        st->flags = KILN_CLIENT_LOCAL_PLAYER;
        st->local_player = 9;
        return KILN_OK;
    };
    kui::g_api = &api;
    kui::g_owner = kOwner;
    setup_game();

    // the game's calls Kiln makes, and the game's executor (CmdExecute's original)
    auto declare = gf::render::passDeclareUse::set_fake(g_gf, [](void*, const void* handle, uint8_t kind, const void* use) {
        ++g_game.declares;
        g_game.declared.push_back({*static_cast<const uint8_t*>(handle), kind});
        g_game.declared_use.push_back(*static_cast<const uint64_t*>(use));
        g_game.declared_id.push_back(static_cast<const uint64_t*>(handle)[1]);
        g_game.order += 'd';
    });
    auto flush = gf::render::passFlushBarriers::set_fake(g_gf, [](void*, uint64_t mask) {
        ++g_game.flushes;
        g_game.flush_mask = mask;
        g_game.order += 'f';
    });
    auto alloc = gf::render::cmdChunkAlloc::set_fake(g_gf, [](void*) -> void* {
        return g_game.alloc_fails ? nullptr : static_cast<void*>(new_chunk(sizeof(Chunk::data))->head);
    });
    auto resolve = gf::render::resolveHandle::set_fake(g_gf, [](const void* handle) -> void* {
        const uint64_t id = static_cast<const uint64_t*>(handle)[1];
        if (*static_cast<const uint8_t*>(handle) == 0xF0) {
            g_game.order += 'r';
            put<uint64_t>(g_game.target, 0x38, ++g_game.target_views);
            return g_game.target;
        }
        if (*static_cast<const uint8_t*>(handle) != 0xC0) return g_game.tex;
        if (id == colour_id() || id == colour_id() + 1) return g_game.color;
        g_game.resolved_pictures.push_back(id);
        g_game.resolved_before_flush += !g_game.flushes;
        return g_game.depth_ids.count(id) ? g_game.picture_depth : g_game.picture;
    });
    auto executor = gf::render::cmdExecute::set_fake(g_gf, [](void*, void*, void*, const void* cmd) {
        g_game.game_ran.push_back(static_cast<const uint8_t*>(cmd)[2]);
    });
    // the player's drawn place: 4 m east, 3 m down and 2 m south of the camera of finished_cases
    auto component = gf::world::getComponent::set_fake(g_gf, [](void* out, void* world, uint32_t hash, uint32_t entity) -> void* {
        alignas(8) static uint8_t row[176]{};
        const int64_t metre = int64_t{1} << 32;
        const int64_t at[3] = {1004 * metre, 47 * metre, -302 * metre};
        std::memcpy(row, at, sizeof at);
        const bool own = world == reinterpret_cast<void*>(0x3000) && hash == 0x3b8476dd && entity == 9;
        const std::pair<const void*, uint64_t> slice{own ? row : nullptr, own ? sizeof row : 0};
        std::memcpy(out, &slice, sizeof slice);
        return out;
    });
    check(declare.ok() && flush.ok() && alloc.ok() && resolve.ok() && executor.ok() && component.ok(), "the game's calls are faked");

    // the colour's layout check: an offset overlapping the depth's handle turns world captures off, not world faces
    g_consts["upscale/client.in.color"] = 0x18;
    kui::faces_depth::start(&api, kOwner);
    check(kui::faces_depth::state().feature && kui::faces_depth::state().layout_ok && g_depth_ok.load() && !g_world_ok.load() &&
              g_source.calls == 1 && g_source.feature && !g_source.ok && !g_source.why.empty(),
          "start: a colour offset over the depth's handle turns world captures off (the row says why), world faces stay");
    g_consts["upscale/client.in.color"] = 0x10;
    g_features.erase("render.capture_world");
    kui::faces_depth::start(&api, kOwner);
    check(g_depth_ok.load() && !g_world_ok.load() && g_source.calls == 2 && !g_source.feature,
          "start: without render.capture_world, world captures are off as a missing feature");
    g_features.insert("render.capture_world");
    g_features.erase("render.scene_picture");
    kui::faces_depth::start(&api, kOwner);
    check(g_world_ok.load() && !kui::faces_depth::pictures_ok(), "start: without render.scene_picture only the kept pictures are off");
    g_features.insert("render.scene_picture");
    for (const auto& [name, bad] : {std::pair{"upscale/client.fsr.output_kind", 7}, std::pair{"upscale/client.fsr.output_use", 0x8490},
                                    std::pair{"mesh/input.exposure", 0x12}}) {
        const auto good = std::exchange(g_consts[name], bad);
        kui::faces_depth::start(&api, kOwner);
        check(g_world_ok.load() && !kui::faces_depth::pictures_ok(), "start: a wrong layout turns only the kept pictures off");
        g_consts[name] = good;
    }
    g_source.calls = 2;
    kui::faces_depth::start(&api, kOwner);
    check(kui::faces_depth::pictures_ok(), "start: kept pictures are ready");
    check(kui::faces_depth::state().feature && kui::faces_depth::state().layout_ok, "start: the feature and the layout check");
    check(g_world_ok.load() && g_source.calls == 3 && g_source.feature && g_source.ok, "start: world captures' source is ready");
    kui::faces_depth::want();
    check(!kui::faces_depth::state().hook_failed && exec_subs() == 1 && subs(gf::render::passRecord::kStableId) == 1,
          "want: CmdExecute's and PassRecord's links are in");

    // 1. Nobody wants depth yet: the first recorded pass drops the executor's link (no command was ever written).
    kui::faces_depth::wanted(false);
    Chunk* f0 = record_frame();
    check(exec_subs() == 0 && kiln_cmds(f0) == 0, "not wanted: no command, and the executor's link goes");
    execute(f0);
    check(ran(0x05) == 1 && ran(0x06) == 1, "the game's commands run on the game's executor");

    // 2. Wanted: the link is subscribed again before the write; the command is taken and cancelled; the game's run.
    kui::faces_depth::wanted(true);
    g_game.game_ran.clear();
    Chunk* f1 = record_frame();
    check(exec_subs() == 1 && kiln_cmds(f1) == 1, "wanted: the link is back and one depth command is written");
    check(g_game.declares == 1 && g_game.flushes == 1 && g_game.flush_mask == 0x7ffffffffull,
          "the depth is declared and the barriers flushed with the DLSS branch's mask");
    check(g_window.open(), "the gate is open once a command is written");
    execute(f1);
    check(g_copies.size() == 1 && ran(0x05) == 1 && ran(0x06) == 1 && ran(kfaces::kTapType) == 0,
          "the executor's link took the command (one copy) and cancelled it; the game's commands ran");
    check(g_last_frame.jitter_x == 0.0f && g_last_frame.jitter_y == 0.0f,
          "jitter defaults to (0, 0) when input valid byte is 0");

    // 2b. Jitter propagation: carried when valid byte is set and |J| <= 0.5; cleared when valid == 0 or out of range.
    put<float>(g_game.input, 0x00, -0.25f);
    put<float>(g_game.input, 0x04, 0.1667f);
    g_game.input[0x08] = 0;
    execute(record_frame());
    check(g_last_frame.jitter_x == 0.0f && g_last_frame.jitter_y == 0.0f,
          "nonzero jitter bytes with valid == 0 are ignored (uninitialized in game when jitter skipped)");
    g_game.input[0x08] = 2;
    execute(record_frame());
    check(g_last_frame.jitter_x == 0.0f && g_last_frame.jitter_y == 0.0f,
          "an unknown presence tag cannot turn stale bytes into a jitter");
    g_game.input[0x08] = 1;
    execute(record_frame());
    check(std::fabs(g_last_frame.jitter_x - (-0.25f)) < 1e-6f && std::fabs(g_last_frame.jitter_y - 0.1667f) < 1e-6f,
          "valid jitter in [-0.5, 0.5] reaches copy_depth");
    put<float>(g_game.input, 0x00, 0.75f);
    execute(record_frame());
    check(g_last_frame.jitter_x == 0.0f && g_last_frame.jitter_y == 0.0f,
          "out-of-range jitter (|J| > 0.5) falls back to (0, 0)");
    put<float>(g_game.input, 0x00, 0.0f);
    put<float>(g_game.input, 0x04, 0.0f);
    g_game.input[0x08] = 0;

    // 3. S1: the client world stops between the record and the execute, with two frames in flight. faces.cpp's
    //    world_event only says nobody wants depth now (there is no pending count to reset any more).
    g_copies.clear();
    g_game.game_ran.clear();
    g_game.input[0x08] = 1;
    put<float>(g_game.input, 0x00, -0.25f);
    put<float>(g_game.input, 0x04, 0.125f);
    Chunk* f2 = record_frame();
    put<float>(g_game.input, 0x00, 0.375f);
    put<float>(g_game.input, 0x04, -0.5f);
    put<uint32_t>(g_game.input, 0x70, 960);
    Chunk* f3 = record_frame();
    put<uint32_t>(g_game.input, 0x70, 1280);
    g_game.input[0x08] = 0;
    kui::faces_depth::wanted(false);  // the world stopped: the batches went
    Chunk* f4 = record_frame();       // the next pass records nothing of Kiln's
    check(kiln_cmds(f2) == 1 && kiln_cmds(f3) == 1 && kiln_cmds(f4) == 0 && exec_subs() == 1,
          "world stop: two commands in flight, the link stays while the window is open");
    execute(f2);
    check(g_last_frame.render_w == 1280 && g_last_frame.jitter_x == -0.25f && g_last_frame.jitter_y == 0.125f,
          "the older command kept its own render size and jitter");
    execute(f3);
    check(g_last_frame.render_w == 960 && g_last_frame.jitter_x == 0.375f && g_last_frame.jitter_y == -0.5f,
          "the resized command kept its own jitter after the input was reused");
    execute(f4);
    check(g_copies.size() == 2 && ran(kfaces::kTapType) == 0,
          "world stop between record and execute: both in-flight commands are still taken (S1)");

    // 4. Idle: the link goes only once the last command's window has closed.
    for (uint64_t i = 0; i + 1 < kui::CmdWindow::kWindow; ++i) record_frame();
    check(exec_subs() == 1 && g_window.open(), "idle: the link stays for the whole window");
    record_frame();
    check(exec_subs() == 0 && !g_window.open(), "idle: the link goes the pass the window closes");
    g_game.game_ran.clear();
    Chunk* f5 = record_frame();
    execute(f5);
    check(ran(0x05) == 1 && ran(0x06) == 1, "idle: the game's commands run on the game's executor alone");

    // 5. A command the game never executes (a frame it drops) keeps nothing open, and the next one is not missed.
    kui::faces_depth::wanted(true);
    Chunk* lost = record_frame();
    check(kiln_cmds(lost) == 1, "a command is written for a frame the game will drop");
    kui::faces_depth::wanted(false);
    for (uint64_t i = 0; i <= kui::CmdWindow::kWindow; ++i) record_frame();
    check(exec_subs() == 0 && !g_window.open(), "a never-executed command does not hold the gate or the link");
    kui::faces_depth::wanted(true);
    g_copies.clear();
    Chunk* f6 = record_frame();
    {
        kui::stages::Borrow secondary(kui::stages::Kind::secondary);
        for (uint64_t i = 0; i <= kui::CmdWindow::kWindow; ++i) record_frame();
    }
    check(exec_subs() == 1 && g_window.open(), "a frame's secondary passes cannot expire a pending primary command");
    execute(f6);
    check(exec_subs() == 1 && g_copies.size() == 1, "the next command after it is taken");

    // 6. The gate closed with the link still in (depth wanted, but no valid depth for longer than the window): a stale
    //    Kiln command is left to the game (its executor ignores the type), its type is not even read by Kiln's link.
    g_game.tex[0x21] = VK_FORMAT_UNDEFINED;
    for (uint64_t i = 0; i <= kui::CmdWindow::kWindow; ++i) record_frame();
    check(exec_subs() == 1 && !g_window.open(), "wanted but no valid depth: the link stays, the gate closes");
    g_copies.clear();
    g_game.game_ran.clear();
    execute(f6);  // replay an old frame's depth command
    check(g_copies.empty() && ran(kfaces::kTapType) == 1, "a closed gate passes every command to the game");
    g_game.tex[0x21] = VK_FORMAT_R32_SFLOAT;

    // 7. A retiring owner (kiln-core marked it, its links not yet removed): no command, no fault, no ERROR in the log.
    kui::faces_depth::wanted(false);
    for (uint64_t i = 0; i <= kui::CmdWindow::kWindow; ++i) record_frame();
    check(exec_subs() == 0, "idle again: the link is out");
    log.dead.insert(kOwner);
    const int errors = g_error_logs;
    check(ensure_exec() == KILN_ERR_REVOKED && exec_subs() == 0, "re-subscribing for a retiring owner: KILN_ERR_REVOKED");
    kui::faces_depth::wanted(true);
    Chunk* f7 = record_frame();
    check(kiln_cmds(f7) == 0 && !kui::faces_depth::state().faulted && g_error_logs == errors,
          "retiring owner: no command, the tap is not stopped, nothing logged as an error (N1)");
    log.dead.erase(kOwner);

    // 8. N1: two threads change the executor's link at once (ensure and the idle drop). The link stays one
    //    Subscription: never two links in, and the hint matches it.
    {
        std::atomic<bool> stop_flag{false};
        std::thread marker([&] {
            for (int i = 0; i < 2000; ++i) {
                g_window.emitting();
                (void)ensure_exec();
            }
            stop_flag.store(true);
        });
        std::thread dropper([&] {
            while (!stop_flag.load()) {
                for (uint64_t k = 0; k <= kui::CmdWindow::kWindow; ++k) g_window.recorded();
                drop_idle_exec();
            }
        });
        marker.join();
        dropper.join();
        const bool live = depth_subs().exec.ok();
        check(live == g_exec_live.load() && exec_subs() == (live ? 1u : 0u),
              "two threads: one link at most, and g_exec_live matches it (N1)");
    }

    // 9. A write that fails (the chunk is full and no new one comes): the tap stops for the session, no command is left
    //    for the executor; the link goes once the window closes.
    kui::faces_depth::wanted(true);
    begin_frame(16);  // room for less than a command
    g_game.alloc_fails = true;
    gf::render::passRecord::invoke_for_test(g_gf, g_game.ctx, g_game.state, g_game.input);
    check(kui::faces_depth::state().faulted, "a failed write stops the tap");
    g_game.alloc_fails = false;
    for (uint64_t i = 0; i <= kui::CmdWindow::kWindow; ++i) record_frame();
    check(exec_subs() == 0, "after the stop, the link goes once the window closes");

    world_cases();
    finished_cases(log);
    lost_picture_command();

    // 1B review test 6: every depth_gf_api() call (want, ensure_exec) took gf::bound(), none looked the service up
    check(kiln_test::gf_lookups() == 0, "depth_gf_api() never looks kiln.gate.functions up while a table is bound");

    depth_subs().exec.reset();
    depth_subs().record.reset();
    gf::bind(nullptr);
}

}  // namespace fdt

// ---- render_texture.cpp's side of the tap (world captures) ----
namespace kui::rtex {
bool world_wanted() { return fdt::g_want_world; }
uint32_t record_world(VkCommandBuffer, const WorldSource& src, const PictureWrites& pictures) {
    if (fdt::g_world_faults) {
        // the stub's SEH guard is a plain call: stand in for a caught fault with the guard's -1 path
        throw 1;
    }
    fdt::g_world.push_back({fdt::g_game.game_ran.size(), src, pictures});
    return 1;
}
uint32_t due_pictures(uint64_t view, DuePicture (&out)[kpicture::kWritesAPass]) {
    ++fdt::g_due_asked;
    uint32_t n = 0;
    if (view == fdt::g_due_view)
        for (const auto h : fdt::g_due) out[n++] = {h, {0, 0, 1, 1}};
    return n;
}
bool view_wanted(uint64_t view) { return ++fdt::g_view_asked, view == fdt::g_due_view; }
void view_no_source(uint64_t, const char* why) { fdt::g_view_no_source.push_back(why ? why : ""); }
bool camera_source(photo::Visit& visit, WorldSource& src) {
    src.nonce = visit.nonce;
    return true;
}
bool photo_pass(uint64_t id, uint32_t session, uint64_t frame, bool ready) {
    return id == 56 && session == 19 && frame == 38 && ready;
}
void world_no_source(const char* why, uint64_t) { fdt::g_no_source.push_back(why ? why : ""); }
void world_source(bool feature, bool ok, const char* why) {
    ++fdt::g_source.calls;
    fdt::g_source.feature = feature;
    fdt::g_source.ok = ok;
    fdt::g_source.why = why ? why : "";
}
}  // namespace kui::rtex
namespace kui::stages {
bool secondary_colour(const Frame& f, const void*, const void* input, Image& colour) {
    if (!f.view || !fdt::g_second_checked) return false;
    std::memcpy(&colour, static_cast<const uint8_t*>(input) + 0x10, sizeof colour);
    colour.id += fdt::g_second_smoothed;
    return true;
}
KilnResult watch_finished(KilnHandle* out) {
    ++fdt::g_finished_watches;
    *out = 9000;
    return KILN_OK;
}
KilnResult KILN_CALL read(KilnOwner owner, KilnHandle handle, KilnRenderStages* out) {
    if (owner != fdt::kOwner || handle != 9000) return KILN_ERR_NOT_FOUND;
    if (!out) return ++fdt::g_finished_ends, KILN_OK;
    out->supported = fdt::g_finished_supported ? finished : 0;
    out->available = out->supported;
    return KILN_OK;
}
}  // namespace kui::stages
namespace kui::scene_pictures {
bool leased() { return fdt::g_pictures.leased(); }
bool begin(KilnHandle texture, uint64_t graph, const kpicture::Description& what, kpicture::Write* out) {
    return fdt::g_pictures.begin(texture, graph, what, out);
}
void abandon(uint64_t serial) { fdt::g_pictures.abandon(serial); }
}  // namespace kui::scene_pictures
#include "work_time_stub.h"

int main() {
    fdt::run();
    std::printf("faces_depth gate: %d checks, %d failed\n", fdt::g_checks, fdt::g_fail);
    return fdt::g_fail ? 1 : 0;
}
