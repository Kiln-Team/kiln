// SPDX-License-Identifier: MIT
// kiln.assets: portable worker queue for reads of a mod's files. No game memory or file I/O under the queue lock.
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <list>
#include <mutex>
#include <thread>

namespace ka {

class ReadQueue {
    using Clock = std::chrono::steady_clock;
    struct Job {
        uint64_t generation;
        uintptr_t file;
        uint64_t offset;
        std::function<void()> run;
    };
    std::mutex mu_;
    std::condition_variable changed_;
    std::list<Job> jobs_, discarded_;
    std::mutex start_mu_;
    std::atomic<unsigned> workers_{0};
    struct Running {
        uint64_t generation = 0;
        uintptr_t file = 0;
        Clock::time_point started{};
    } running_[4];
    const bool sorted_;
    const std::chrono::milliseconds stall_;
    uintptr_t last_ = 0;
    uint64_t offset_ = 0;

    // Avoid tying up the other threads behind a stuck synchronous Windows file handle. On a hard disk,
    // continue forwards, then start at the lowest offset of the file that has waited longest.
    auto next() {
        auto oldest = jobs_.end(), forward = jobs_.end();
        for (auto i = jobs_.begin(); i != jobs_.end(); ++i) {
            bool busy = false;
            for (const auto& r : running_) if (r.generation && r.file == i->file) busy = true;
            if (busy) continue;
            if (!sorted_) return i;
            if (oldest == jobs_.end() || (i->file == oldest->file && i->offset < oldest->offset)) oldest = i;
            if (i->file == last_ && i->offset >= offset_ && (forward == jobs_.end() || i->offset < forward->offset))
                forward = i;
        }
        return forward == jobs_.end() ? oldest : forward;
    }

    void run(unsigned slot) {
        std::unique_lock lock(mu_);
        for (;;) {
            if (!discarded_.empty()) {
                // Releasing the final reference can itself close a file on a stuck drive. Keep that
                // off the game's closing thread and outside both locks. Never invoke a retired job.
                auto drop = std::move(discarded_.front().run);
                discarded_.pop_front();
                lock.unlock();
                drop = nullptr;
                lock.lock();
                continue;
            }
            if (jobs_.empty()) {
                changed_.wait(lock);
                continue;
            }
            if (sorted_) {
                // A second thread sleeps unless one physical read has taken unusually long. Never flood a
                // rotating disk with parallel seeks just because the queue is deep.
                const Running& other = running_[1 - slot];
                if (other.generation && Clock::now() < other.started + stall_) {
                    changed_.wait_until(lock, other.started + stall_);
                    continue;
                }
            }
            const auto it = next();
            if (it == jobs_.end()) {
                changed_.wait(lock);
                continue;
            }
            Job job = std::move(*it);
            jobs_.erase(it);
            running_[slot] = {job.generation, job.file, Clock::now()};
            last_ = job.file;
            offset_ = job.offset;
            lock.unlock();
            try {
                job.run();
            } catch (...) {
                // Neither an exception nor releasing a file can strand a running slot or terminate the process.
            }
            job.run = nullptr;
            lock.lock();
            running_[slot] = {};
            changed_.notify_all();
        }
    }

public:
    explicit ReadQueue(bool sorted = false, std::chrono::milliseconds stall = std::chrono::seconds(2))
        : sorted_(sorted), stall_(stall) {}

    // Starting a Windows thread can take the loader lock. Never start one under either delivery lock.
    bool start() {
        if (workers_.load()) return true;
        std::lock_guard starting(start_mu_);
        while (workers_ < (sorted_ ? 2u : 4u)) {
            try {
                std::thread(&ReadQueue::run, this, workers_.load()).detach();
            } catch (...) {
                break;
            }
            ++workers_;
        }
        return workers_.load() != 0;
    }

    // The caller holds the container gate. Allocate before setting STATUS_PENDING, publish only on success.
    template<class Pending>
    bool post(uint64_t generation, uintptr_t file, uint64_t offset, std::function<void()> job, Pending pending) {
        std::lock_guard lock(mu_);
        if (!workers_.load()) return false;
        jobs_.push_back({generation, file, offset, std::move(job)});
        if (!pending()) {
            jobs_.pop_back();
            return false;
        }
        changed_.notify_all();
        return true;
    }

    size_t discard() {
        std::lock_guard lock(mu_);
        const auto count = jobs_.size();
        discarded_.splice(discarded_.end(), jobs_);
        last_ = 0;
        changed_.notify_all();
        return count;
    }

    bool finished(uint64_t generation, Clock::time_point until) {
        std::unique_lock lock(mu_);
        return changed_.wait_until(lock, until, [&] {
            for (const auto& r : running_) if (r.generation == generation) return false;
            for (const auto& j : jobs_) if (j.generation == generation) return false;
            return true;
        });
    }
};

}  // namespace ka
