// SPDX-License-Identifier: MIT
// Model benchmark of a single spinning hard disk (12 ms per head jump, 120 MB/s sequential, uncached)
// shared between kiln.assets' file-backed blob reads (blob_file.h, read_queue.h) and the game's own
// container streaming. This is a discrete-arm timing model, not a real disk or OS cache.
//
// Workload parameters:
//   - Blob sizes from docs/re/resources.md (85 KiB 256x256 BC7 icons), docs/re/audio.md (~276 KiB mean
//     streamed QOA sound, up to >1.5 MiB), docs/re/models.md (RenderModel renderData) and
//     tests/content_file_win.cpp (256 KiB max chunk read).
//   - Assumed (not traced in exe disassembly): async IO in-flight window of 16 reads per stream,
//     chunk size 256 KiB for blobs larger than 256 KiB, 6 concurrent mod asset loaders interleaving
//     chunk requests, and 1 active game container reader sharing the same physical disk arm.
#include "../blob_file.h"
#include "../read_queue.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using Micros = std::chrono::microseconds;

constexpr uint64_t kKiB = 1024;
constexpr double kSeekMs = 12.0;               // head jump + rotational latency
constexpr double kSeqBytesPerSec = 120.0e6;    // 120 MB/s contiguous transfer
constexpr size_t kChunkBytes = 256 * kKiB;     // assumed max chunk size (matches content_file_win.cpp)
constexpr size_t kInFlightMod = 16;            // assumed async IO in-flight window for mod reads
constexpr size_t kInFlightGame = 16;           // assumed async IO in-flight window for game reads

inline uint8_t pattern_byte(uint32_t file_id, uint64_t off) {
    return static_cast<uint8_t>((file_id * 37u + (off >> 12) * 17u + (off & 0xFFu)) ^ 0x5Au);
}

// One physical spinning disk arm shared by every reader (mod workers and game streaming).
// Strict FIFO ticket queue so OS thread wakeups do not distort fairness between readers.
class HddArm {
    std::mutex mu_;
    std::condition_variable cv_;
    uint64_t next_ticket_ = 0;
    uint64_t serving_ = 0;

    uint32_t last_file_ = UINT32_MAX;
    uint64_t last_end_ = 0;
    Clock::time_point arm_free_{};
    bool arm_started_ = false;

    uint64_t mod_seeks_ = 0;
    uint64_t game_seeks_ = 0;
    uint64_t mod_bytes_ = 0;
    uint64_t game_bytes_ = 0;
    double total_service_ms_ = 0.0;

public:
    void reset() {
        std::lock_guard lock(mu_);
        last_file_ = UINT32_MAX;
        last_end_ = 0;
        arm_started_ = false;
        mod_seeks_ = game_seeks_ = 0;
        mod_bytes_ = game_bytes_ = 0;
        total_service_ms_ = 0.0;
    }

    // Executes one uncached read on the shared arm, sleeping in real time for seek + transfer.
    void read(uint32_t file_id, uint64_t off, uint8_t* dst, size_t n, bool is_game) {
        std::unique_lock lock(mu_);
        const uint64_t my_ticket = next_ticket_++;
        cv_.wait(lock, [&] { return serving_ == my_ticket; });

        const bool jumped = (file_id != last_file_) || (off != last_end_);
        const double seek_ms = jumped ? kSeekMs : 0.0;
        const double xfer_ms = (static_cast<double>(n) / kSeqBytesPerSec) * 1000.0;
        const double svc_ms = seek_ms + xfer_ms;

        if (jumped) {
            if (is_game) ++game_seeks_;
            else ++mod_seeks_;
        }
        if (is_game) game_bytes_ += n;
        else mod_bytes_ += n;
        total_service_ms_ += svc_ms;

        last_file_ = file_id;
        last_end_ = off + n;

        const auto now = Clock::now();
        if (!arm_started_ || now > arm_free_) arm_free_ = now;
        const auto wait_us = Micros(static_cast<int64_t>(std::llround(svc_ms * 1000.0)));
        const auto done_at = arm_free_ + wait_us;
        arm_free_ = done_at;
        arm_started_ = true;

        lock.unlock();
        if (dst && n) {
            dst[0] = pattern_byte(file_id, off);
            dst[n / 2] = pattern_byte(file_id, off + n / 2);
            dst[n - 1] = pattern_byte(file_id, off + n - 1);
        }
        std::this_thread::sleep_until(done_at);
        lock.lock();
        ++serving_;
        lock.unlock();
        cv_.notify_all();
    }

    struct Stats {
        uint64_t mod_seeks, game_seeks, mod_bytes, game_bytes;
        double service_ms;
    };
    Stats stats() {
        std::lock_guard lock(mu_);
        return {mod_seeks_, game_seeks_, mod_bytes_, game_bytes_, total_service_ms_};
    }
};

// A ka::BlobFile backed by HddArm (models WinBlobFile on an uncached spinning disk).
class HddBlobFile final : public ka::BlobFile {
    HddArm* arm_;
    uint32_t file_id_;
    uint64_t size_;

public:
    HddBlobFile(HddArm* arm, uint32_t file_id, uint64_t size, std::string label)
        : BlobFile(std::move(label)), arm_(arm), file_id_(file_id), size_(size) {}

    bool read(uint64_t off, uint8_t* dst, size_t n, std::string* why) const override {
        if (off > size_ || n > size_ - off) {
            if (why) *why = "short read";
            return false;
        }
        arm_->read(file_id_, off, dst, n, /*is_game=*/false);
        return true;
    }
};

// Parameterized FIFO worker queue (same policy as ka::ReadQueue, configurable worker count).
class PoolQueue {
    std::mutex mu_;
    std::condition_variable work_, idle_;
    std::deque<std::function<void()>> jobs_;
    std::vector<std::thread> threads_;
    unsigned running_ = 0;
    bool stop_ = false;

    void worker() {
        std::unique_lock lock(mu_);
        for (;;) {
            work_.wait(lock, [this] { return stop_ || !jobs_.empty(); });
            if (stop_ && jobs_.empty()) return;
            auto job = std::move(jobs_.front());
            jobs_.pop_front();
            ++running_;
            lock.unlock();
            job();
            job = nullptr;
            lock.lock();
            if (!--running_ && jobs_.empty()) idle_.notify_all();
        }
    }

public:
    explicit PoolQueue(unsigned n_workers) {
        threads_.reserve(n_workers);
        for (unsigned i = 0; i < n_workers; ++i) threads_.emplace_back([this] { worker(); });
    }
    ~PoolQueue() {
        {
            std::lock_guard lock(mu_);
            stop_ = true;
        }
        work_.notify_all();
        for (auto& t : threads_) t.join();
    }
    void post(std::function<void()> job) {
        {
            std::lock_guard lock(mu_);
            jobs_.push_back(std::move(job));
        }
        work_.notify_one();
    }
    void drain() {
        std::unique_lock lock(mu_);
        idle_.wait(lock, [this] { return jobs_.empty() && running_ == 0; });
    }
};

// Single worker taking waiting reads sorted by file and offset: continues the current file in
// ascending offset order while chunks are queued (avoiding extra seeks), then moves to the oldest
// waiting file at its lowest queued offset (avoiding wrap-around starvation across files).
class SortedWorkerQueue {
    struct Item {
        uint32_t file_id;
        uint64_t off;
        uint64_t len;
        uint64_t seq;
        std::function<void()> job;
    };
    std::mutex mu_;
    std::condition_variable work_, idle_;
    std::vector<Item> jobs_;
    std::thread thread_;
    uint64_t next_seq_ = 0;
    uint32_t cur_file_ = UINT32_MAX;
    uint64_t cur_off_ = 0;
    bool running_ = false;
    bool stop_ = false;

    size_t pick_next_locked() const {
        size_t cont = SIZE_MAX;
        for (size_t i = 0; i < jobs_.size(); ++i) {
            if (jobs_[i].file_id == cur_file_ && jobs_[i].off >= cur_off_) {
                if (cont == SIZE_MAX || jobs_[i].off < jobs_[cont].off ||
                    (jobs_[i].off == jobs_[cont].off && jobs_[i].seq < jobs_[cont].seq))
                    cont = i;
            }
        }
        if (cont != SIZE_MAX) return cont;
        size_t oldest = 0;
        for (size_t i = 1; i < jobs_.size(); ++i)
            if (jobs_[i].seq < jobs_[oldest].seq) oldest = i;
        const uint32_t target_file = jobs_[oldest].file_id;
        size_t best = oldest;
        for (size_t i = 0; i < jobs_.size(); ++i) {
            if (jobs_[i].file_id != target_file) continue;
            if (jobs_[i].off < jobs_[best].off ||
                (jobs_[i].off == jobs_[best].off && jobs_[i].seq < jobs_[best].seq))
                best = i;
        }
        return best;
    }

    void worker() {
        std::unique_lock lock(mu_);
        for (;;) {
            work_.wait(lock, [this] { return stop_ || !jobs_.empty(); });
            if (stop_ && jobs_.empty()) return;
            const size_t idx = pick_next_locked();
            Item it = std::move(jobs_[idx]);
            jobs_.erase(jobs_.begin() + static_cast<std::ptrdiff_t>(idx));
            cur_file_ = it.file_id;
            cur_off_ = it.off + it.len;
            running_ = true;
            lock.unlock();
            it.job();
            it.job = nullptr;
            lock.lock();
            running_ = false;
            if (jobs_.empty()) idle_.notify_all();
        }
    }

public:
    SortedWorkerQueue() : thread_([this] { worker(); }) {}
    ~SortedWorkerQueue() {
        {
            std::lock_guard lock(mu_);
            stop_ = true;
        }
        work_.notify_all();
        thread_.join();
    }
    void post(uint32_t file_id, uint64_t off, uint64_t len, std::function<void()> job) {
        {
            std::lock_guard lock(mu_);
            jobs_.push_back({file_id, off, len, next_seq_++, std::move(job)});
        }
        work_.notify_one();
    }
    void drain() {
        std::unique_lock lock(mu_);
        idle_.wait(lock, [this] { return jobs_.empty() && !running_; });
    }
};

struct ReadReq {
    uint32_t file_id;
    uint64_t off;
    size_t size;
    std::shared_ptr<const HddBlobFile> file;  // non-null for mod reads
};

// Mod burst: 28 blobs (icons 85 KiB, streamed sounds 256-512 KiB, models/textures 512-2048 KiB),
// split into 256 KiB chunks with 6 concurrent loaders interleaving requests.
std::vector<ReadReq> make_mod_mixed(HddArm* arm, uint32_t first_file_id,
                                    std::vector<std::shared_ptr<const HddBlobFile>>* out_files) {
    const size_t sizes_kib[28] = {
        85, 85, 85, 85,
        256, 280, 320, 384, 448, 512,
        512, 640, 768, 768, 896, 1024, 1024, 1024, 1024, 1280,
        1536, 1536, 1536, 1792, 1792, 2048, 2048, 2048,
    };
    struct PendingBlob {
        uint32_t file_id;
        uint64_t off;
        uint64_t total;
        std::shared_ptr<const HddBlobFile> file;
    };
    std::vector<PendingBlob> blobs;
    blobs.reserve(28);
    for (size_t i = 0; i < 28; ++i) {
        const size_t idx = (i * 11 + 3) % 28;
        const uint64_t sz = sizes_kib[idx] * kKiB;
        const uint32_t fid = first_file_id + static_cast<uint32_t>(i);
        auto f = std::make_shared<HddBlobFile>(arm, fid, sz, "mod: blob_" + std::to_string(i));
        out_files->push_back(f);
        blobs.push_back({fid, 0, sz, std::move(f)});
    }
    std::vector<ReadReq> reqs;
    std::deque<size_t> active;
    size_t next_blob = 0;
    while (next_blob < blobs.size() && active.size() < 6) active.push_back(next_blob++);
    while (!active.empty()) {
        const size_t bi = active.front();
        active.pop_front();
        PendingBlob& b = blobs[bi];
        const size_t take = static_cast<size_t>(std::min<uint64_t>(kChunkBytes, b.total - b.off));
        reqs.push_back({b.file_id, b.off, take, b.file});
        b.off += take;
        if (b.off < b.total) active.push_back(bi);
        else if (next_blob < blobs.size()) active.push_back(next_blob++);
    }
    return reqs;
}

// Game container burst: 20 blobs across enshrouded_NNN.dat, each blob's 256 KiB chunks issued
// consecutively (so uncontested streaming pays 1 seek per blob, while interleaving with mod
// workers breaks sequentiality and adds seeks to the game's own reads too).
std::vector<ReadReq> make_game_mixed(uint32_t first_file_id) {
    const size_t sizes_kib[20] = {
        85, 85, 256, 280, 384, 512, 512, 640, 768, 768,
        1024, 1024, 1024, 1280, 1536, 1536, 1792, 1792, 2048, 2048,
    };
    std::vector<ReadReq> reqs;
    for (size_t i = 0; i < 20; ++i) {
        const size_t idx = (i * 7 + 1) % 20;
        const uint64_t sz = sizes_kib[idx] * kKiB;
        const uint32_t fid = first_file_id + static_cast<uint32_t>(i);
        for (uint64_t off = 0; off < sz; off += kChunkBytes) {
            const size_t take = static_cast<size_t>(std::min<uint64_t>(kChunkBytes, sz - off));
            reqs.push_back({fid, off, take, nullptr});
        }
    }
    return reqs;
}

// Single-chunk small-file burst (1 read per file, 85..256 KiB): no intra-file chunks to coalesce.
std::vector<ReadReq> make_small_workload(HddArm* arm, uint32_t first_file_id, bool is_mod,
                                         std::vector<std::shared_ptr<const HddBlobFile>>* out_files) {
    const size_t sizes_kib[4] = {85, 128, 192, 256};
    std::vector<ReadReq> reqs;
    reqs.reserve(48);
    for (size_t i = 0; i < 48; ++i) {
        const uint64_t sz = sizes_kib[(i + (is_mod ? 1 : 0)) % 4] * kKiB;
        const uint32_t fid = first_file_id + static_cast<uint32_t>(i);
        std::shared_ptr<const HddBlobFile> f;
        if (is_mod) {
            f = std::make_shared<HddBlobFile>(arm, fid, sz, "mod: small_" + std::to_string(i));
            out_files->push_back(f);
        }
        reqs.push_back({fid, 0, static_cast<size_t>(sz), std::move(f)});
    }
    return reqs;
}

enum class Mode { Memory, ReadQueue4, Workers2, Workers1, Sorted1 };

const char* mode_name(Mode m) {
    switch (m) {
        case Mode::Memory: return "memory (before 467)";
        case Mode::ReadQueue4: return "467 (4 workers)";
        case Mode::Workers2: return "467 (2 workers)";
        case Mode::Workers1: return "467 (1 worker)";
        case Mode::Sorted1: return "1 sorted worker";
    }
    return "?";
}

struct Summary {
    const char* name;
    double makespan_ms = 0.0;
    double all_p50_ms = 0.0, all_max_ms = 0.0;
    double mod_p50_ms = 0.0, mod_p95_ms = 0.0, mod_max_ms = 0.0, mod_makespan_ms = 0.0;
    double game_p50_ms = 0.0, game_p95_ms = 0.0, game_max_ms = 0.0, game_makespan_ms = 0.0;
    uint64_t mod_seeks = 0, game_seeks = 0;
    uint64_t bad_bytes = 0;
};

double percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const double idx = p * static_cast<double>(v.size() - 1);
    const size_t lo = static_cast<size_t>(idx);
    const size_t hi = std::min(lo + 1, v.size() - 1);
    const double frac = idx - static_cast<double>(lo);
    return v[lo] * (1.0 - frac) + v[hi] * frac;
}

double ms_between(Clock::time_point a, Clock::time_point b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
}

// game_pace_ms == 0: full burst (all game requests queued up to kInFlightGame at t=0).
// game_pace_ms > 0: steady streaming (a new game read arrives every game_pace_ms).
Summary run_mode(Mode mode, const std::vector<ReadReq>& mod_reqs, const std::vector<ReadReq>& game_reqs,
                 HddArm* arm, double game_pace_ms) {
    arm->reset();
    std::vector<double> mod_waits(mod_reqs.size(), 0.0);
    std::vector<double> game_waits(game_reqs.size(), 0.0);
    std::atomic<uint64_t> bad_bytes{0};

    std::unique_ptr<PoolQueue> pool;
    std::unique_ptr<SortedWorkerQueue> sorted;
    if (mode == Mode::Workers2) pool = std::make_unique<PoolQueue>(2);
    else if (mode == Mode::Workers1) pool = std::make_unique<PoolQueue>(1);
    else if (mode == Mode::Sorted1) sorted = std::make_unique<SortedWorkerQueue>();

    std::vector<std::vector<uint8_t>> mod_bufs(kInFlightMod, std::vector<uint8_t>(kChunkBytes));
    std::vector<uint8_t> mem_src(kChunkBytes, 0x33);
    std::vector<uint8_t> game_buf(kChunkBytes);

    std::mutex start_mu;
    std::condition_variable start_cv;
    bool go = false;
    Clock::time_point t0{};
    Clock::time_point mod_end{}, game_end{};

    std::thread game_thread([&] {
        {
            std::unique_lock lock(start_mu);
            start_cv.wait(lock, [&] { return go; });
        }
        std::vector<Clock::time_point> submitted(game_reqs.size());
        size_t next_submit = 0;
        if (game_pace_ms <= 0.0) {
            const auto now = Clock::now();
            while (next_submit < game_reqs.size() && next_submit < kInFlightGame) submitted[next_submit++] = now;
        }
        for (size_t i = 0; i < game_reqs.size(); ++i) {
            if (game_pace_ms > 0.0) {
                const auto target = t0 + Micros(static_cast<int64_t>(std::llround(static_cast<double>(i) * game_pace_ms * 1000.0)));
                const auto now = Clock::now();
                if (target > now) std::this_thread::sleep_until(target);
                submitted[i] = target;
            }
            const ReadReq& r = game_reqs[i];
            arm->read(r.file_id, r.off, game_buf.data(), r.size, /*is_game=*/true);
            const auto done = Clock::now();
            if (game_buf[0] != pattern_byte(r.file_id, r.off) ||
                game_buf[r.size - 1] != pattern_byte(r.file_id, r.off + r.size - 1)) {
                bad_bytes.fetch_add(1, std::memory_order_relaxed);
            }
            game_waits[i] = ms_between(submitted[i], done);
            if (game_pace_ms <= 0.0 && next_submit < game_reqs.size()) submitted[next_submit++] = done;
        }
        game_end = Clock::now();
    });

    std::thread mod_thread([&] {
        {
            std::unique_lock lock(start_mu);
            start_cv.wait(lock, [&] { return go; });
        }
        std::mutex slot_mu;
        std::condition_variable slot_cv;
        std::deque<size_t> free_slots;
        for (size_t s = 0; s < kInFlightMod; ++s) free_slots.push_back(s);
        size_t completed = 0;

        for (size_t i = 0; i < mod_reqs.size(); ++i) {
            size_t slot = 0;
            {
                std::unique_lock lock(slot_mu);
                slot_cv.wait(lock, [&] { return !free_slots.empty(); });
                slot = free_slots.front();
                free_slots.pop_front();
            }
            const ReadReq& r = mod_reqs[i];
            const auto t_sub = Clock::now();
            uint8_t* dst = mod_bufs[slot].data();

            if (mode == Mode::Memory) {
                std::memcpy(dst, mem_src.data(), r.size);
                dst[0] = pattern_byte(r.file_id, r.off);
                dst[r.size - 1] = pattern_byte(r.file_id, r.off + r.size - 1);
                mod_waits[i] = ms_between(t_sub, Clock::now());
                std::lock_guard lock(slot_mu);
                free_slots.push_back(slot);
                ++completed;
                continue;
            }

            std::function<void()> job = [&, i, slot, t_sub, dst, r] {
                std::string why;
                const bool ok = r.file->read(r.off, dst, r.size, &why);
                const auto done = Clock::now();
                if (!ok || dst[0] != pattern_byte(r.file_id, r.off) ||
                    dst[r.size - 1] != pattern_byte(r.file_id, r.off + r.size - 1)) {
                    bad_bytes.fetch_add(1, std::memory_order_relaxed);
                }
                mod_waits[i] = ms_between(t_sub, done);
                {
                    std::lock_guard lock(slot_mu);
                    free_slots.push_back(slot);
                    ++completed;
                }
                slot_cv.notify_one();
            };

            if (mode == Mode::ReadQueue4) {
                if (!ka::read_queue().post(job)) job();
            } else if (pool) {
                pool->post(std::move(job));
            } else {
                sorted->post(r.file_id, r.off, r.size, std::move(job));
            }
        }

        {
            std::unique_lock lock(slot_mu);
            slot_cv.wait(lock, [&] { return completed == mod_reqs.size(); });
        }
        if (mode == Mode::ReadQueue4) ka::read_queue().drain(std::chrono::seconds(60));
        else if (pool) pool->drain();
        else if (sorted) sorted->drain();
        mod_end = Clock::now();
    });

    {
        std::lock_guard lock(start_mu);
        t0 = Clock::now();
        go = true;
    }
    start_cv.notify_all();

    game_thread.join();
    mod_thread.join();

    const auto all_end = std::max(mod_end, game_end);
    const auto st = arm->stats();
    Summary s;
    s.name = mode_name(mode);
    s.makespan_ms = ms_between(t0, all_end);
    s.mod_makespan_ms = ms_between(t0, mod_end);
    s.game_makespan_ms = ms_between(t0, game_end);
    std::vector<double> all_waits;
    all_waits.reserve(mod_waits.size() + game_waits.size());
    all_waits.insert(all_waits.end(), mod_waits.begin(), mod_waits.end());
    all_waits.insert(all_waits.end(), game_waits.begin(), game_waits.end());
    s.all_p50_ms = percentile(all_waits, 0.50);
    s.all_max_ms = percentile(all_waits, 1.00);
    s.mod_p50_ms = percentile(mod_waits, 0.50);
    s.mod_p95_ms = percentile(mod_waits, 0.95);
    s.mod_max_ms = percentile(mod_waits, 1.00);
    s.game_p50_ms = percentile(game_waits, 0.50);
    s.game_p95_ms = percentile(game_waits, 0.95);
    s.game_max_ms = percentile(game_waits, 1.00);
    s.mod_seeks = st.mod_seeks;
    s.game_seeks = st.game_seeks;
    s.bad_bytes = bad_bytes.load();
    return s;
}

void run_scenario(const char* title, const std::vector<ReadReq>& mod_reqs, const std::vector<ReadReq>& game_reqs,
                  HddArm* arm, double game_pace_ms) {
    uint64_t mod_bytes = 0, game_bytes = 0;
    for (const auto& r : mod_reqs) mod_bytes += r.size;
    for (const auto& r : game_reqs) game_bytes += r.size;
    std::printf("\n=== %s ===\n", title);
    std::printf("  Mod:  %zu reads (%.1f MiB), in-flight %zu | Game: %zu reads (%.1f MiB), %s\n",
                mod_reqs.size(), mod_bytes / 1048576.0, kInFlightMod,
                game_reqs.size(), game_bytes / 1048576.0,
                game_pace_ms > 0.0 ? "1 read / 40 ms" : "burst (in-flight 16)");
    std::printf("%-20s | %8s | %7s %7s | %7s %7s | %7s %7s | %8s %7s %7s | %5s %5s\n",
                "Configuration", "All (ms)", "AllP50", "AllMax", "ModP50", "ModMax", "GamP50", "GamMax", "GamAll", "GamSlow", "GP50x", "MSeek", "GSeek");
    std::printf("---------------------+----------+-----------------+-----------------+-----------------+--------------------------+------------\n");

    const Mode modes[] = {Mode::Memory, Mode::ReadQueue4, Mode::Workers2, Mode::Workers1, Mode::Sorted1};
    double base_game_ms = 0.0;
    double base_game_p50 = 0.0;
    int fails = 0;
    for (Mode m : modes) {
        const Summary s = run_mode(m, mod_reqs, game_reqs, arm, game_pace_ms);
        if (m == Mode::Memory) {
            base_game_ms = s.game_makespan_ms;
            base_game_p50 = s.game_p50_ms;
        }
        const double slow_all = base_game_ms > 0.0 ? s.game_makespan_ms / base_game_ms : 1.0;
        const double slow_p50 = base_game_p50 > 0.0 ? s.game_p50_ms / base_game_p50 : 1.0;
        std::printf("%-20s | %8.0f | %7.0f %7.0f | %7.0f %7.0f | %7.0f %7.0f | %8.0f %6.2fx %6.2fx | %5llu %5llu\n",
                    s.name, s.makespan_ms, s.all_p50_ms, s.all_max_ms, s.mod_p50_ms, s.mod_max_ms,
                    s.game_p50_ms, s.game_max_ms, s.game_makespan_ms, slow_all, slow_p50,
                    static_cast<unsigned long long>(s.mod_seeks), static_cast<unsigned long long>(s.game_seeks));
        std::fflush(stdout);
        if (s.bad_bytes) ++fails;
    }
    if (fails) {
        std::printf("FAIL: byte verification failed in %d configuration(s)\n", fails);
        std::exit(1);
    }
}

}  // namespace

int main() {
    std::printf("HDD model: 1 shared arm, %.0f ms jump, %.0f MB/s sequential, uncached (model, not a real disk)\n",
                kSeekMs, kSeqBytesPerSec / 1.0e6);
    HddArm arm;

    std::vector<std::shared_ptr<const HddBlobFile>> mixed_files;
    const auto mixed_mod = make_mod_mixed(&arm, 1000, &mixed_files);
    const auto mixed_game = make_game_mixed(2000);
    run_scenario("Scenario 1: Simultaneous scene burst (28 mod blobs + 20 game blobs, 256 KiB chunks)",
                 mixed_mod, mixed_game, &arm, 0.0);

    std::vector<std::shared_ptr<const HddBlobFile>> travel_files;
    const auto travel_mod = make_mod_mixed(&arm, 3000, &travel_files);
    std::vector<ReadReq> travel_game(mixed_game.begin(), mixed_game.begin() + std::min<size_t>(40, mixed_game.size()));
    run_scenario("Scenario 2: Mod burst during steady game streaming (28 mod blobs + 40 game reads @ 1/40 ms)",
                 travel_mod, travel_game, &arm, 40.0);

    std::vector<std::shared_ptr<const HddBlobFile>> small_files;
    const auto small_mod = make_small_workload(&arm, 5000, true, &small_files);
    const auto small_game = make_small_workload(&arm, 6000, false, nullptr);
    run_scenario("Scenario 3: Small single-chunk burst (48 mod files + 48 game reads, 85..256 KiB)",
                 small_mod, small_game, &arm, 0.0);

    std::printf("\nPASS bench_hdd_model: all configurations verified\n");
    return 0;
}
