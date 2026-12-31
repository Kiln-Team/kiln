// SPDX-License-Identifier: MIT
#include "texture_pool.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

namespace kvx::texpool {
namespace {

constexpr char kMissPool[] = "[graphics] Could not create texture '";
constexpr char kMissSlot[] = "[texture_loader] Failed to create texture id '";
constexpr size_t kNamed = 4;  // mods a line names

uint64_t round_up(uint64_t v, uint64_t step) { return (v + step - 1) / step * step; }

// Whole MiB; something small is 1, not 0.
std::string mib(uint64_t bytes) { return std::to_string(std::max<uint64_t>((bytes + kMiB / 2) / kMiB, bytes ? 1 : 0)); }

// "More Spells 127, GlimmerFX 119[ MiB] and 2 more": the largest first; by bytes, or by textures.
std::string mod_list(const std::vector<ModUse>& mods, bool count, const char* unit) {
    std::vector<ModUse> sorted = mods;
    if (count)
        std::stable_sort(sorted.begin(), sorted.end(), [](const ModUse& a, const ModUse& b) { return a.textures > b.textures; });
    std::string out;
    for (size_t i = 0; i < sorted.size() && i < kNamed; ++i)
        out += (i ? ", " : "") + sorted[i].mod + " " + (count ? std::to_string(sorted[i].textures) : mib(sorted[i].bytes)) + unit;
    if (sorted.size() > kNamed) out += " and " + std::to_string(sorted.size() - kNamed) + " more";
    return out;
}

// The share of a full-size figure that is left when the card leaves `skip` levels out: a quarter for each.
uint64_t at_size(uint64_t full, uint32_t skip) { return full >> (2 * std::min(skip, 3u)); }

// What the pool should have beyond the game's own size.
uint64_t wanted(const Need& need, uint32_t skip) { return need.bytes + need.textures * kDriverRoom + at_size(kReserve, skip); }

uint64_t short_of(const Plan& p) {
    const uint64_t want = p.need.textures ? wanted(p.need, p.game.skip) : 0, added = p.pool - p.game.pool;
    return want > added ? want - added : 0;
}

// "the mods' 127 MiB (More Spells 127)"
std::string theirs(const Need& need) { return "the mods' " + mib(need.bytes) + " MiB (" + mod_list(need.mods, false, "") + ")"; }

}  // namespace

Need sum(const std::vector<Texture>& textures, uint32_t skip) {
    Need need;
    std::set<std::string> seen;
    for (const Texture& t : textures) {
        if (!seen.insert(t.id).second) continue;
        const uint64_t bytes = texture_bytes(t, skip);
        need.bytes += bytes;
        need.textures++;
        auto use = std::find_if(need.mods.begin(), need.mods.end(), [&](const ModUse& m) { return m.mod == t.mod; });
        if (use == need.mods.end()) use = need.mods.insert(need.mods.end(), ModUse{t.mod, 0, 0});
        use->bytes += bytes;
        use->textures++;
    }
    std::sort(need.mods.begin(), need.mods.end(),
              [](const ModUse& a, const ModUse& b) { return a.bytes != b.bytes ? a.bytes > b.bytes : a.mod < b.mod; });
    return need;
}

uint64_t most_added(uint64_t memory, uint32_t skip) {
    if (!memory) return (skip ? 32 : 256) * kMiB;
    return memory / (skip ? 32 : 16);
}

Plan plan(const Game& game, Need need) {
    Plan p;
    p.game = game;
    p.need = std::move(need);
    p.pool = game.pool;
    if (!p.need.textures) return p;
    const uint64_t want = std::max(wanted(p.need, game.skip), at_size(kModRoom + kReserve, game.skip));
    const uint64_t added = std::min(round_up(want, kMiB), most_added(game.memory, game.skip) / kMiB * kMiB);
    p.pool = std::max(game.pool, std::min(game.pool + added, kPoolMax));
    p.short_bytes = short_of(p);
    return p;
}

Plan plan(const Game& game, const std::vector<Texture>& textures, const std::vector<Effect>& effects, bool can_turn) {
    Plan p = plan(game, sum(textures, game.skip));
    p.can_turn = can_turn;
    p.turns = can_turn && !p.fits();
    p.held.assign(effects.size(), false);
    if (!p.turns && !p.fits()) return p;

    std::map<std::string_view, uint32_t> number;
    std::vector<uint64_t> size;
    for (const Texture& t : textures)
        if (number.try_emplace(t.id, static_cast<uint32_t>(size.size())).second) size.push_back(texture_bytes(t, game.skip) + kDriverRoom);
    struct Candidate {
        size_t effect = 0;
        std::set<uint32_t> textures;
        uint64_t whole = 0;
    };
    std::vector<Candidate> order;
    uint64_t largest = 0;
    for (size_t i = 0; i < effects.size(); ++i) {
        Candidate c;
        c.effect = i;
        for (const std::string& id : effects[i].pictures)
            if (const auto it = number.find(id); it != number.end() && c.textures.insert(it->second).second) c.whole += size[it->second];
        largest = std::max(largest, c.whole);
        order.push_back(std::move(c));
    }
    const uint64_t share = game.pool < kPoolMax ? std::min(most_added(game.memory, game.skip) / kMiB * kMiB, kPoolMax - game.pool) : 0;
    const uint64_t reserve = at_size(kReserve, game.skip), beside = reserve + kTurnsEffects * largest;
    const uint64_t most = !p.turns ? UINT64_MAX : share > beside ? share - beside : 0;
    const uint32_t kept = kOwnTextures + kTurnsSlots;
    const uint32_t most_textures = !p.turns ? UINT32_MAX : game.slots > kept ? game.slots - kept : 0;
    std::stable_sort(order.begin(), order.end(), [&](const Candidate& a, const Candidate& b) {
        const bool first = effects[a.effect].load == Load::start, other = effects[b.effect].load == Load::start;
        return first != other ? first : a.whole < b.whole;
    });
    std::vector<bool> in(size.size());
    uint64_t turning = 0;  // the largest effect that is not held
    for (const Candidate& c : order) {
        const Effect& e = effects[c.effect];
        uint64_t bytes = 0;
        uint32_t more = 0;
        for (const uint32_t t : c.textures)
            if (!in[t]) bytes += size[t], ++more;
        if (e.load != Load::play && bytes <= most - p.held_bytes && more <= most_textures - p.held_textures) {
            for (const uint32_t t : c.textures) in[t] = true;
            p.held[c.effect] = true;
            p.held_effects++, p.held_textures += more, p.held_bytes += bytes;
            continue;
        }
        turning = std::max(turning, c.whole);
        if (e.load != Load::start) continue;
        auto use = std::find_if(p.late.begin(), p.late.end(), [&](const ModUse& m) { return m.mod == e.mod; });
        if (use == p.late.end()) use = p.late.insert(p.late.end(), ModUse{e.mod, 0, 0});
        use->textures++;
    }
    if (!p.turns) return p;
    // No more than what is held, the room for turns and the reserve: the rest of the card's share stays the game's.
    const uint64_t want = std::max(std::min(p.held_bytes + beside, wanted(p.need, game.skip)), at_size(kModRoom + kReserve, game.skip));
    p.pool = game.pool + std::min(round_up(want, kMiB), share);
    p.short_bytes = short_of(p);
    // Where the mods' part is too small for that, keeping it free would throw every effect out at once: then only for one that waits.
    if (p.pool - game.pool >= p.held_bytes + reserve + turning) p.ahead = turning;
    return p;
}

Plan refused(const Plan& p, const std::vector<Effect>& effects) {
    Plan own = p;
    own.refused = p.pool;
    own.pool = p.game.pool;
    own.ahead = 0;
    own.short_bytes = short_of(own);
    own.turns = own.can_turn && !own.fits();
    own.held_effects = own.held_textures = 0, own.held_bytes = 0;
    own.late.clear();
    own.held.assign(effects.size(), false);
    for (size_t i = 0; own.turns && i < effects.size(); ++i)
        if (effects[i].pictures.empty() && effects[i].load != Load::play) own.held[i] = true, own.held_effects++;
    return own;
}

std::string boot_line(const Plan& p, bool made) {
    if (!made) {
        std::string out = "effect textures: the game could not make ";
        if (p.refused) out += "a pool of " + mib(p.refused) + " MiB, nor ";
        return out + "its own of " + mib(p.pool) + " MiB: not enough graphics memory is free. Effects will be missing";
    }
    if (p.refused)
        return "effect textures: the game could not make a pool of " + mib(p.refused) + " MiB: it has its own " + mib(p.pool) + " MiB, and " +
               theirs(p.need) + (p.turns ? " take turns in it: an effect loads when it first plays" : " share it. Some effects may be invisible");
    std::string out = "effect textures: the game's " + mib(p.game.pool) + " MiB and " + mib(p.need.bytes) + " MiB of mods (" +
                      mod_list(p.need.mods, false, "") + ")" + (p.turns ? " take turns" : "") + " in a pool of " + mib(p.pool) + " MiB";
    if (p.turns) {
        out += ": " + std::to_string(p.held_effects) + " of the mods' " + std::to_string(p.held.size()) +
               " effects load at the start and stay, the others load when they first play";
        if (!p.late.empty()) out += ". Too many ask to load at the start; how many of them do not: " + mod_list(p.late, true, "");
        return out;
    }
    if (p.short_bytes) {
        const std::string added = mib(p.pool - p.game.pool);
        out += ". ";
        if (p.pool >= kPoolMax)
            out += "One pool holds " + mib(std::max(p.pool, kPoolMax)) + " MiB at most";
        else if (p.game.memory)
            out += mib(p.game.memory) + " MiB of graphics memory allow " + added + " MiB more at most";
        else
            out += "The graphics memory is not known, so Kiln adds " + added + " MiB at most";
        out += ": " + mib(round_up(p.short_bytes, kMiB)) + " MiB may not fit, and some effects may be invisible";
    }
    if (p.slots_short())
        out += ". The mods' " + std::to_string(p.need.textures) + " textures and the game's " + std::to_string(kOwnTextures) + " are more than its " +
               std::to_string(p.game.slots) + " texture slots, and some effects may be invisible";
    return out;
}

std::string off_line(const Need& need) {
    return "effect textures: Kiln can't enlarge the game's pool in this start, so " + theirs(need) +
           " share the game's own. Some effects may be invisible";
}

bool parse_game_line(std::string_view line, Miss* out) {
    if (const size_t at = line.find(kMissPool); at != std::string_view::npos) {
        const std::string_view rest = line.substr(at + sizeof kMissPool - 1);
        const size_t end = rest.find('\'');
        if (end == std::string_view::npos) return false;
        *out = {false, std::string(rest.substr(0, end))};
        return true;
    }
    if (line.find(kMissSlot) == std::string_view::npos) return false;
    if (line.find("out of (free list) memory") == std::string_view::npos && line.find("out of (map) memory") == std::string_view::npos)
        return false;
    *out = {true, {}};
    return true;
}

bool first_miss(std::string_view line, std::atomic<bool>& said, Miss* out) {
    if (said.load(std::memory_order_relaxed) || !parse_game_line(line, out)) return false;
    return !said.exchange(true);
}

std::string warning(const Miss& miss, const Need& need, uint32_t slots) {
    std::string out = miss.slot ? "effect textures: all " + (slots ? std::to_string(slots) + " " : std::string()) +
                                      "of the game's texture slots are in use: effects that need another texture are invisible"
                                : "effect textures: no room in the game's pool for '" + miss.name + "': effects that use it are invisible";
    if (!need.mods.empty()) out += ". Most used by " + mod_list(need.mods, miss.slot, miss.slot ? "" : " MiB");
    return out;
}

}  // namespace kvx::texpool
