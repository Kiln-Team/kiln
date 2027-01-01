// SPDX-License-Identifier: MIT
// vram_return_core.h (when Kiln asks) and vram_return.h (on which device, and the ask itself) over a fake driver that
// counts every call. No game, GPU or Wine. What the ask does on a real card: vram_return_gpu_test.cpp.
#include <cstdio>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#define VK_NO_PROTOTYPES
#include "vram_return_fake.h"

using namespace kui::vram;

static int g_checks = 0, g_failures = 0;
#define CHECK(x)                                                        \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(x)) ++g_failures, std::printf("FAIL line %d: %s\n", __LINE__, #x); \
    } while (0)

// ---- the rule ----------------------------------------------------------------------------------------------------------
namespace rule_tests {
constexpr uint64_t kBudget = 10'000 * kMiB;
constexpr uint64_t roomy(uint64_t mib = 4'000) { return kBudget - mib * kMiB; }  // the usage that leaves this much room

// Looks twice a second from `from` up to and with `to`; the first time it says "ask", or 0.
uint64_t first_ask(Rule& r, uint64_t from, uint64_t to, uint64_t usage, uint64_t budget = kBudget) {
    for (uint64_t t = from; t <= to; t += 500)
        if (r.look_due(t) && r.look(t, budget, usage)) return t;
    return 0;
}

void room() {
    Rule r;
    CHECK(first_ask(r, 1'000, 60'000, roomy()) == 6'000);  // five seconds after the first look with room, not before
    Rule full;
    CHECK(!first_ask(full, 1'000, 600'000, roomy(0)) && !full.off());
    Rule edge;
    CHECK(!first_ask(edge, 1'000, 600'000, roomy(512)));  // has to be above 512 MiB
    Rule above;
    CHECK(above.look(0, kBudget, roomy(512) - 1) == false && first_ask(above, 500, 60'000, roomy(512) - 1) == 5'000);
    Rule over;
    CHECK(!first_ask(over, 1'000, 60'000, kBudget + 2'000 * kMiB));  // more used than the budget says: no room, no wrap
    Rule unread;
    CHECK(!first_ask(unread, 1'000, 60'000, 0, 0));  // no budget to read: never
}

void without_a_break() {
    Rule r;
    CHECK(!first_ask(r, 1'000, 5'500, roomy()));
    CHECK(!r.look(6'000, kBudget, roomy(100)));  // full for one look: the five seconds begin anew
    CHECK(first_ask(r, 6'500, 60'000, roomy()) == 11'500);
    Rule unread;
    CHECK(!first_ask(unread, 1'000, 5'500, roomy()));
    CHECK(!unread.look(6'000, 0, 0));
    CHECK(first_ask(unread, 6'500, 60'000, roomy()) == 11'500);
    Rule gap;  // nobody looked for more than two seconds (a loading screen without a picture): anew
    CHECK(!first_ask(gap, 1'000, 5'000, roomy()));
    CHECK(!gap.look(7'001, kBudget, roomy()));
    CHECK(first_ask(gap, 7'501, 60'000, roomy()) == 12'001);
    Rule slow;  // two seconds between looks are still fine
    CHECK(!slow.look(1'000, kBudget, roomy()) && !slow.look(3'000, kBudget, roomy()) && !slow.look(5'000, kBudget, roomy()));
    CHECK(slow.look(7'000, kBudget, roomy()));
    Rule anew;
    CHECK(!first_ask(anew, 1'000, 5'500, roomy()));
    anew.restart();
    CHECK(first_ask(anew, 6'000, 60'000, roomy()) == 11'000);
}

void look_times() {
    Rule r;
    CHECK(r.look_due(0) && r.look_due(77));
    (void)r.look(77, kBudget, roomy(0));
    CHECK(!r.look_due(77) && !r.look_due(576) && r.look_due(577));
    r.stop();
    CHECK(!r.look_due(100'000) && !r.look(100'000, kBudget, roomy()));
}

void between_asks() {
    Rule r;  // nothing came back and the room stays what it was: every five minutes, and it never counts as a return
    uint64_t t = first_ask(r, 1'000, 60'000, roomy());
    CHECK(t == 6'000 && !r.asked(t, true, 0, 0.3));
    for (int i = 0; i < 100; ++i) {
        const uint64_t next = first_ask(r, t + 500, t + 1'000'000, roomy());
        CHECK(next == t + 300'000);
        if (next != t + 300'000) break;
        CHECK(!r.asked(t = next, true, 64 * kMiB - 1, 99.9));
    }
    CHECK(!r.off() && r.returns() == 0);
    // more room each time, as programs close or the game leaves a world: every 30 seconds, for as long as it takes
    for (uint64_t mib = 4'064; mib < 9'900; mib += 64) {
        const uint64_t next = first_ask(r, t + 500, t + 1'000'000, roomy(mib));
        CHECK(next == t + 30'000);
        if (next != t + 30'000) break;
        CHECK(!r.asked(t = next, true, 0, 0.3));
    }
    CHECK(!r.off() && r.returns() == 0);
}

// The time from an ask that brought nothing at 4,000 MiB of room to the next one, with this room meanwhile and then.
uint64_t next_after_nothing(uint64_t meanwhile_mib, uint64_t then_mib) {
    Rule r;
    const uint64_t t = first_ask(r, 1'000, 60'000, roomy());
    CHECK(!r.asked(t, true, 0, 0.3));
    CHECK(!first_ask(r, t + 500, t + 20'000, roomy(meanwhile_mib)));
    return first_ask(r, t + 20'500, t + 1'000'000, roomy(then_mib)) - t;
}
void more_room() {
    CHECK(next_after_nothing(4'000, 4'000) == 300'000);
    CHECK(next_after_nothing(4'000, 4'063) == 300'000);
    CHECK(next_after_nothing(4'000, 4'064) == 30'000);  // another program ended
    CHECK(next_after_nothing(0, 4'000) == 30'000);      // the card was full, the program ended
    CHECK(next_after_nothing(0, 600) == 30'000);
    CHECK(next_after_nothing(550, 4'000) == 30'000);    // never below 512 MiB, but too little for a block of 600
    CHECK(next_after_nothing(4'000, 3'000) == 300'000); // the game took memory and it fit
    Rule gap;  // a loading screen without a picture: the card may have been full and empty again in between
    uint64_t t = first_ask(gap, 1'000, 60'000, roomy());
    CHECK(!gap.asked(t, true, 0, 0.3));
    CHECK(first_ask(gap, t + 10'000, t + 1'000'000, roomy()) == t + 30'000);
    Rule anew;  // another device or swapchain
    t = first_ask(anew, 1'000, 60'000, roomy());
    CHECK(!anew.asked(t, true, 0, 0.3));
    anew.restart();
    CHECK(first_ask(anew, t + 500, t + 1'000'000, roomy()) == t + 30'000);
}

// A stop the player sees counts, whatever the driver's numbers say: the game may free memory during it.
void long_stops() {
    Rule r;
    uint64_t t = first_ask(r, 1'000, 60'000, roomy());
    for (uint32_t i = 1; i <= 3; ++i) {
        CHECK(r.asked(t, true, 0, 100.0) && r.returns() == i && r.off() == (i == 3));
        const uint64_t next = first_ask(r, t + 500, t + 1'000'000, roomy(4'000 + i * 1'000));
        CHECK(next == (i == 3 ? 0 : t + 300'000));
        t = next;
    }
}

// A clock that goes back or jumps ahead gives no ask the limits would not give: at most a longer wait.
void clock_jumps() {
    for (const bool returned : {false, true}) {
        const uint64_t wait = returned ? 300'000 : 30'000, start = 10'000'000;
        Rule r;
        const uint64_t t = first_ask(r, start, start + 60'000, roomy());
        CHECK(t == start + 5'000 && r.asked(t, true, returned ? 4'000 * kMiB : 0, 0.3) == returned);
        const uint64_t back = 1'000;  // hours back: the whole wait from there
        CHECK(first_ask(r, back, back + 1'000'000, roomy(6'000)) == back + wait);
    }
    Rule little;  // back by less than one look
    CHECK(!first_ask(little, 10'000, 14'500, roomy()));
    CHECK(little.look_due(14'499) && !little.look(14'499, kBudget, roomy()));
    CHECK(first_ask(little, 14'999, 60'000, roomy()) == 19'499);
    Rule ahead;  // a sleeping PC: five seconds with room from there, and the same number of returns
    uint64_t t = first_ask(ahead, 1'000, 60'000, roomy());
    CHECK(ahead.asked(t, true, 4'000 * kMiB, 500));
    t += 36'000'000;
    CHECK(first_ask(ahead, t, t + 60'000, roomy()) == t + 5'000 && ahead.returns() == 1);
}

void returns() {
    Rule r;  // what came back: five minutes to the next ask, and three of them are all
    uint64_t t = first_ask(r, 1'000, 60'000, roomy());
    CHECK(r.asked(t, true, 64 * kMiB, 8) && r.returns() == 1 && !r.off());
    uint64_t next = first_ask(r, t + 500, t + 1'000'000, roomy());
    CHECK(next == t + 300'000);
    CHECK(!r.asked(t = next, true, 0, 0.3) && r.returns() == 1);  // nothing this time: 30 seconds again once there is more room
    next = first_ask(r, t + 500, t + 1'000'000, roomy(5'000));
    CHECK(next == t + 30'000);
    CHECK(r.asked(t = next, true, 4'000 * kMiB, 500) && r.returns() == 2 && !r.off());
    r.restart();  // a new swapchain or device does not give new returns, nor a shorter wait
    next = first_ask(r, t + 500, t + 1'000'000, roomy());
    CHECK(next == t + 300'000);
    CHECK(r.asked(t = next, true, 4'000 * kMiB, 500) && r.returns() == 3 && r.off());
    CHECK(!first_ask(r, t + 500, t + 10'000'000, roomy()));
}

void failed() {
    Rule r;
    const uint64_t t = first_ask(r, 1'000, 60'000, roomy());
    CHECK(!r.asked(t, false, 4'000 * kMiB, 500) && r.off() && r.returns() == 0);
    CHECK(!first_ask(r, t + 500, t + 10'000'000, roomy()));
}

void all() { room(); without_a_break(); look_times(); between_asks(); more_room(); long_stops(); clock_jumps(); returns(); failed(); }
}  // namespace rule_tests

// ---- the conditions and the ask ----------------------------------------------------------------------------------------
using fake::d;

// A session of `seconds` at 60 pictures a second, as vk.cpp drives it. The number of asks.
struct Run {
    Session session;
    uint64_t now = 0, swapchains = 1;
    int asks = 0, returns = 0;
    void play(double seconds, VkDevice device = fake::kDevice, VkResult present = VK_SUCCESS) {
        for (const uint64_t end = now + static_cast<uint64_t>(seconds * 1000); now < end; now += 16) {
            const auto s = session.after_present(device, present, swapchains, now);
            asks += s.asked, returns += s.returned;
        }
    }
};

// What vk.cpp does for a device the game made: only one that passes every condition is ever in the session.
Why made(Run& r, const fake::Game& g, bool on = true, bool wine = true, Target t = fake::target(), PFN_vkGetPhysicalDeviceProperties2 props = fake::properties) {
    Found f;
    f.on = on, f.wine = wine, f.game = &g.ci, f.properties = props;
    const Why w = check(t, f);
    if (w == Why::ok) r.session.device_made(t);
    return w;
}

// One condition missing: the reason is named, and a minute with room brings not one memory call.
template <class Change>
void no_call(Why want, int line, Change change, bool on = true, bool wine = true) {
    d = {};
    d.outside = 3'000 * kMiB;
    fake::Game g;
    Target t = fake::target();
    PFN_vkGetPhysicalDeviceProperties2 props = fake::properties;
    change(g, t, props);
    Run r;
    const Why got = made(r, g, on, wine, t, props);
    const int reads = d.reads;
    r.play(60);
    g_checks += 3;
    if (got != want) ++g_failures, std::printf("FAIL line %d: the reason is \"%s\"\n", line, why_text(got));
    if (d.takes || d.gives || r.asks) ++g_failures, std::printf("FAIL line %d: %d memory calls\n", line, d.takes + d.gives);
    if (d.reads != reads) ++g_failures, std::printf("FAIL line %d: the budget was read\n", line);
}
#define NO_CALL(why, ...) no_call(why, __LINE__, [](fake::Game& g, Target& t, PFN_vkGetPhysicalDeviceProperties2& props) { (void)g, (void)t, (void)props; __VA_ARGS__; })

void conditions() {
    no_call(Why::switched_off, __LINE__, [](auto&, auto&, auto&) {}, false, true);
    CHECK(d.properties == 0 && d.reads == 0);  // switched off or not Wine: the driver is not even asked what it is
    no_call(Why::not_wine, __LINE__, [](auto&, auto&, auto&) {}, true, false);
    CHECK(d.properties == 0 && d.reads == 0);
    NO_CALL(Why::not_nvidia, d.vendor = 0x1002);
    NO_CALL(Why::not_nvidia, d.id = VK_DRIVER_ID_MESA_NVK);  // the same card on Mesa's driver
    NO_CALL(Why::not_nvidia, d.names_itself = false);
    NO_CALL(Why::not_nvidia, props = nullptr);
    NO_CALL(Why::extensions, g.exts.erase(g.exts.begin() + 1); g.link());
    NO_CALL(Why::extensions, g.exts.pop_back(); g.link());
    NO_CALL(Why::extensions, g.exts.clear(); g.link());
    NO_CALL(Why::extensions, g.priority.memoryPriority = VK_FALSE);
    NO_CALL(Why::extensions, g.pageable.pageableDeviceLocalMemory = VK_FALSE);
    NO_CALL(Why::extensions, g.priority.pNext = nullptr);
    NO_CALL(Why::extensions, g.ci.pNext = nullptr);
    NO_CALL(Why::extensions, g.pageable.pageableDeviceLocalMemory = VK_FALSE; g.pageable.pNext = &g.pageable);  // a chain without an end
    NO_CALL(Why::no_budget, t.memory = nullptr);
    NO_CALL(Why::no_budget, d.budget = 0);
    NO_CALL(Why::no_memory_type, d.no_type = true);
    NO_CALL(Why::no_functions, t.allocate = nullptr);
    NO_CALL(Why::no_functions, t.free = nullptr);
    CHECK(!game_turned_on(nullptr));
}

void comes_back() {
    d = {};
    d.outside = 3'000 * kMiB;
    Run r;
    fake::Game g;
    CHECK(made(r, g) == Why::ok && d.takes == 0);
    r.play(4.9);
    CHECK(r.asks == 0 && d.takes == 0);
    Session::Step step;
    while (!step.asked && r.now < 10'000) step = r.session.after_present(fake::kDevice, VK_SUCCESS, 1, r.now += 16);
    CHECK(step.asked && step.returned && step.ask.result == VK_SUCCESS && r.now < 5'700);
    CHECK(step.ask.back() == 3'000 * kMiB && step.ask.before.room() == 8'000 * kMiB && step.ask.after.usage == 5'000 * kMiB);
    CHECK(step.ask.take_ms >= 0 && step.ask.free_ms >= 0);
    CHECK(d.takes == 1 && d.gives == 1 && d.alive == 0);
    d.outside = 2'000 * kMiB;  // pushed out again: not before five minutes are over
    r.play(299);
    CHECK(d.takes == 1);
    r.play(2);
    CHECK(d.takes == 2 && r.returns == 1);
    d.usage = 2'000 * kMiB, d.outside = 2'000 * kMiB;
    r.play(301);
    CHECK(d.takes == 3 && r.session.rule.returns() == 3);
    d.usage = 2'000 * kMiB, d.outside = 2'000 * kMiB;
    const int reads = d.reads;
    r.play(3'600);
    CHECK(d.takes == 3 && d.reads == reads);  // three times in a session, then nothing at all any more
    CHECK(d.wrong.empty());
}

void nothing_missing() {
    d = {};
    Run r;
    fake::Game g;
    made(r, g);
    r.play(1'000);
    CHECK(r.asks == 4 && d.takes == 4 && d.gives == 4 && r.returns == 0 && !r.session.rule.off());  // after 5 seconds, then every 5 minutes
    CHECK(d.usage == 2'000 * kMiB && d.wrong.empty());
    d.usage = d.budget - 100 * kMiB;  // the card is full
    r.play(600);
    CHECK(d.takes == 4);
    d.usage = 2'000 * kMiB, d.outside = 1'000 * kMiB;  // and has room again
    r.play(6);
    CHECK(d.takes == 5 && r.returns == 1 && d.wrong.empty());
}

// The driver holds the picture up and the game frees as much meanwhile: nothing seems to have come back, but it counts.
void hidden_return() {
    d = {};
    d.in_give = [] { std::this_thread::sleep_for(std::chrono::milliseconds(120)); };
    Run r;
    fake::Game g;
    made(r, g);
    r.play(6);
    CHECK(r.asks == 1 && r.returns == 1 && r.session.rule.returns() == 1);
    r.play(3'600);
    CHECK(r.asks == 3 && d.takes == 3 && r.session.rule.off() && d.wrong.empty());
}

void failed_call() {
    for (const VkResult bad : {VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_TOO_MANY_OBJECTS, VK_ERROR_DEVICE_LOST, VK_INCOMPLETE}) {
        d = {};
        d.answer = bad;
        Run r;
        fake::Game g;
        made(r, g);
        r.play(4);
        Session::Step step;
        while (!step.asked && r.now < 10'000) step = r.session.after_present(fake::kDevice, VK_SUCCESS, 1, r.now += 16);
        CHECK(step.asked && !step.returned && step.ask.result == bad && step.ask.back() == 0);
        d.answer = VK_SUCCESS;
        r.play(3'600);
        CHECK(d.takes == 1 && d.gives == 0 && r.session.rule.off());  // nothing to free, and never again
    }
}

void resize_loss_and_end() {
    fake::Game g;
    d = {};
    Run r;
    made(r, g);
    r.play(4.9);
    ++r.swapchains;  // a new swapchain: five seconds from here
    r.play(4.9);
    CHECK(d.takes == 0);
    r.play(0.016, fake::kDevice, VK_ERROR_OUT_OF_DATE_KHR);  // a present that did not go through: again
    r.play(4.9);
    CHECK(d.takes == 0);
    r.play(10, fake::kDevice, VK_ERROR_OUT_OF_DATE_KHR);  // never after one
    CHECK(d.takes == 0);
    r.play(6, fake::kDevice, VK_SUBOPTIMAL_KHR);  // that one went through
    CHECK(d.takes == 1);

    d = {};
    Run lost;
    made(lost, g);
    lost.play(4);
    lost.play(0.016, fake::kDevice, VK_ERROR_DEVICE_LOST);
    CHECK(lost.session.rule.off());
    lost.play(600);
    CHECK(d.takes == 0);

    d = {};
    Run gone;
    made(gone, g);
    gone.play(4);
    gone.session.device_gone(fake::kDevice);
    const int reads = d.reads;
    gone.play(600);
    CHECK(d.takes == 0 && d.reads == reads);
    made(gone, g);  // the same handle again: a new device, its own five seconds
    gone.play(4.9);
    CHECK(d.takes == 0);
    gone.play(1);
    CHECK(d.takes == 1);
    gone.session.instance_gone(fake::kInstance);
    gone.play(600);
    CHECK(d.takes == 1);

    d = {};
    Run other;  // the game presents on a device Kiln did not see being made
    made(other, g);
    other.play(600, fake::kOther);
    other.play(600, VK_NULL_HANDLE);
    CHECK(d.takes == 0 && d.reads == 1);
    CHECK(d.wrong.empty());
}

int main() {
    rule_tests::all();
    conditions();
    comes_back();
    nothing_missing();
    hidden_return();
    failed_call();
    resize_loss_and_end();
    std::printf("vram_return: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
