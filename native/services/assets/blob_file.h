// SPDX-License-Identifier: MIT
// kiln.assets: a blob's original, checked file. The store and outstanding requests share ownership.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

namespace ka {

enum class Drive { Unknown, Solid, Rotating, Wine };

struct BlobFile {
    explicit BlobFile(std::string what, Drive medium = Drive::Unknown) : name(std::move(what)), drive(medium) {}
    virtual ~BlobFile() = default;
    virtual bool read(uint64_t off, uint8_t* dst, size_t n, std::string* why) const = 0;
    const std::string name;
    const Drive drive;
    mutable std::atomic<bool> reported{false};  // first successful game read
};

// Includes files in old snapshots and in-flight reads, even across reload. At the limit keep the checked
// bytes instead. Never evict a handle and reopen a name that could now refer to a different installation.
class BlobBudget {
    std::atomic<unsigned> held_{0};
public:
    static constexpr unsigned limit(bool wine) { return wine ? 256 : 4096; }
    unsigned room(bool wine) const {
        const auto used = held_.load();
        return used < limit(wine) ? limit(wine) - used : 0;
    }
    bool take(bool wine) {
        auto used = held_.load();
        while (used < limit(wine)) if (held_.compare_exchange_weak(used, used + 1)) return true;
        return false;
    }
    void release() { --held_; }
};

unsigned blob_file_room();
void report_unreadable(const BlobFile& file, const std::string& why);

}  // namespace ka
