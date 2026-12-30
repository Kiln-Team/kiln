// SPDX-License-Identifier: MIT
// Under Wine, built with kiln-emf's /EHa and production seh.cpp guarded():
// verifies that a real Windows 0xC0000005 access violation during kiln.ui image_load_rgba
// unwinds out of upload() and api_image_load() cleanly: partial frames are freed, the 64 MB
// budget is returned, the pending handle/key is cleaned up, g_img_mutex is released, and the
// next image_load succeeds.
#include <windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "emf_internal.h"
#include "services/kiln_ui.h"

namespace kemf {
const KilnApi* g_api = nullptr;
KilnOwner g_owner = 7;
uint32_t g_side = KILN_SIDE_CLIENT;
Services S;
Paths P;
thread_local Context t_ctx;

static Mod g_mod;
static std::vector<std::string> g_lines;

uint64_t now_ms() { return 1000; }
bool io_threaded() { return true; }
void io_post(const char*, std::function<void()>) {}
Mod* caller_mod(const void*) { return &g_mod; }
Mod* mod_of_address(const void*) { return &g_mod; }
void unsupported(const Mod*, const char*, const char*) {}
void refuse(const Mod*, const char*, const char*, bool) {}
void note_call(const char*) {}
void mark_status_dirty() {}
void logf(int, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    g_lines.push_back(vformat(fmt, ap));
    va_end(ap);
}
void mod_logf(const Mod*, int, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    g_lines.push_back(vformat(fmt, ap));
    va_end(ap);
}
std::wstring to_wide(std::string_view s) { return std::wstring(s.begin(), s.end()); }
std::string to_utf8(const std::wstring& s) { return std::string(s.begin(), s.end()); }
std::string path_utf8(const std::filesystem::path& p) { return p.string(); }
void ui_refresh_demand() {}
bool wheel_is_open() { return false; }
void wheel_after_step(EmfWorld*, uint8_t) {}
void wheel_world_stopping(uint8_t) {}
void wheel_world_started(uint8_t) {}
void wheel_shutdown() {}
void fill_wheel(EmfApi*) {}
bool portraits_wait(const std::string&) { return true; }
bool portraits_drawing(const std::string&) { return false; }
void portraits_when_drawn(void (*)()) {}
void markers_shutdown() {}

bool windows_test_ui_available();
uint64_t windows_test_bytes();
void windows_test_forget_images();
size_t windows_test_frames(uint32_t handle);
}  // namespace kemf

using namespace kemf;

namespace {

int gChecks = 0, gFailures = 0;
void check(bool ok, const char* what, const std::string& detail = {}) {
    ++gChecks;
    if (!ok) ++gFailures;
    std::printf("%s: %s%s%s\n", ok ? "ok  " : "FAIL", what, detail.empty() ? "" : " -- ", detail.c_str());
    std::fflush(stdout);
}

std::string png(uint32_t width, uint32_t height) {
    static const auto table = [] {
        std::vector<uint32_t> t(256);
        for (uint32_t n = 0; n < 256; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    auto crc = [](const std::string& s) {
        uint32_t c = 0xFFFFFFFFu;
        for (unsigned char b : s) c = table[(c ^ b) & 0xFF] ^ (c >> 8);
        return c ^ 0xFFFFFFFFu;
    };
    auto be = [](std::string& s, uint32_t v) {
        for (int shift = 24; shift >= 0; shift -= 8) s.push_back(static_cast<char>((v >> shift) & 0xFF));
    };
    std::string raw;
    for (uint32_t y = 0; y < height; ++y) {
        raw.push_back('\0');
        for (uint32_t x = 0; x < width; ++x) raw.append("\x80\x40\x20\xff", 4);
    }
    std::string z("\x78\x01", 2);
    for (size_t at = 0;;) {
        const size_t n = std::min<size_t>(65535, raw.size() - at);
        const bool last = at + n == raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(static_cast<char>(n & 0xFF));
        z.push_back(static_cast<char>(n >> 8));
        z.push_back(static_cast<char>(~n & 0xFF));
        z.push_back(static_cast<char>((~n >> 8) & 0xFF));
        z.append(raw, at, n);
        at += n;
        if (last) break;
    }
    uint32_t a = 1, b = 0;
    for (unsigned char c : raw) {
        a = (a + c) % 65521;
        b = (b + a) % 65521;
    }
    be(z, (b << 16) | a);
    auto chunk = [&](std::string& out, const char* type, const std::string& data) {
        be(out, static_cast<uint32_t>(data.size()));
        const std::string typed = std::string(type, 4) + data;
        out += typed;
        be(out, crc(typed));
    };
    std::string out("\x89PNG\r\n\x1a\n", 8), ihdr;
    be(ihdr, width);
    be(ihdr, height);
    ihdr.push_back(8);
    ihdr.push_back(6);
    ihdr.append(3, 0);
    chunk(out, "IHDR", ihdr);
    chunk(out, "IDAT", z);
    chunk(out, "IEND", "");
    return out;
}

void writeFile(const std::filesystem::path& file, const std::string& bytes) {
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << bytes;
}

KilnHandle gNextImage = 100;
std::set<KilnHandle> gLive;
std::vector<KilnHandle> gFreed;
size_t gFaultAt = SIZE_MAX;
size_t gUploads = 0;
std::function<void()> gOnUpload;
volatile uint8_t* gNoAccess = nullptr;

__declspec(noinline) void triggerAccessViolation() {
    (void)*gNoAccess;
}

}  // namespace

int main() {
    void* noAccess = VirtualAlloc(nullptr, 4096, MEM_RESERVE, PAGE_NOACCESS);
    check(noAccess != nullptr, "allocated no-access guard page");
    gNoAccess = static_cast<volatile uint8_t*>(noAccess);

    KilnApi api{};
    api.world = [](uint32_t) -> uintptr_t { return 0x1000; };
    api.on_tick_thread = [] { return true; };
    g_api = &api;

    KilnUiApi ui{};
    ui.header = {sizeof ui, KILN_UI_VERSION};
    ui.image_free = [](KilnHandle h) {
        check(gLive.erase(h) == 1, "image_free received a live handle");
        gFreed.push_back(h);
    };
    ui.image_load_rgba = [](KilnOwner, const uint8_t*, uint32_t, uint32_t) -> KilnHandle {
        if (auto fn = std::exchange(gOnUpload, {})) fn();
        if (gUploads == gFaultAt) triggerAccessViolation();
        ++gUploads;
        const KilnHandle h = gNextImage++;
        gLive.insert(h);
        return h;
    };
    S.ui = &ui;

    EmfApi table{};
    table.size = sizeof table;
    table.version = EMF_API_VERSION;
    fill_windows(&table);

    const auto root = std::filesystem::temp_directory_path() / ("kemf-win-fault-" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    P.emf = root;
    const auto sample = png(16, 16);
    const uint64_t twoBytes = 2u * 16u * 16u * 4u;
    const auto twoDir = root / "mods" / "two";
    const std::string twoPath = twoDir.string();
    writeFile(twoDir / "a.png", sample);
    writeFile(twoDir / "b.png", sample);

    // ---- Scenario 1: hardware AV on frame 2 of image_load inside real kemf::guarded() ----
    {
        windows_test_forget_images();
        gLive.clear();
        gFreed.clear();
        gUploads = 0;
        gFaultAt = 1;
        g_mod.faults = 0;
        struct Req {
            EmfApi* api;
            const char* path;
        } req{&table, twoPath.c_str()};
        const bool ok = guarded(&g_mod, "image_load test",
                                [](void* ctx) {
                                    auto* r = static_cast<Req*>(ctx);
                                    (void)r->api->image_load(r->path);
                                },
                                &req);
        gFaultAt = SIZE_MAX;

        check(!ok && g_mod.faults.load() == 1, "real 0xC0000005 AV inside upload caught by kemf::guarded()");
        check(gLive.empty() && gFreed.size() == 1, "partial frame 1 freed on SEH unwind",
              "live=" + std::to_string(gLive.size()) + ", freed=" + std::to_string(gFreed.size()));
        check(windows_test_bytes() == 0, "64 MB budget returned on SEH unwind",
              "bytes=" + std::to_string(windows_test_bytes()));
        const uint32_t handle = table.image_load(twoPath.c_str());
        check(handle == 1, "next image_load reuses handle 1 after rollback", "handle=" + std::to_string(handle));
        check(windows_test_frames(handle) == 2 && gLive.size() == 2 && windows_test_bytes() == twoBytes,
              "next image_load uploads both frames cleanly",
              "frames=" + std::to_string(windows_test_frames(handle)) + ", live=" + std::to_string(gLive.size()) +
                  ", bytes=" + std::to_string(windows_test_bytes()));
    }

    // ---- Scenario 2: hardware AV during a shared upload (another thread observed handle 1 while resolving) ----
    {
        windows_test_forget_images();
        gLive.clear();
        gFreed.clear();
        gUploads = 0;
        gFaultAt = 1;
        uint32_t shared = 0;
        gOnUpload = [&] {
            std::thread t([&] { shared = table.image_load(twoPath.c_str()); });
            t.join();
        };
        struct Req {
            EmfApi* api;
            const char* path;
        } req{&table, twoPath.c_str()};
        const bool ok = guarded(&g_mod, "shared image_load test",
                                [](void* ctx) {
                                    auto* r = static_cast<Req*>(ctx);
                                    (void)r->api->image_load(r->path);
                                },
                                &req);
        gFaultAt = SIZE_MAX;

        check(!ok && shared == 1, "concurrent caller observed handle 1 before SEH fault on frame 2");
        check(gLive.empty() && gFreed.size() == 1 && windows_test_bytes() == 0,
              "shared upload SEH unwind freed frame 1 and returned budget");
        KilnHandle borrowed = 0;
        check(!image_native(shared, &borrowed) && borrowed == 0,
              "shared handle is no longer stuck resolving after SEH unwind");
        const uint32_t next = table.image_load(twoPath.c_str());
        check(next == 2 && windows_test_frames(next) == 2 && gLive.size() == 2 && windows_test_bytes() == twoBytes,
              "subsequent image_load succeeds cleanly with handle 2",
              "handle=" + std::to_string(next) + ", frames=" + std::to_string(windows_test_frames(next)));
    }

    windows_test_forget_images();
    std::filesystem::remove_all(root, ec);
    if (noAccess) VirtualFree(noAccess, 0, MEM_RELEASE);
    std::printf(gFailures ? "emf windows fault test: FAIL (%d/%d failed)\n" : "emf windows fault test: PASS (%d checks)\n",
                gFailures ? gFailures : gChecks, gChecks);
    return gFailures ? 1 : 0;
}
