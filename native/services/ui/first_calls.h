// SPDX-License-Identifier: MIT
// kiln.ui: the first calls of one kind the game makes through Kiln's Vulkan hooks (vk.cpp CallNote), for kiln.log. A
// start that ends between the game's swapchain and the overlay's first draw ends in the game's first shaders, pipelines
// or presents, where another module may have patched the same functions: with these lines the log names the call it ended
// in. One line before the first call, and one after calls 1, 10, 100 and 1000; every other call costs one count. Plain
// logic: host test tests/first_calls_test.cpp.
#pragma once
#include <atomic>
#include <cstdint>

namespace kui {

class FirstCalls {
public:
    static constexpr uint32_t kLast = 1000;  // no line after it
    // A call begins: true for the first one.
    bool begin() { return begun_.load(std::memory_order_relaxed) == 0 && begun_.exchange(1, std::memory_order_relaxed) == 0; }
    // A call came back: how many did so far when a line is due, else 0.
    uint32_t end() {
        if (ended_.load(std::memory_order_relaxed) >= kLast) return 0;
        const uint32_t n = ended_.fetch_add(1, std::memory_order_relaxed) + 1;
        return n == 1 || n == 10 || n == 100 || n == kLast ? n : 0;
    }

private:
    std::atomic<uint32_t> begun_{0}, ended_{0};
};

}  // namespace kui
