// SPDX-License-Identifier: MIT
// mel-1211b (2026-12-11): which handle kiln.assets answers as its container. The production IAT hooks from hooks.cpp
// (container_handle.inc, cut out by run.sh: hk_CreateFileW, hk_CreateIoCompletionPort, hk_CloseHandle, hk_ReadFile and
// what they use) run over a fake KERNEL32 that hands out handle values the way the player's log shows (client 27234833):
// the game opens Kiln's container once (flags 0x2000080) and closes it, the queue's completion port gets that value back,
// then the game opens it again (0x60000080) and joins it to the port. Only the handle that joined is answered, and a
// handle the game closes is forgotten, so a later file that gets the same value reads its own bytes.
// 0.2.0-dev.33.13: Ultimate ASI Loader writing Windows' own CreateFileW back over Kiln's hook (the game then opens Kiln's
// container past Kiln), and Kiln's hook put back by the slot check (iat_reassert.h, as reassert_content_imports does).
// Blobs read from a mod's cooked files: the game's read pends, a worker (read_queue.h) fills its buffer and queues the
// completion; a slow, short or failing file, the mod unloaded and the container closed while reads run.
#include "../blob_file.h"
#include "../container_disk.h"
#include "../iat_reassert.h"
#include "../read_queue.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <deque>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <map>
#include <string>
#include <thread>
#include <vector>

using HANDLE = void*;
using LPCWSTR = const wchar_t*;
using DWORD = uint32_t;
using BOOL = int;
using LPVOID = void*;
using LPDWORD = DWORD*;
using ULONG_PTR = uintptr_t;
using LPSECURITY_ATTRIBUTES = void*;
struct OVERLAPPED {
    ULONG_PTR Internal;
    ULONG_PTR InternalHigh;
    DWORD Offset;
    DWORD OffsetHigh;
    HANDLE hEvent;
};
using LPOVERLAPPED = OVERLAPPED*;
#define WINAPI
#define TRUE 1
#define FALSE 0
#define __declspec(x)
#undef __try
#define __try if (true)
#define __except(x) else
#define EXCEPTION_EXECUTE_HANDLER 1
static HANDLE const INVALID_HANDLE_VALUE = reinterpret_cast<HANDLE>(~uintptr_t{0});
constexpr DWORD ERROR_INVALID_USER_BUFFER = 1784, ERROR_IO_PENDING = 997;
constexpr DWORD GENERIC_READ = 0x80000000, FILE_FLAG_OVERLAPPED = 0x40000000, OPEN_EXISTING = 3;
constexpr DWORD FILE_SHARE_WRITE = 0x2, FILE_FLAG_NO_BUFFERING = 0x20000000;

namespace {
HANDLE H(uintptr_t v) { return reinterpret_cast<HANDLE>(v); }
thread_local DWORD last_error = 0;  // as Windows keeps it: one per thread
std::vector<std::string> logged;
std::mutex logged_mu;
std::atomic<bool> inspect_gate{false}, gate_busy{false};
void check_gate();
std::deque<HANDLE> next_handles;            // the values the fake CreateFileW / CreateIoCompletionPort hand out, in order
std::vector<HANDLE> real_reads, real_closes;  // what reached the fake imports
std::vector<DWORD> real_shares;               // the share mode each open reached the fake import with
struct Packet {
    HANDLE port;
    DWORD n;
    ULONG_PTR key;
    OVERLAPPED* ov;
};
std::vector<Packet> posted;
std::mutex posted_mu;  // workers post too
std::atomic<int> closes_done{0};
HANDLE next() {
    HANDLE h = next_handles.front();
    next_handles.pop_front();
    return h;
}
}  // namespace

void SetLastError(DWORD e) { last_error = e; }
BOOL PostQueuedCompletionStatus(HANDLE port, DWORD n, ULONG_PTR key, OVERLAPPED* ov) {
    std::lock_guard lock(posted_mu);
    posted.push_back({port, n, key, ov});
    return TRUE;
}
BOOL SetEvent(HANDLE) { return TRUE; }

namespace ka {
void log_line(const char* fmt, ...) {
    if (inspect_gate) check_gate();
    char b[512];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    std::lock_guard lock(logged_mu);
    logged.emplace_back(b);
}
#define LOGI(...) ::ka::log_line(__VA_ARGS__)
#define LOGD(...) ::ka::log_line(__VA_ARGS__)
#define LOGW(...) ::ka::log_line(__VA_ARGS__)
std::mutex unreadable_mu;
std::vector<std::string> unreadable;
void report_unreadable(const BlobFile& file, const std::string& why) {
    std::lock_guard lock(unreadable_mu);
    unreadable.push_back(file.name + ": " + why);
}

struct ReadGuard {
    static inline std::atomic<unsigned> readers{0}, visits{0};  // the game's threads enter at once
    ReadGuard() { ++readers; ++visits; }
    ~ReadGuard() { --readers; }
};
struct SoundNote {  // assets.h's, as far as the read path goes
    bool throws = false;
    std::vector<uint64_t> answered;
};
std::mutex note_mu;
void sound_note_read(SoundNote& note, uint64_t bytes) {
    std::lock_guard lock(note_mu);
    if (note.throws) throw std::bad_alloc();
    note.answered.push_back(bytes);
}
struct Extent {
    uint64_t offset;
    uint64_t size;
    const uint8_t* data;
    SoundNote* note = nullptr;
    std::shared_ptr<const BlobFile> file{};
};
struct ContentSnap {
    std::vector<Extent> extents;
};
std::atomic<const ContentSnap*> g_content{nullptr};
std::atomic<uint16_t> g_container_index{0xFFFF};
std::mutex g_queue_mu;
thread_local bool g_disk_admitting = false;
void disk_report_queue() {}
std::wstring g_container_path = L"C:\\Game\\kiln\\data\\assets\\kiln-content.dat";

HANDLE WINAPI fake_CreateFileW(LPCWSTR, DWORD, DWORD share, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) {
    real_shares.push_back(share);
    return next();
}
HANDLE WINAPI fake_CreateIoCompletionPort(HANDLE file, HANDLE port, ULONG_PTR, DWORD) {
    if (inspect_gate) check_gate();
    return file == INVALID_HANDLE_VALUE ? next() : port;
}
BOOL WINAPI fake_ReadFile(HANDLE h, LPVOID buf, DWORD n, LPDWORD, LPOVERLAPPED) {
    real_reads.push_back(h);
    std::memset(buf, 0xAB, n);  // the file's own bytes
    return TRUE;
}
BOOL WINAPI fake_CloseHandle(HANDLE h) {
    static std::mutex mu;
    std::lock_guard lock(mu);
    real_closes.push_back(h);
    closes_done.fetch_add(1);
    return TRUE;
}
HANDLE(WINAPI* g_CreateFileW)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) = &fake_CreateFileW;
HANDLE(WINAPI* g_CreateIoCompletionPort)(HANDLE, HANDLE, ULONG_PTR, DWORD) = &fake_CreateIoCompletionPort;
BOOL(WINAPI* g_ReadFile)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED) = &fake_ReadFile;
BOOL(WINAPI* g_CloseHandle)(HANDLE) = &fake_CloseHandle;
std::atomic<HANDLE> g_file{nullptr};
std::atomic<HANDLE> g_port{nullptr};
std::atomic<ULONG_PTR> g_port_key{0};
std::atomic<uint64_t> g_reads{0}, g_read_bytes{0}, g_read_misses{0};

std::atomic<bool> g_close_hook{true};
bool blob_close_hook_on() { return g_close_hook.load(); }
#include "container_handle.inc"
}  // namespace ka

namespace {
void check_gate() {
    std::thread probe([] {
        auto& gate = ka::answers().gate;
        if (gate.try_lock()) gate.unlock();
        else gate_busy = true;
    });
    probe.join();
}
}  // namespace

// Ultimate ASI Loader's own CreateFileW hook (it calls on to Windows' own function): in the game's slot before Kiln's at
// boot, so Kiln's hook called on through it. And a DLL that hooked after Kiln: it calls on to Kiln's hook.
static int ual_calls = 0, late_calls = 0;
static HANDLE WINAPI ual_CreateFileW(LPCWSTR n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES sa, DWORD d, DWORD f, HANDLE t) {
    ++ual_calls;
    return ka::fake_CreateFileW(n, a, s, sa, d, f, t);
}
static HANDLE WINAPI late_CreateFileW(LPCWSTR n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES sa, DWORD d, DWORD f, HANDLE t) {
    ++late_calls;
    return ka::hk_CreateFileW(n, a, s, sa, d, f, t);
}

static int failures = 0;
static void check(bool ok, const std::string& what) {
    std::cout << (ok ? "PASS " : "FAIL ") << what << std::endl;  // flushed: a case that hangs still shows the ones before
    if (!ok) ++failures;
}

static const wchar_t* kKiln = L"C:/Game/kiln/data/assets/KILN-content.dat";  // the game's spelling: other case, forward slashes
static const wchar_t* kGame = L"C:\\Game\\enshrouded_000.dat";
static const wchar_t* kSave = L"C:\\Users\\p\\Saved Games\\Enshrouded\\3ad85aea_1";

// A read the way the game's IOCP worker issues it (no bytes-read pointer, the command's OVERLAPPED).
static bool read(HANDLE h, uint64_t off, uint8_t* buf, DWORD n, OVERLAPPED* ov) {
    std::memset(ov, 0, sizeof *ov);
    ov->Offset = static_cast<DWORD>(off);
    ov->OffsetHigh = static_cast<DWORD>(off >> 32);
    return ka::hk_ReadFile(h, buf, n, nullptr, ov) == TRUE;
}

// A mod's cooked file in memory, which a case can hold back (a slow drive), cut short or make fail.
struct GateFile final : ka::BlobFile {
    static inline std::atomic<int> open{0};
    std::vector<uint8_t> bytes;
    mutable std::mutex mu;
    mutable std::condition_variable cv;
    bool shut = false, throws = false;
    mutable int failures_left = 0;
    mutable std::atomic<int> waiting{0};
    GateFile(std::string what, size_t n, uint8_t seed) : BlobFile(std::move(what)), bytes(n) {
        for (size_t i = 0; i < n; ++i) bytes[i] = static_cast<uint8_t>(seed + i * 7 + (i >> 8));
        ++open;
    }
    ~GateFile() override { --open; }
    void shutter(bool on) {
        {
            std::lock_guard lock(mu);
            shut = on;
        }
        cv.notify_all();
    }
    bool read(uint64_t off, uint8_t* dst, size_t n, std::string* why) const override {
        std::unique_lock lock(mu);
        if (throws) throw std::bad_alloc();
        if (failures_left) {
            --failures_left;
            std::memset(dst, 0xAB, n / 2);
            return *why = "transient read error", false;
        }
        if (shut) {
            ++waiting;
            cv.wait_for(lock, std::chrono::seconds(10), [this] { return !shut; });  // bounded: a read on the game thread fails, not hangs
        }
        if (off + n > bytes.size()) return *why = "it is shorter than when the mod loaded", false;
        std::memcpy(dst, bytes.data() + off, n);
        return true;
    }
};

static bool eventually(const std::function<bool()>& done) {
    for (int i = 0; i < 10000; ++i) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return done();
}
static bool completed(const OVERLAPPED* ov, DWORD n) {
    std::lock_guard lock(posted_mu);
    for (const Packet& p : posted)
        if (p.ov == ov) return p.n == n;
    return false;
}

// The game reads Kiln's container (joined before these) where the blobs are in mods' files.
static void file_reads(HANDLE kiln, HANDLE port) {
    static const uint8_t ram[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    auto a = std::make_shared<GateFile>("mod: a", 5000, 11);
    auto b = std::make_shared<GateFile>("mod: b", 70000, 57);
    auto* snap = new ka::ContentSnap{{{4096, sizeof ram, ram},
                                      {16384, a->bytes.size(), nullptr, nullptr, a},
                                      {32768, b->bytes.size(), nullptr, nullptr, b}}};
    ka::g_content.store(snap);
    const auto equal = [](const uint8_t* got, const GateFile& f, size_t from, size_t n) {
        return std::memcmp(got, f.bytes.data() + from, n) == 0;
    };
    // the hook the way the game calls it: FALSE with ERROR_IO_PENDING, then one packet on the port
    const auto pends = [](HANDLE h, uint64_t off, uint8_t* buf, DWORD n, OVERLAPPED* ov) {
        std::memset(ov, 0, sizeof *ov);
        ov->Offset = static_cast<DWORD>(off);
        DWORD got = 77;
        last_error = 0;
        return ka::hk_ReadFile(h, buf, n, &got, ov) == FALSE && last_error == ERROR_IO_PENDING && got == 0;
    };
    {
        posted.clear();
        std::vector<uint8_t> buf(1000, 0xEE);
        OVERLAPPED ov{};
        inspect_gate = true;
        check(pends(kiln, 16384 + 300, buf.data(), 1000, &ov), "file.pends: a read of a blob in a file pends");
        check(eventually([&] { return completed(&ov, 1000); }) && posted.size() == 1 && posted[0].port == port &&
                  ov.Internal == 0 && ov.InternalHigh == 1000 && equal(buf.data(), *a, 300, 1000),
              "file.completed: a worker fills the game's buffer and queues one completion on the queue's port");
        check(ka::answers().ordinary.finished(ka::g_read_generation, std::chrono::steady_clock::now() + std::chrono::seconds(2)) &&
              !gate_busy.exchange(false), "file.log: the worker logs outside the delivery gate");
        inspect_gate = false;
        uint8_t small[8];
        OVERLAPPED sync_ov{};
        check(read(kiln, 4096, small, sizeof small, &sync_ov) && small[7] == 8, "file.ram: a read of blobs in memory is answered at once, as before");
        std::vector<uint8_t> wide(16384 + 200 - 4096, 0xEE);
        OVERLAPPED wide_ov{};
        check(pends(kiln, 4096, wide.data(), static_cast<DWORD>(wide.size()), &wide_ov) &&
                  eventually([&] { return completed(&wide_ov, static_cast<DWORD>(wide.size())); }) &&
                  std::memcmp(wide.data(), ram, 8) == 0 && wide[8] == 0 && equal(wide.data() + 16384 - 4096, *a, 0, 200),
              "file.mixed: one read over a blob in memory and one in a file gets both, zeros between");
        std::vector<uint8_t> both(32768 + 20 - 16384);
        OVERLAPPED both_ov{};
        check(pends(kiln, 16384, both.data(), static_cast<DWORD>(both.size()), &both_ov) &&
                  eventually([&] { return completed(&both_ov, static_cast<DWORD>(both.size())); }) &&
                  ka::answers().ordinary.finished(ka::g_read_generation, std::chrono::steady_clock::now() + std::chrono::seconds(2)) &&
                  logged.back().find("mod: b (20 bytes)") != std::string::npos,
              "file.parts: the second file is also reported, for its own range");
    }
    {
        posted.clear();
        constexpr int kGameThreads = 8, kEach = 150;
        std::atomic<int> wrong{0};
        std::vector<std::thread> game;
        for (int t = 0; t < kGameThreads; ++t)
            game.emplace_back([&, t] {
                std::vector<uint8_t> buf(4096);
                OVERLAPPED ov{};
                for (int i = 0; i < kEach; ++i) {
                    const GateFile& f = (t + i) % 2 ? *a : *b;
                    const uint64_t at = (t + i) % 2 ? 16384 : 32768;
                    const size_t from = static_cast<size_t>(t * 131 + i * 17) % (f.bytes.size() - buf.size());
                    std::memset(&ov, 0, sizeof ov);
                    ov.Offset = static_cast<DWORD>(at + from);
                    ka::hk_ReadFile(kiln, buf.data(), static_cast<DWORD>(buf.size()), nullptr, &ov);
                    if (!eventually([&] { return completed(&ov, static_cast<DWORD>(buf.size())); }) || !equal(buf.data(), f, from, buf.size())) ++wrong;
                    std::lock_guard lock(posted_mu);  // this OVERLAPPED is used again
                    std::erase_if(posted, [&](const Packet& p) { return p.ov == &ov; });
                }
            });
        for (auto& g : game) g.join();
        check(wrong == 0, "file.parallel: " + std::to_string(kGameThreads * kEach) + " reads from " + std::to_string(kGameThreads) +
                              " threads each got their own bytes and one completion");
    }
    {
        posted.clear();
        a->shutter(true);
        std::vector<uint8_t> slow(500), fast(500);
        OVERLAPPED slow_ov{}, fast_ov{};
        check(pends(kiln, 16384, slow.data(), 500, &slow_ov) && eventually([&] { return a->waiting.load() > 0; }),
              "file.slow: the game's thread is back while the drive is still reading");
        check(pends(kiln, 32768, fast.data(), 500, &fast_ov) && eventually([&] { return completed(&fast_ov, 500); }) &&
                  !completed(&slow_ov, 500),
              "file.slow-others: other reads are answered meanwhile");
        a->shutter(false);
        check(eventually([&] { return completed(&slow_ov, 500); }) && equal(slow.data(), *a, 0, 500), "file.slow-done: and the slow one ends");
    }
    {
        posted.clear();
        ka::unreadable.clear();
        std::vector<uint8_t> buf(600, 0xEE);
        OVERLAPPED ov{};
        a->failures_left = 1;
        check(pends(kiln, 16384 + 111, buf.data(), 600, &ov) && eventually([&] { return completed(&ov, 600); }) &&
              equal(buf.data(), *a, 111, 600) && posted.size() == 1 && ka::unreadable.empty(),
              "file.retry: recover the entire range after a partial failure with one completion");
        posted.clear();
        const std::vector<uint8_t> whole = a->bytes;
        a->bytes.resize(100);
        check(pends(kiln, 16384, buf.data(), 600, &ov) && eventually([&] { return completed(&ov, 600); }) && ov.Internal == 0 &&
                  std::all_of(buf.begin(), buf.end(), [](uint8_t c) { return c == 0; }),
              "file.short: a file cut short gives zeros, never a part of the blob, and the read still completes");
        std::lock_guard lock(ka::unreadable_mu);
        check(ka::unreadable.size() == 1 && ka::unreadable[0].find("mod: a: it is shorter") == 0, "file.short-said: the file and why are reported");
        a->bytes = whole;
    }
    {
        posted.clear();
        std::vector<uint8_t> buf(256, 0xEE);
        OVERLAPPED ov{};
        ka::g_close_hook = false;
        check(!pends(kiln, 16384, buf.data(), 256, &ov) && ov.Internal == 0 && posted.empty(),
              "file.hook: an unguarded queue cannot submit file reads");
        ka::g_close_hook = true;
        const int before = a->waiting.load();
        a->shutter(true);
        check(pends(kiln, 16384, buf.data(), 256, &ov) && eventually([&] { return a->waiting.load() > before; }),
              "file.hook: a read started while the close hook was installed");
        ka::g_close_hook = false;
        a->shutter(false);
        check(ka::answers().ordinary.finished(ka::g_read_generation.load(), std::chrono::steady_clock::now() + std::chrono::seconds(2)) &&
                  buf[0] == 0xEE && ov.Internal == 0x103 && posted.empty(),
              "file.hook: no delivery after another DLL removes the close hook");
        check(logged.back().find("close hook changed") != std::string::npos,
              "file.hook-lost: a pending read without a safe completion leaves a warning");
        ka::g_close_hook = true;
        a->throws = true;
        check(pends(kiln, 16384, buf.data(), 256, &ov) && eventually([&] { return completed(&ov, 256); }) &&
              std::all_of(buf.begin(), buf.end(), [](auto x) { return x == 0; }), "file.exception: still completes");
        a->throws = false;
        posted.clear();
        ka::SoundNote note{true, {}};
        snap->extents[1].note = &note;
        check(pends(kiln, 16384, buf.data(), 256, &ov) && eventually([&] { return completed(&ov, 256); }) &&
              equal(buf.data(), *a, 0, 256), "file.note: a failed diagnostic does not lose bytes");
        check(ka::answers().ordinary.finished(ka::g_read_generation.load(), std::chrono::steady_clock::now() + std::chrono::seconds(2)),
              "file.note: worker retired");
        snap->extents[1].note = nullptr;
    }
    {
        // the mod is unloaded (its snapshot replaced and deleted) while a worker reads its file
        posted.clear();
        b->shutter(true);
        std::vector<uint8_t> buf(800);
        OVERLAPPED ov{};
        check(pends(kiln, 32768 + 40, buf.data(), 800, &ov) && eventually([&] { return b->waiting.load() > 0; }), "file.unload: reading");
        const std::vector<uint8_t> expect(b->bytes.begin() + 40, b->bytes.begin() + 840);
        static const ka::ContentSnap none{};
        ka::g_content.store(&none);
        delete snap;
        std::weak_ptr<GateFile> held = b;
        a.reset();
        b.reset();
        check(eventually([] { return GateFile::open == 1; }), "file.unload-held: the file being read stays open; the others are closed");
        if (auto live = held.lock()) live->shutter(false);  // the worker may drop its last reference during notify_all
        check(eventually([&] { return completed(&ov, 800); }) && std::memcmp(buf.data(), expect.data(), 800) == 0 &&
                  eventually([] { return GateFile::open == 0; }),
              "file.unload-done: the read gets the bytes, and then the file is closed");
    }
    {
        // Close with one running and one queued on the same handle. The second close must not wait again.
        using namespace std::chrono_literals;
        posted.clear();
        auto c = std::make_shared<GateFile>("mod: c", 900, 3);
        ka::ContentSnap held_snap{{{16384, c->bytes.size(), nullptr, nullptr, c}}};
        ka::g_content.store(&held_snap);
        c->shutter(true);
        std::vector<uint8_t> buf(900, 0xEE), queued(900, 0xEE);
        OVERLAPPED ov{}, waiting{};
        auto& a = ka::answers();
        a.limit = 200ms;
        const auto generation = ka::g_read_generation.load();
        check(pends(kiln, 16384, buf.data(), 900, &ov) && eventually([&] { return c->waiting.load() > 0; }) &&
              pends(kiln, 16384, queued.data(), 900, &waiting), "file.close: reading and queued");
        const int closes = closes_done.load();
        std::thread closing([&] { ka::hk_CloseHandle(port); });
        check(eventually([&] { return !ka::g_file.load() && !ka::g_port.load(); }) && closes_done.load() == closes,
              "file.close-waits: retire the pair before waiting for a running read");
        ka::hk_CloseHandle(kiln);
        check(closes_done.load() == closes + 1 && c->waiting == 1, "file.timeout: concurrent close does not wait, queued read never starts");
        closing.join();
        check(ka::g_read_generation == generation + 1 && closes_done == closes + 2, "file.once: second close only reaches Windows");
        // Both handles reused, even the same addresses now belong to someone else.
        next_handles = {kiln};
        ka::hk_CreateFileW(kKiln, GENERIC_READ, 1, nullptr, OPEN_EXISTING, 0x60000080, nullptr);
        ka::hk_CreateIoCompletionPort(kiln, port, 9, 0);
        ov.Internal = waiting.Internal = 44;
        DWORD done = 73;
        check(ka::serve_read(kiln, generation, buf.data(), 900, &done, &ov) == ka::Answer::Failed && done == 73,
              "file.stale: a reader delayed before admission cannot enter the new queue");
        c->shutter(false);
        check(a.ordinary.finished(generation, std::chrono::steady_clock::now() + 2s) && posted.empty() &&
              ov.Internal == 44 && waiting.Internal == 44 && buf[0] == 0xEE && queued[0] == 0xEE,
              "file.late: neither buffer, OVERLAPPED nor port touched after timeout");
        check(pends(kiln, 16384, buf.data(), 900, &ov) && eventually([&] { return completed(&ov, 900); }) &&
              buf == c->bytes, "file.reopen: a new request works");
        ka::hk_CloseHandle(kiln);
        ka::g_content.store(nullptr);
    }
}

static void scheduling() {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    static auto* q = new ka::ReadQueue(true, 150ms);
    check(q->start(), "queue.start: workers available");
    std::mutex mu;
    std::condition_variable cv;
    bool hold = true;
    auto delayed = [&] {
        std::unique_lock lock(mu);
        cv.wait(lock, [&] { return !hold; });
    };
    auto release = [&] {
        std::lock_guard lock(mu);
        hold = false;
        cv.notify_one();
    };
    auto accept = [] { return true; };
    std::atomic<bool> started{false}, rescued{false};
    std::vector<int> order;
    q->post(1, 1, 10, [&] { started = true; delayed(); }, accept);
    check(eventually([&] { return started.load(); }), "queue.sorted: first file started");
    auto add = [&](int id, uintptr_t file, int offset) { q->post(1, file, offset, [&, id] { order.push_back(id); }, accept); };
    add(4, 2, 30);
    add(5, 3, 1);
    add(3, 2, 20);
    add(2, 1, 90);
    add(6, 1, 5);
    add(1, 1, 20);
    release();
    check(q->finished(1, Clock::now() + 3s) && order == std::vector<int>{1,2,3,4,5,6},
          "queue.sorted: forward then the oldest file, offsets in order");
    hold = false;
    check(!q->post(2, 1, 0, [&] { order.clear(); }, [] { return false; }) &&
          q->post(2, 1, 0, [] { throw 123; }, accept) && q->finished(2, Clock::now() + 2s) && order.size() == 6,
          "queue.failure: failed admission never runs and a throw retires the running job");
    hold = true;
    started = false;
    q->post(3, 1, 0, [&] { started = true; delayed(); }, accept);
    check(eventually([&] { return started.load(); }), "queue.stall: hard disk blocked");
    q->post(3, 2, 0, [&] { rescued = true; }, accept);
    check(eventually([&] { return rescued.load(); }), "queue.stall: another file progresses despite the hung drive");
    release();
    check(q->finished(3, Clock::now() + 2s), "queue.stall: normal service resumes");
}

int main() {
    scheduling();
    static const uint8_t blob[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    static const ka::ContentSnap snap{{{4096, sizeof blob, blob}}};
    ka::g_content.store(&snap);
    uint8_t buf[16];
    OVERLAPPED ov{};

    // 1. The game's first open of Kiln's container (client 27234833: handle 0x1584, flags 0x2000080) is never answered.
    next_handles = {H(0x1584)};
    HANDLE first = ka::hk_CreateFileW(kKiln, 0x80000000u, 1, nullptr, 3, 0x2000080, nullptr);
    check(first == H(0x1584) && ka::g_file.load() == nullptr && logged.size() == 1 &&
              logged[0].find("opened Kiln's container") != std::string::npos,
          "container.open: an open of the path is said in kiln.log, and is not Kiln's container yet");
    check(read(first, 0, buf, sizeof buf, &ov) && real_reads.size() == 1 && real_reads[0] == first && posted.empty() && buf[0] == 0xAB,
          "container.open: a read of a handle that never joined the port is the file's own (before: Kiln answered it)");
    ka::hk_CloseHandle(first);
    check(real_closes.size() == 1 && real_closes[0] == first, "container.close: the close reaches the import");

    // 2. The queue's completion port gets the value back (the log: "joined the IO completion port 0000000000001584").
    next_handles = {H(0x1584)};
    HANDLE port = ka::hk_CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
    check(port == H(0x1584) && ka::g_file.load() == nullptr && ka::g_port.load() == nullptr,
          "container.port: the new port with the closed handle's value is not Kiln's container");

    // 3. A game container joins with its index: passed through.
    next_handles = {H(0x2000)};
    HANDLE game = ka::hk_CreateFileW(kGame, 0x80000000u, 1, nullptr, 3, 0x60000080, nullptr);
    ka::hk_CreateIoCompletionPort(game, port, 0, 0);
    check(ka::g_file.load() == nullptr && ka::g_port.load() == nullptr, "container.join: a game container that joins is not Kiln's");

    next_handles = {H(0x164B)};
    HANDLE racing = ka::hk_CreateFileW(kKiln, GENERIC_READ, 1, nullptr, OPEN_EXISTING, 0x60000080, nullptr);
    ka::g_CreateIoCompletionPort = [](HANDLE, HANDLE p, ULONG_PTR, DWORD) -> HANDLE {
        check_gate();
        if (!gate_busy.load()) ka::hk_CloseHandle(p);
        return p;
    };
    ka::hk_CreateIoCompletionPort(racing, H(0x160A), 5, 0);
    check(!gate_busy.exchange(false) && !ka::g_port.load() && !ka::g_file.load(),
          "container.join: an import that closes the port cannot publish a dead pair");
    ka::g_CreateIoCompletionPort = &ka::fake_CreateIoCompletionPort;
    ka::hk_CloseHandle(racing);

    // 4. Kiln's container (#56 after 56 game containers) opens overlapped and joins: from now on it is answered.
    next_handles = {H(0x164C)};
    HANDLE kiln = ka::hk_CreateFileW(kKiln, 0x80000000u, 1, nullptr, 3, 0x60000080, nullptr);
    check(ka::hk_CreateIoCompletionPort(kiln, port, 56, 0) == port && ka::g_file.load() == kiln && ka::g_port.load() == port &&
              ka::g_port_key.load() == 56 && logged.back().find("joined the IO completion port") != std::string::npos,
          "container.join: Kiln's container that joins the port is answered (port and key kept)");
    real_reads.clear();
    std::memset(buf, 0xEE, sizeof buf);
    check(read(kiln, 4096 - 4, buf, sizeof buf, &ov) && real_reads.empty(), "container.read: a read of the joined handle is Kiln's");
    check(ka::ReadGuard::visits && !ka::ReadGuard::readers, "container.read: the IOCP read released its snapshot");
    const uint8_t want[16] = {0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 0, 0, 0, 0};
    check(std::memcmp(buf, want, sizeof want) == 0 && ov.Internal == 0 && ov.InternalHigh == sizeof buf,
          "container.read: the bytes at the offset the OVERLAPPED names, zeros around them");
    check(posted.size() == 1 && posted[0].port == port && posted[0].key == 56 && posted[0].ov == &ov && posted[0].n == sizeof buf,
          "container.read: one completion on the queue's port with the container's key and the game's OVERLAPPED");
    check(read(game, 0, buf, sizeof buf, &ov) && real_reads.size() == 1 && real_reads[0] == game && posted.size() == 1,
          "container.read: a game container's read reaches the import");

    // A streamed sound's blob (2026-12-22): the read that covers it is told to its note, with the bytes answered of it.
    static ka::SoundNote note;
    static const ka::ContentSnap with_sound{{{4096, sizeof blob, blob}, {32768, sizeof blob, blob, &note}}};
    ka::g_content.store(&with_sound);
    OVERLAPPED sound_ov{};
    const auto posted_was = posted;
    const auto reads_was = real_reads;
    check(read(kiln, 4096, buf, sizeof buf, &sound_ov) && note.answered.empty() && read(game, 32768, buf, sizeof buf, &sound_ov) &&
              note.answered.empty(),
          "container.sound: another blob's read and a game container's say nothing of the sound");
    check(read(kiln, 32768, buf, sizeof buf, &sound_ov) && note.answered == std::vector<uint64_t>{sizeof blob} && buf[0] == 1,
          "container.sound: a read of the sound's blob tells its note the bytes answered");
    ka::g_content.store(&snap);
    posted = posted_was;
    real_reads = reads_was;

    // 5. The game closes Kiln's container; a later file that gets the same value reads its own bytes.
    ka::hk_CloseHandle(kiln);
    check(ka::g_file.load() == nullptr && logged.back().find("closed Kiln's container") != std::string::npos &&
              real_closes.back() == kiln,
          "container.close: a closed container handle is forgotten before the import closes it");
    next_handles = {H(0x164C)};
    HANDLE save = ka::hk_CreateFileW(kSave, 0x80000000u, 1, nullptr, 3, 0x80, nullptr);
    real_reads.clear();
    check(save == kiln && read(save, 0, buf, sizeof buf, &ov) && real_reads.size() == 1 && buf[0] == 0xAB && posted.size() == 1,
          "container.reuse: a later file with the closed container's value reads its own bytes (before: Kiln's zeros + a packet)");

    // 6. A closed candidate's value that another file gets and joins to a port is not adopted.
    next_handles = {H(0x3000)};
    HANDLE cand = ka::hk_CreateFileW(kKiln, 0x80000000u, 1, nullptr, 3, 0x60000080, nullptr);
    ka::hk_CloseHandle(cand);
    next_handles = {H(0x3000)};
    HANDLE other = ka::hk_CreateFileW(kGame, 0x80000000u, 1, nullptr, 3, 0x60000080, nullptr);
    ka::hk_CreateIoCompletionPort(other, port, 7, 0);
    check(other == cand && ka::g_file.load() == nullptr, "container.reuse: a closed open's value joined by another file is not Kiln's");

    // 7. The port closing forgets it; a null or invalid handle closes as before.
    ka::g_port.store(port);
    ka::hk_CloseHandle(port);
    check(ka::g_port.load() == nullptr, "container.close: a closed port is forgotten");
    const size_t closes = real_closes.size();
    ka::hk_CloseHandle(nullptr);
    ka::hk_CloseHandle(INVALID_HANDLE_VALUE);
    check(real_closes.size() == closes + 2, "container.close: null and INVALID_HANDLE_VALUE reach the import");

    // 8. dev.33 assets.disk_container: the game's ring open of Kiln's disk file (GENERIC_READ, FILE_SHARE_READ,
    //    NO_BUFFERING | OVERLAPPED: client 27234833 0xf64d5b) also shares writing, so Kiln's own write handle and the game's
    //    coexist; only that path; its reads are the file's own (never answered by Kiln); its close is forgotten.
    real_shares.clear();
    next_handles = {H(0x4000)};
    HANDLE before = ka::hk_CreateFileW(L"C:\\Game\\kiln\\data\\assets\\kiln-content-7-a.dat", 0x80000000u, 1, nullptr, 3, 0x60000080, nullptr);
    check(before == H(0x4000) && real_shares.back() == 1 && ka::g_disk_open.load() == nullptr,
          "disk.share: before the decision took the disk file its path opens as the game asked");
    ka::hk_CloseHandle(before);
    ka::g_disk_path = L"C:\\Game\\kiln\\data\\assets\\kiln-content-7-a.dat";
    ka::g_disk_on.store(true);
    next_handles = {H(0x4080)};
    HANDLE early = ka::hk_CreateFileW(ka::g_disk_path.c_str(), GENERIC_READ, 1, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | FILE_FLAG_NO_BUFFERING, nullptr);
    check(!ka::g_disk_open.load(), "disk.open: an unrelated overlapped read before queue creation is ignored");
    ka::hk_CloseHandle(early);
    ka::disk::Container file(nullptr, "test");
    ka::disk::active().store(&file);
    ka::g_disk_admitting = true;
    next_handles = {H(0x4070)};
    HANDLE stale = ka::hk_CreateFileW(ka::g_disk_path.c_str(), GENERIC_READ, 1, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | FILE_FLAG_NO_BUFFERING, nullptr);
    check(!ka::g_disk_open.load(), "disk.open: an open outside the opening state is ignored");
    ka::hk_CloseHandle(stale);
    file.transition(ka::disk::Queue::Opening);
    next_handles = {H(0x4081)};
    std::thread unrelated([] {
        ka::hk_CreateFileW(ka::g_disk_path.c_str(), GENERIC_READ, 1, nullptr, OPEN_EXISTING, 0x60000080, nullptr);
    });
    unrelated.join();
    check(!ka::g_disk_open.load(), "disk.open: another thread cannot supply the queue's handle");
    ka::hk_CloseHandle(H(0x4081));
    next_handles = {H(0x4090)};
    HANDLE probe = ka::hk_CreateFileW(ka::g_disk_path.c_str(), GENERIC_READ, 1, nullptr, 3, 0x2000080, nullptr);
    check(!ka::g_disk_open.load(), "disk.open: an initial probe is not the queue's read handle");
    ka::hk_CloseHandle(probe);
    next_handles = {H(0x4091)};
    HANDLE buffered = ka::hk_CreateFileW(ka::g_disk_path.c_str(), GENERIC_READ, 1, nullptr, 3, FILE_FLAG_OVERLAPPED, nullptr);
    check(!ka::g_disk_open.load(), "disk.open: a buffered read cannot qualify the unbuffered queue");
    ka::hk_CloseHandle(buffered);
    next_handles = {H(0x4100)};
    HANDLE disk = ka::hk_CreateFileW(L"c:/game/kiln/data/assets/KILN-CONTENT-7-a.dat", 0x80000000u, 1, nullptr, 3, 0x60000080, nullptr);
    check(disk == H(0x4100) && real_shares.back() == (1u | FILE_SHARE_WRITE) && ka::g_disk_open.load() == disk,
          "disk.share: the game's open of Kiln's disk file shares writing too (Kiln's handle writes it)");
    ka::g_disk_admitting = false;
    next_handles = {H(0x4110)};
    HANDLE late = ka::hk_CreateFileW(ka::g_disk_path.c_str(), GENERIC_READ, 1, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | FILE_FLAG_NO_BUFFERING, nullptr);
    ka::hk_CloseHandle(late);
    check(ka::g_disk_open.load() == disk, "disk.open: an unrelated later open and close cannot replace the queue handle");
    next_handles = {H(0x4200)};
    HANDLE g2 = ka::hk_CreateFileW(kGame, 0x80000000u, 1, nullptr, 3, 0x60000080, nullptr);
    check(g2 == H(0x4200) && real_shares.back() == 1u, "disk.share: a game container still opens sharing reading only");
    real_reads.clear();
    const unsigned visits = ka::ReadGuard::visits;
    check(read(disk, 0, buf, sizeof buf, &ov) && real_reads.size() == 1 && real_reads[0] == disk && buf[0] == 0xAB,
          "disk.read: a read of the disk file is the file's own (Kiln never answers it)");
    check(ka::ReadGuard::visits == visits, "disk.read: the file read bypassed the in-memory snapshot");
    file.transition(ka::disk::Queue::Live);
    ka::g_container_index = 2;
    ka::hk_CloseHandle(disk);
    check(file.queue() == ka::disk::Queue::Closed && ka::g_container_index == 0xFFFF, "disk.close: retire the map index and capability");
    check(ka::g_disk_open.load() == nullptr, "disk.close: the game's close of the disk file is forgotten");
    ka::disk::Container duplicate(nullptr, "test");
    ka::disk::active().store(&duplicate);
    duplicate.transition(ka::disk::Queue::Opening);
    ka::g_disk_admitting = true;
    next_handles = {H(0x4300), H(0x4301)};
    for (int i = 0; i < 2; ++i)
        ka::hk_CreateFileW(ka::g_disk_path.c_str(), GENERIC_READ, 1, nullptr, OPEN_EXISTING, 0x60000080, nullptr);
    check(duplicate.queue() == ka::disk::Queue::Ambiguous && !ka::g_disk_open.load(),
          "disk.open: two qualifying readers cannot identify a single queue handle");
    ka::disk::active().store(nullptr);
    ka::g_disk_admitting = false;

    // 9. 0.2.0-dev.33.13, Ultimate ASI Loader loaded before Kiln: at boot its CreateFileW hook was in the game's import slot,
    //    so Kiln's hook calls on through it (install_content_hooks keeps what the slot held). Later UAL writes back what it
    //    saved there, Windows' own function, over Kiln's hook: the game opens Kiln's container past Kiln, the open never
    //    becomes Kiln's, and its reads are the empty file's (mods' models invisible). The slot check before the queue puts
    //    Kiln's hook back, calling on through Windows' own function: the next open, its port join and its reads are Kiln's.
    {
        using CreateFileWFn = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
        ka::g_disk_on.store(false);
        ka::g_file.store(nullptr);
        ka::g_port.store(nullptr);
        // the game exe's import slots, as the game calls them (CreateIoCompletionPort and ReadFile stay Kiln's)
        CreateFileWFn iat_CreateFileW = &ka::hk_CreateFileW;
        auto* const iat_port = &ka::hk_CreateIoCompletionPort;
        ka::g_CreateFileW = &ual_CreateFileW;  // Kiln's `next` from boot: what the slot held before Kiln's hook
        next_handles = {H(0x5100)};
        HANDLE port2 = iat_port(INVALID_HANDLE_VALUE, nullptr, 0, 0);
        iat_CreateFileW = &ka::fake_CreateFileW;  // UAL puts Windows' own function back
        const uint32_t opens = ka::g_container_opens.load();
        next_handles = {H(0x5000)};
        HANDLE missed = iat_CreateFileW(kKiln, GENERIC_READ, 1, nullptr, OPEN_EXISTING, 0x60000080, nullptr);
        iat_port(missed, port2, 57, 0);
        real_reads.clear();
        posted.clear();
        check(missed == H(0x5000) && ka::g_container_opens.load() == opens && ka::g_file.load() == nullptr && ka::g_port.load() == nullptr,
              "ual.put_back: the game opens Kiln's container past Kiln's hook: Kiln never sees it, its port join is not Kiln's");
        check(read(missed, 4096, buf, 8, &ov) && real_reads.size() == 1 && buf[0] == 0xAB && posted.empty(),
              "ual.put_back: its reads are the empty file's (before this fix: mods' models invisible)");
        ka::hk_CloseHandle(missed);

        // the slot check before the queue (reassert_content_imports): Windows' own function in the slot is put back
        const ka::SlotResult r = ka::reassert_slot(reinterpret_cast<const void*>(iat_CreateFileW), &ka::hk_CreateFileW,
                                                   &ka::fake_CreateFileW, &ka::g_CreateFileW, [&](void* v) {
                                                       iat_CreateFileW = reinterpret_cast<CreateFileWFn>(v);
                                                       return true;
                                                   });
        check(r.state == ka::SlotState::PutBack && r.written && iat_CreateFileW == &ka::hk_CreateFileW &&
                  ka::g_CreateFileW == &ka::fake_CreateFileW,
              "ual.rehook: Kiln's hook back in the slot, calling on through Windows' own function (not UAL's stale hook)");
        check(ka::check_slot(reinterpret_cast<const void*>(iat_port), reinterpret_cast<const void*>(&ka::hk_CreateIoCompletionPort),
                             reinterpret_cast<const void*>(&ka::fake_CreateIoCompletionPort)) == ka::SlotState::Ours,
              "ual.rehook: a slot that is still Kiln's is left as it is");

        const int ual_before = ual_calls;
        next_handles = {H(0x5200)};
        HANDLE kiln2 = iat_CreateFileW(kKiln, GENERIC_READ, 1, nullptr, OPEN_EXISTING, 0x60000080, nullptr);
        check(kiln2 == H(0x5200) && ka::g_container_opens.load() == opens + 1 && ual_calls == ual_before,
              "ual.rehook: the next open is Kiln's again (counted), through Windows' own function");
        check(iat_port(kiln2, port2, 57, 0) == port2 && ka::g_file.load() == kiln2 && ka::g_port.load() == port2 &&
                  ka::g_port_key.load() == 57,
              "ual.rehook: it joins the completion port: Kiln's container");
        real_reads.clear();
        posted.clear();
        std::memset(buf, 0xEE, sizeof buf);
        check(read(kiln2, 4096 - 4, buf, sizeof buf, &ov) && real_reads.empty() && std::memcmp(buf, want, sizeof want) == 0 &&
                  posted.size() == 1 && posted[0].port == port2 && posted[0].key == 57,
              "ual.rehook: ReadFile serves Kiln's blob, with a completion on the queue's port");

        // a DLL that hooked after Kiln (it calls on to Kiln's hook) is foreign: left in the slot, and Kiln still sees opens
        CreateFileWFn chained = &late_CreateFileW;
        int writes = 0;
        const ka::SlotResult f = ka::reassert_slot(reinterpret_cast<const void*>(chained), &ka::hk_CreateFileW, &ka::fake_CreateFileW,
                                                   &ka::g_CreateFileW, [&](void*) {
                                                       ++writes;
                                                       return true;
                                                   });
        next_handles = {H(0x5300)};
        HANDLE via = chained(kKiln, GENERIC_READ, 1, nullptr, OPEN_EXISTING, 0x60000080, nullptr);
        check(f.state == ka::SlotState::Foreign && !f.written && writes == 0 && ka::g_CreateFileW == &ka::fake_CreateFileW &&
                  via == H(0x5300) && late_calls == 1 && ka::g_container_opens.load() == opens + 2,
              "ual.foreign: a DLL that chains to Kiln's hook is never overwritten, and Kiln still sees the open through it");
        ka::hk_CloseHandle(via);
        ka::hk_CloseHandle(kiln2);
    }

    // 10. blobs in mods' files
    {
        ka::g_disk_on.store(false);
        next_handles = {H(0x6100)};
        HANDLE port3 = ka::hk_CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
        ka::g_CreateFileW = &ka::fake_CreateFileW;
        next_handles = {H(0x6000)};
        HANDLE kiln3 = ka::hk_CreateFileW(kKiln, GENERIC_READ, 1, nullptr, OPEN_EXISTING, 0x60000080, nullptr);
        inspect_gate = true;
        ka::hk_CreateIoCompletionPort(kiln3, port3, 9, 0);
        inspect_gate = false;
        check(!gate_busy.exchange(false), "file.join: neither the next import nor the logger runs under the gate");
        check(ka::g_file.load() == kiln3, "file.container: joined");
        file_reads(kiln3, port3);
    }
    return failures ? 1 : 0;
}
