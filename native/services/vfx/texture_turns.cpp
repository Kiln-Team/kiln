// SPDX-License-Identifier: MIT
#include "texture_turns.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <utility>

namespace kvx::texpool {
namespace {

// The answers of the pool's allocator that mean "no room".
constexpr uint8_t kNoNode = 0x26, kNoRoom = 0x27;  // kiln-game-value: kept: the same on six builds; vfx/TextureTryCreate and vfx/TextureSetError are compared whole (texture_turns_sigdb_test.py)
constexpr int64_t kFreePages = 8 + 0x10;           // kiln-game-value: kept: the pool's allocator lies at +8 and counts its free pages at +0x10, as the data store's does (data_store.cpp read_use)
constexpr uint64_t kTextureRecord = 64;            // kiln-game-value: kept: vfx/TextureTryCreate's signature holds the shift by 6 that makes a place from an index
constexpr size_t kRecordMax = 256;                 // an effect's record is read in one go
constexpr uint64_t kPageMax = uint64_t{1} << 20;   // more is no alignment a driver asks for
constexpr uint64_t kStillAsked = 500;              // a waiting picture is asked for every frame: one that is not has been let go

template <class T>
T field(const uint8_t* record, int64_t at) {
    T v;
    std::memcpy(&v, record + at, sizeof v);
    return v;
}

}  // namespace

void Turns::set(const TurnsLayout& at, Access access) {
    at_ = at;
    access_ = std::move(access);
}

void Turns::begin(uintptr_t loader, const std::vector<Effect>& effects, const std::vector<Texture>& textures, uint32_t skip, uint64_t ahead, bool turns) {
    loader_.store(0, std::memory_order_release);
    std::map<std::string_view, uint32_t> number;
    bytes_.clear(), effects_.clear(), users_.clear(), by_index_.clear();
    for (const Texture& t : textures)
        if (number.try_emplace(t.id, static_cast<uint32_t>(bytes_.size())).second) bytes_.push_back(texture_bytes(t, skip) + kDriverRoom);
    users_.resize(bytes_.size());
    for (const Effect& e : effects) {
        Mine mine;
        mine.guid = e.guid;
        for (const std::string& id : e.pictures)
            if (const auto it = number.find(id); it != number.end()) mine.pictures.push_back(it->second);
        std::sort(mine.pictures.begin(), mine.pictures.end());
        mine.pictures.erase(std::unique(mine.pictures.begin(), mine.pictures.end()), mine.pictures.end());
        if (mine.pictures.empty()) continue;  // it takes nothing of the pool
        for (const uint32_t p : mine.pictures) users_[p].push_back(static_cast<uint32_t>(effects_.size()));
        effects_.push_back(std::move(mine));
    }
    sys_ = 0, registered_ = 0, looked_ms_ = 0;
    ahead_ = ahead, turns_ = turns;
    {
        std::lock_guard lock(mu_);
        full_.clear();
        want_ = false;
        room_ = {};
    }
    if (at_.stride > 0 && at_.stride <= static_cast<int64_t>(kRecordMax) && !effects_.empty()) loader_.store(loader, std::memory_order_release);
}

bool Turns::again(uintptr_t loader, uint32_t index, uint64_t now_ms, Attempt* a) {
    if (!loader || loader != loader_.load(std::memory_order_acquire)) return false;
    uintptr_t records = 0;
    if (!get(loader + at_.pool + kFreePages, &a->free_pages) || !get(loader + at_.records, &records) || !records ||
        !get(records + uint64_t{index} * kTextureRecord + at_.generation, &a->generation) ||
        !get(records + uint64_t{index} * kTextureRecord + at_.error, &a->error))
        return false;
    {
        std::lock_guard lock(mu_);
        if (const auto it = full_.find(index); it != full_.end()) {
            if (it->second.generation != a->generation) {
                full_.erase(it);  // another picture has this place now
            } else if (a->free_pages == it->second.free_pages || (a->free_pages < it->second.free_pages && now_ms - it->second.tried < kAskMs)) {
                it->second.asked = now_ms;
                want_ = true;
                return true;
            }
        }
    }
    a->ours = true;
    making_.fetch_add(1);
    if (throwing_.load() && thrower_.load() != std::this_thread::get_id()) overlap_.store(true);
    return false;
}

bool Turns::answer(uintptr_t loader, uint32_t index, uint64_t now_ms, const Attempt& a, bool done) {
    if (!a.ours) return done;
    making_.fetch_sub(1);
    // "No room" is a new error of this call. One from before is a failed read's, which the game leaves there.
    uintptr_t records = 0;
    uint8_t error = 0;
    const uint8_t none = 0;
    const bool refused = done && !a.error && get(loader + at_.records, &records) && records &&
                         get(records + uint64_t{index} * kTextureRecord + at_.error, &error) && (error == kNoRoom || error == kNoNode) &&
                         access_.write(records + uint64_t{index} * kTextureRecord + at_.error, &none, sizeof none);
    std::lock_guard lock(mu_);
    if (!refused) {
        // Also when the game itself says "again": the picture has its room and is being read, so from now on the game is asked every frame,
        // however much is free. Only its own "done" shows the effect.
        full_.erase(index);
        return done;
    }
    const auto [it, fresh] = full_.try_emplace(index);
    Full& f = it->second;
    if (fresh || f.generation != a.generation) f.since = now_ms;
    f.generation = a.generation, f.free_pages = a.free_pages, f.asked = f.tried = now_ms;
    want_ = true;
    return false;
}

// What each effect of the mods holds now.
bool Turns::look(uintptr_t table, std::vector<Hold>* holds) const {
    holds->assign(effects_.size(), Hold::none);
    uint8_t rec[kRecordMax];
    for (size_t e = 0; e < effects_.size(); ++e) {
        if (effects_[e].index < 0) continue;
        if (!access_.read(record(table, static_cast<uint32_t>(effects_[e].index)), rec, static_cast<size_t>(at_.stride))) return false;
        if (!field<uintptr_t>(rec, at_.pictures)) continue;
        (*holds)[e] = field<uint16_t>(rec, at_.refs) ? Hold::used : Hold::idle;
    }
    return true;
}

bool Turns::throw_out(uintptr_t sys, uintptr_t table, uint32_t index, Frame* out) {
    thrower_.store(std::this_thread::get_id());
    throwing_.store(true);
    // On the thread that starts effects, between the game's own frames: nothing of the game makes or takes pictures now. Should that
    // ever be otherwise, stop at once.
    const bool alone = making_.load() == 0 && !overlap_.load();
    uintptr_t pictures = 1;
    const bool gone = alone && access_.evict(sys, index) && get(record(table, index) + at_.pictures, &pictures) && !pictures;
    throwing_.store(false);
    if (gone) {
        ++out->evicted;
        return true;
    }
    off_ = true;
    (alone ? out->fault : out->overlap) = true;
    return false;
}

Turns::Frame Turns::frame(uintptr_t sys, uint64_t now_ms, uint32_t registered, const IndexOf& index_of) {
    Frame out;
    const uintptr_t loader = loader_.load(std::memory_order_acquire);
    uintptr_t theirs = 0;
    if (!loader || !sys || !get(sys + at_.loader, &theirs) || theirs != loader) return out;
    bool want = false;
    {
        std::lock_guard lock(mu_);
        want = std::exchange(want_, false);
    }
    const uintptr_t pool = loader + at_.pool;
    uint64_t head = 0, tail = 0, page = 0, slots = 0;
    uint32_t free_pages = 0;
    if (!get(pool + at_.ring_head, &head) || !get(pool + at_.ring_tail, &tail) || !get(loader + at_.page, &page) ||
        !get(loader + at_.free_slots, &slots) || !get(pool + kFreePages, &free_pages) || !page || page > kPageMax || slots > UINT32_MAX)
        return out;
    const uint64_t free_bytes = free_pages * page;
    {
        std::lock_guard lock(mu_);
        room_ = {true, free_bytes, static_cast<uint32_t>(slots)};
    }
    if (!off_ && overlap_.load()) off_ = out.overlap = true;
    if (head != tail) return out;  // what was given back in the last frames is still on its way

    // A picture that was refused although the working room is free: the room lies in pieces, so as much again.
    uint64_t bytes_short = 0, slots_short = 0;
    if (want)
        bytes_short = 1;  // raised to the largest effect's below
    else if (turns_ && ahead_ > free_bytes)
        bytes_short = ahead_ - free_bytes;
    if (turns_ && slots < kSlotsKept) slots_short = kSlotsKept - slots;
    if (!bytes_short && !slots_short) return out;

    std::array<uint32_t, 2> list{};  // the longest idle effect (its place + 1, 0: none), and how many there are
    uintptr_t table = 0;
    if (!off_ && get(sys + at_.idle_oldest, &list[0]) && get(sys + at_.idle_count, &list[1]) && get(sys + at_.table, &table) && table &&
        !(looked_ms_ && now_ms - looked_ms_ < (list == looked_ ? kLookMs : kLookSoonMs))) {
        if (sys != sys_ || registered != registered_) {
            sys_ = sys, registered_ = registered;
            by_index_.clear();
            for (size_t e = 0; e < effects_.size(); ++e) {
                effects_[e].index = index_of(effects_[e].guid.data());
                if (effects_[e].index >= 0) by_index_[static_cast<uint32_t>(effects_[e].index)] = static_cast<uint32_t>(e);
            }
        }
        std::vector<Hold> holds;
        if (!look(table, &holds)) return out;
        std::vector<uint32_t> used(bytes_.size()), idle(bytes_.size());
        uint64_t largest = 0;
        for (size_t e = 0; e < effects_.size(); ++e) {
            uint64_t whole = 0;
            for (const uint32_t p : effects_[e].pictures) {
                whole += bytes_[p];
                used[p] += holds[e] == Hold::used;
                idle[p] += holds[e] == Hold::idle;
            }
            largest = std::max(largest, whole);
        }
        if (want) bytes_short = std::max(largest, uint64_t{1});
        // One effect goes: what comes back is what nobody else holds. false: stop.
        const auto go = [&](uint32_t e) {
            if (!throw_out(sys, table, static_cast<uint32_t>(effects_[e].index), &out)) return false;
            holds[e] = Hold::none;
            for (const uint32_t p : effects_[e].pictures)
                if (--idle[p] == 0 && !used[p]) bytes_short -= std::min(bytes_short, bytes_[p]), slots_short -= std::min<uint64_t>(slots_short, 1);
            return true;
        };
        const auto helps = [&](uint32_t e) {
            return holds[e] == Hold::idle && std::any_of(effects_[e].pictures.begin(), effects_[e].pictures.end(), [&](uint32_t p) { return !used[p]; });
        };
        uint32_t at = list[0];
        for (uint32_t steps = 0; at && steps < list[1] && (bytes_short || slots_short); ++steps) {
            uint8_t rec[kRecordMax];
            const uint32_t index = at - 1;
            if (!access_.read(record(table, index), rec, static_cast<size_t>(at_.stride))) return out;
            if (field<uint16_t>(rec, at_.refs)) {  // not the list that was read about
                off_ = out.fault = true;
                return out;
            }
            at = field<uint32_t>(rec, at_.next);
            const auto mine = by_index_.find(index);
            if (mine != by_index_.end() && helps(mine->second) && !go(mine->second)) return out;
        }
        // Then what was asked for and let go before it was there: such an effect waits for the next play, and is on no list.
        uintptr_t bits = 0;
        if (want && (bytes_short || slots_short) && get(sys + at_.pending, &bits) && bits)
            for (uint32_t e = 0; e < effects_.size() && (bytes_short || slots_short); ++e) {
                uint64_t word = 0;
                if (!helps(e) || !get(bits + static_cast<uint64_t>(effects_[e].index) / 64 * 8, &word) || !(word >> (effects_[e].index & 63) & 1)) continue;
                if (!go(e)) return out;
            }
        looked_ms_ = out.evicted ? 0 : now_ms;
        looked_ = list;
    }
    if (!want || out.evicted) return out;
    std::lock_guard lock(mu_);
    for (auto it = full_.begin(); it != full_.end();) {
        if (now_ms - it->second.asked > kStillAsked) {
            it = full_.erase(it);
            continue;
        }
        out.stuck = out.stuck || now_ms - it->second.since >= kWaitMs;
        ++it;
    }
    return out;
}

Room Turns::room() const {
    std::lock_guard lock(mu_);
    return room_;
}

Loaded Turns::loaded(uintptr_t sys, uint32_t index) const {
    uintptr_t table = 0, bits = 0;
    uint64_t word = 0;
    uint8_t state = 0;
    if (!sys || !get(sys + at_.table, &table) || !table || !get(record(table, index) + at_.state, &state) || !get(sys + at_.pending, &bits) || !bits ||
        !get(bits + uint64_t{index} / 64 * 8, &word))
        return Loaded::unknown;
    if (word >> (index & 63) & 1) return Loaded::loading;
    return state & 2 ? Loaded::yes : Loaded::no;
}

}  // namespace kvx::texpool
