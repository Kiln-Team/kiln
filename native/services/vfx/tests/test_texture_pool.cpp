// SPDX-License-Identifier: MIT
// The effect texture pool's sizes and words (texture_pool.h), against made-up mod lists. No game.
//   run_texture_pool.sh                          checks the lines Kiln Doctor reads against effect_texture_warnings.txt
//   run_texture_pool.sh --write-warnings <file>  writes them (crates/kiln-manage's test reads the same file)
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "../texture_pool.h"

namespace tp = kvx::texpool;

namespace {

int g_failed = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    g_failed += !ok;
}
void same(const std::string& got, const std::string& want, const char* what) {
    check(got == want, what);
    if (got != want) std::printf("     got:  %s\n     want: %s\n", got.c_str(), want.c_str());
}

constexpr uint64_t MiB = tp::kMiB;
// BC7, a full chain: 16 bytes a 4x4 block; `ranges`: the levels with more than 4 KiB left to the end of the chain.
tp::Texture tex(const char* mod, const char* id, uint32_t side, uint32_t block = 16) {
    tp::Texture t;
    t.mod = mod, t.id = id, t.width = t.height = side, t.block_bytes = block;
    uint64_t total = 0;
    std::vector<uint64_t> sizes;
    for (uint32_t s = side;; s /= 2) {
        const uint64_t blocks = uint64_t{(s + 3) / 4} * ((s + 3) / 4);
        sizes.push_back(blocks * block);
        total += sizes.back();
        t.levels++;
        if (s == 1) break;
    }
    uint64_t cum = 0;
    for (const uint64_t s : sizes) {
        if (total - cum > 4096) t.ranges++;
        cum += s;
    }
    return t;
}

void sizes() {
    // 1024x1024 BC7: 1,398,128 bytes of levels -> 22 pages of 64 KiB
    const tp::Texture big = tex("More Spells", "a", 1024);
    check(big.levels == 11 && tp::texture_bytes(big, 0) == 22 * tp::kPage, "a 1024x1024 chain is rounded up to 64 KiB pages");
    check(tp::texture_bytes(big, 1) == 6 * tp::kPage, "a small card leaves the top level out: a quarter");
    const tp::Texture tiny = tex("More Spells", "t", 8);
    check(tiny.ranges == 0 && tp::texture_bytes(tiny, 1) == tp::kPage && tp::texture_bytes(tiny, 0) == tp::kPage,
          "a texture with no ranges loses no level and takes one page");
    const tp::Texture bc1 = tex("War Horse", "h", 1024, 8);
    check(tp::texture_bytes(bc1, 0) == 11 * tp::kPage, "8 byte blocks take half");
}

tp::Need two_mods(uint32_t skip) {
    std::vector<tp::Texture> t = {tex("GlimmerFX", "g1", 1024), tex("More Spells", "s1", 1024), tex("More Spells", "s2", 1024),
                                  tex("More Spells", "s3", 512),
                                  tex("GlimmerFX", "s1", 1024)};  // the same texture named again: it counts once
    return tp::sum(t, skip);
}

void sums() {
    const tp::Need n = two_mods(0);
    // 22 + 22 + 22 + 6 pages
    check(n.textures == 4 && n.bytes == 72 * tp::kPage, "every texture once, whoever names it");
    check(n.mods.size() == 2 && n.mods[0].mod == "More Spells" && n.mods[0].bytes == 50 * tp::kPage && n.mods[0].textures == 3 &&
              n.mods[1].mod == "GlimmerFX" && n.mods[1].bytes == 22 * tp::kPage && n.mods[1].textures == 1,
          "by mod, the largest first");
    check(two_mods(1).bytes == (6 + 6 + 6 + 2) * tp::kPage, "with the skipped level");
    check(tp::sum({}, 0).textures == 0 && tp::sum({}, 0).bytes == 0, "no textures: nothing");
}

void bounds() {
    check(tp::most_added(8192 * MiB, 0) == 512 * MiB, "8 GB: a sixteenth");
    check(tp::most_added(4096 * MiB, 1) == 128 * MiB, "4 GB, where the game leaves levels out: a thirty-second");
    check(tp::most_added(0, 0) == 256 * MiB && tp::most_added(0, 1) == 32 * MiB, "graphics memory not known: the small share of each tier");
}

tp::Need need_of(uint64_t mib, uint32_t textures, const char* mod = "More Spells") {
    tp::Need n;
    n.bytes = mib * MiB, n.textures = textures;
    if (textures) n.mods.push_back({mod, mib * MiB, textures});
    return n;
}

tp::Need named() {
    tp::Need n = need_of(127, 93);
    n.mods.push_back({"GlimmerFX", 119 * MiB, 77});
    n.bytes += 119 * MiB, n.textures += 77;
    return n;
}

const tp::Game big{256 * MiB, 0, 512, 8192 * MiB}, small{80 * MiB, 1, 512, 4096 * MiB};

void plans() {
    // pages + 128 KiB a texture for the driver + 16 MiB, whole MiB
    const tp::Plan p = tp::plan(big, need_of(127, 93));
    check(p.pool == (256 + 155) * MiB && !p.short_bytes && p.changes() && p.fits(), "8 GB: the game's pool, the mods' textures, the driver's room, the reserve");
    check(tp::plan(big, need_of(44, 30)).pool == (256 + 64) * MiB, "a smaller mod takes less");
    check(tp::plan(big, named()).pool == (256 + 284) * MiB && tp::plan(big, named()).fits(), "two large mods");
    check(tp::plan(big, need_of(5, 4)).pool == (256 + 32 + 16) * MiB, "mods with little still get 32 MiB");
    check(tp::plan(small, need_of(1, 4)).pool == (80 + 8 + 4) * MiB, "a quarter of that, and of the reserve, where the game leaves a level out");
    {
        const tp::Plan q = tp::plan(small, need_of(32, 93));
        check(q.pool == (80 + 48) * MiB && !q.short_bytes && q.fits(), "4 GB: the same from 80 MiB");
    }
    {
        const tp::Plan q = tp::plan(small, need_of(200, 300));
        check(q.pool == (80 + 128) * MiB && q.short_bytes == (200 * MiB + 300 * 128 * 1024 + 4 * MiB) - 128 * MiB && !q.fits(),
              "4 GB with too much: the bound holds, what is short is known");
    }
    {
        const tp::Plan q = tp::plan({256 * MiB, 0, 512, 640 * MiB}, need_of(5, 4));
        check(q.pool == (256 + 40) * MiB && !q.short_bytes && q.fits(), "a card that cannot give the 32 MiB, but holds what the mods bring: not short");
    }
    {
        const tp::Plan q = tp::plan({256 * MiB, 0, 512, 65536 * MiB}, need_of(4000, 93));
        check(q.pool == 1024 * MiB && q.short_bytes && !q.fits(), "one allocation stays within the 1 GiB every driver allows");
    }
    check(tp::plan({2048 * MiB, 0, 512, 24576 * MiB}, need_of(100, 93)).pool == 2048 * MiB, "a game pool that is already larger is left alone");
    {
        const tp::Plan q = tp::plan(big, need_of(0, 0));
        check(!q.changes() && q.pool == 256 * MiB && !q.short_bytes && q.fits(), "no textures of mods: the game's own pool");
    }
    check(!tp::plan(big, need_of(20, 365)).slots_short() && tp::plan(big, need_of(20, 365)).fits(), "365 textures and the game's 147 fill the 512 slots");
    check(tp::plan(big, need_of(20, 366)).slots_short() && !tp::plan(big, need_of(20, 366)).fits(), "one more does not fit: nothing is held");
    {
        const tp::Plan own = tp::refused(p);
        check(own.pool == 256 * MiB && !own.changes() && own.refused == 411 * MiB && own.short_bytes && !own.fits(),
              "a refused pool: the game's own, which the mods' textures do not fit");
    }
    // Every card the game starts on (it wants 3,968 MiB): the bounds, and the game's full set beside the mods' when it fits.
    bool bounded = true, room = true;
    for (uint64_t memory = 3968; memory <= 49152; memory += 128)
        for (uint32_t mib = 1; mib <= 2000; mib += 37)
            for (const uint32_t textures : {1u, 30u, 170u}) {
                const bool low = memory < 4596;
                const tp::Game g{(low ? 80 : 256) * MiB, low ? 1u : 0u, 512, memory * MiB};
                const tp::Plan q = tp::plan(g, need_of(mib, textures));
                bounded = bounded && q.pool >= g.pool && q.pool <= tp::kPoolMax && q.pool - g.pool <= tp::most_added(g.memory, g.skip) && q.pool % MiB == 0;
                const uint64_t own = low ? 6408 * MiB / 100 + 1 : 25640 * MiB / 100 + 1;  // the game's 147 textures
                room = room && (!q.fits() || q.pool >= own + mib * MiB + textures * tp::kDriverRoom);
            }
    check(bounded, "on every card: never less than the game's pool, never over the card's share or 1 GiB");
    check(room, "on every card: what fits leaves room for the game's whole set");
}

// ---- not everything fits: what stays loaded, and what takes turns ----
std::vector<tp::Texture> squares(int n, uint32_t side, const char* mod = "More Spells", const char* letter = "t") {
    std::vector<tp::Texture> out;
    for (int i = 0; i < n; ++i) {
        out.push_back(tex(mod, "", side));
        out.back().id = letter + std::to_string(i);
    }
    return out;
}
tp::Effect effect(std::vector<std::string> pictures, tp::Load load = tp::Load::automatic, const char* mod = "More Spells") {
    tp::Effect e;
    e.mod = mod, e.pictures = std::move(pictures), e.load = load;
    return e;
}
std::vector<tp::Effect> one_each(const std::vector<tp::Texture>& textures) {
    std::vector<tp::Effect> out;
    for (const auto& t : textures) out.push_back(effect({t.id}, tp::Load::automatic, t.mod.c_str()));
    return out;
}
uint32_t held(const tp::Plan& p) {
    uint32_t n = 0;
    for (const bool h : p.held) n += h;
    return n;
}

void everything_fits() {
    const auto t = squares(90, 1024);
    auto e = one_each(t);
    e.push_back(effect({}));
    const tp::Plan before = tp::plan(big, tp::sum(t, 0));
    for (const bool can_turn : {false, true}) {
        const tp::Plan p = tp::plan(big, t, e, can_turn);
        check(p.pool == before.pool && p.fits() && !p.turns && !p.ahead && held(p) == 91 && p.held_effects == 91 && tp::boot_line(p) == tp::boot_line(before),
              "everything fits: the pool and the line are as before, and everything stays loaded");
    }
    e[3].load = e[90].load = tp::Load::play;
    const tp::Plan p = tp::plan(big, t, e, true);
    check(p.pool == before.pool && held(p) == 89 && !p.held[3] && !p.held[90], "but what its author wants loaded when it plays");
}

void what_stays() {
    // 4 GB: 128 MiB at most; a 1024x1024 texture takes 384 KiB there, and 128 KiB for the driver. 4 MiB are the reserve, 4 x 0.5 the
    // room for turns: 122 MiB are 244 of them
    const auto t = squares(300, 1024);
    {
        const tp::Plan p = tp::plan(small, t, one_each(t), true);
        check(p.turns && !p.fits() && held(p) == 244 && p.held[243] && !p.held[244] && p.held_textures == 244 && p.held_bytes == 122 * MiB &&
                  p.pool == (80 + 128) * MiB && p.ahead == MiB / 2,
              "4 GB with too much: what fits beside the room for turns stays loaded");
        const tp::Plan before = tp::plan(small, tp::sum(t, 1)), as_before = tp::plan(small, t, one_each(t), false);
        check(as_before.pool == before.pool && !as_before.turns && !as_before.ahead && !held(as_before) && tp::boot_line(as_before) == tp::boot_line(before),
              "a build where nobody can make room: as before, nothing stays loaded");
    }
    {
        // two effects of 100 of those each, one that names what the first does, one without textures, and a small one
        std::vector<std::string> first, second;
        for (int i = 0; i < 100; ++i) first.push_back(t[i].id), second.push_back(t[100 + i].id);
        std::vector<tp::Effect> e = {effect(first), effect(second), effect({first[0], first[1]}), effect({}), effect({t[250].id}), effect({}, tp::Load::play)};
        const tp::Plan p = tp::plan({80 * MiB, 1, 512, 9000 * MiB}, t, e, true);  // 281 MiB at most, but 4 x 50 for turns: 77 stay
        check(p.fits(), "150 MiB fit 281");
        const tp::Plan q = tp::plan({80 * MiB, 1, 512, 4500 * MiB}, t, e, true);  // 140 MiB: less than 4 x 50
        check(q.turns && q.held == std::vector<bool>({false, false, false, true, false, false}) && !q.held_bytes && q.pool == (80 + 140) * MiB && q.ahead == 50 * MiB,
              "two very large effects on a small card: only what takes nothing stays, and room for one of them is kept free");
        const auto more = squares(200, 1024, "GlimmerFX", "g");
        auto all = t;
        all.insert(all.end(), more.begin(), more.end());
        e.push_back(effect({"g0"}, tp::Load::start, "GlimmerFX"));
        e[1].load = tp::Load::start;
        const tp::Plan r = tp::plan({80 * MiB, 1, 1024, 8000 * MiB}, all, e, true);  // 250 MiB: 46 beside 4 and 200
        check(r.turns && r.held == std::vector<bool>({false, false, true, true, true, false, true}) && r.held_textures == 4 && r.held_bytes == 2 * MiB &&
                  r.late.size() == 1 && r.late[0].mod == "More Spells" && r.late[0].textures == 1,
              "one that asks for the start and finds no room is counted, and the small ones stay");
    }
    {
        // the start goes before the smaller ones; a texture two effects name is counted once
        auto large = squares(200, 1024);
        const auto little = squares(60, 512, "Ants", "s");  // 128 + 128 KiB
        large.insert(large.end(), little.begin(), little.end());
        auto e = one_each(large);
        const tp::Plan plain = tp::plan({80 * MiB, 1, 512, 2048 * MiB}, large, e, true);  // 64 MiB: 58 beside 4 and 2
        check(plain.turns && plain.held_effects == 60 + 86 && plain.held[200] && plain.held[85] && !plain.held[86], "the smallest first: the most effects");
        for (int i = 100; i < 200; ++i) e[i].load = tp::Load::start;
        const tp::Plan first = tp::plan({80 * MiB, 1, 512, 2048 * MiB}, large, e, true);
        check(first.held_effects == 100 + 32 && first.held[100] && first.held[199] && !first.held[0] && first.held[231] && !first.held[232] && first.late.empty(),
              "what asks for the start goes first");
        for (auto& x : e) x.load = tp::Load::play;
        const tp::Plan none = tp::plan({80 * MiB, 1, 512, 2048 * MiB}, large, e, true);
        check(!none.held_effects && none.pool == (80 + 12) * MiB && none.ahead == MiB / 2, "everything loads when it plays: the least pool with mods");
    }
    {
        // more textures than slots, and room for all of them: 512 - 147 - 64
        const auto many = squares(500, 64);
        const tp::Plan p = tp::plan(big, many, one_each(many), true);
        check(p.turns && p.slots_short() && p.held_textures == 301 && held(p) == 301 && p.pool == (256 + 74) * MiB, "too few slots: some stay free for the turns");
    }
    {
        const auto t2 = squares(40, 1024);
        const tp::Plan p = tp::plan({256 * MiB, 0, 512, 256 * MiB}, t2, one_each(t2), true);  // 16 MiB: not even the reserve
        check(p.turns && !held(p) && p.pool == 272 * MiB && !p.ahead, "hardly any room: nothing stays, and nobody is thrown out for room nobody asked for");
        const tp::Plan q = tp::plan({1024 * MiB, 0, 512, 24576 * MiB}, squares(400, 1024), one_each(squares(400, 1024)), true);
        check(q.pool == 1024 * MiB && !q.changes() && q.turns && !held(q), "the game's own pool is the largest there is: it stays, and the mods' effects take turns");
    }
    {
        auto e = one_each(t);
        e.push_back(effect({})), e.push_back(effect({}, tp::Load::play));
        const tp::Plan own = tp::refused(tp::plan(small, t, e, true), e);
        check(own.turns && own.pool == 80 * MiB && own.refused == 208 * MiB && !own.ahead && held(own) == 1 && own.held[300] && own.held_effects == 1 && !own.held_bytes,
              "a refused pool: the game's own, where all take turns");
        check(!tp::refused(tp::plan(small, t, e, false), e).turns, "or not, where nobody can make room");
    }
    // every card, few and many effects of all sizes: what stays leaves the reserve and the room for turns
    bool room = true, bounded = true, least = true;
    for (uint64_t memory = 3968; memory <= 49152; memory += 512)
        for (const int n : {1, 60, 170, 364, 700}) {
            std::vector<tp::Texture> mix;
            for (int i = 0; i < n; ++i) mix.push_back(tex(i % 2 ? "A" : "B", "", i % 9 ? 256u << i % 4 : 4096)), mix.back().id = std::to_string(i);
            std::vector<tp::Effect> e;
            for (int i = 0; i < n; ++i) e.push_back(effect({mix[i].id, mix[i * 7 % n].id}, static_cast<tp::Load>(i % 3)));
            const bool low = memory < 4596;
            const tp::Game g{(low ? 80 : 256) * MiB, low ? 1u : 0u, 512, memory * MiB};
            const tp::Plan p = tp::plan(g, mix, e, true);
            const uint64_t added = p.pool - g.pool, reserve = tp::kReserve >> (low ? 2 : 0);
            bounded = bounded && p.pool >= g.pool && p.pool <= tp::kPoolMax && added <= tp::most_added(g.memory, g.skip) && p.pool % MiB == 0;
            bounded = bounded && p.pool <= tp::plan(g, tp::sum(mix, g.skip)).pool && p.held_effects == held(p);
            room = room && (!p.turns || !p.held_bytes || (added >= p.held_bytes + reserve + p.ahead && p.held_textures + tp::kOwnTextures + tp::kTurnsSlots <= g.slots));
            for (int i = 0; i < n; ++i) least = least && !(p.held[i] && e[i].load == tp::Load::play) && (p.turns || p.held[i] || e[i].load == tp::Load::play);
        }
    check(bounded, "on every card: within the bounds, and never more than before");
    check(room, "on every card: what stays leaves the reserve, the room for turns and slots");
    check(least, "on every card: what loads when it plays never stays, and all others do when everything fits");
}

void words_of_the_turns() {
    const auto t = squares(300, 1024);
    auto e = one_each(t);
    same(tp::boot_line(tp::plan(small, t, e, true)),
         "effect textures: the game's 80 MiB and 113 MiB of mods (More Spells 113) take turns in a pool of 208 MiB: 244 of the mods' 300 effects load at "
         "the start and stay, the others load when they first play",
         "the boot line where effects take turns");
    for (auto& x : e) x.load = tp::Load::start;
    same(tp::boot_line(tp::plan(small, t, e, true)),
         "effect textures: the game's 80 MiB and 113 MiB of mods (More Spells 113) take turns in a pool of 208 MiB: 244 of the mods' 300 effects load at "
         "the start and stay, the others load when they first play. Too many ask to load at the start; how many of them do not: More Spells 56",
         "and where more ask for the start than fit");
    same(tp::boot_line(tp::refused(tp::plan(small, t, e, true), e)),
         "effect textures: the game could not make a pool of 208 MiB: it has its own 80 MiB, and the mods' 113 MiB (More Spells 113) take turns in it: an "
         "effect loads when it first plays",
         "and where the game could not make the larger pool");
}

void words() {
    same(tp::boot_line(tp::plan(big, need_of(127, 93))),
         "effect textures: the game's 256 MiB and 127 MiB of mods (More Spells 127) in a pool of 411 MiB",
         "the boot line");
    same(tp::boot_line(tp::plan(big, named())),
         "effect textures: the game's 256 MiB and 246 MiB of mods (More Spells 127, GlimmerFX 119) in a pool of 540 MiB",
         "the boot line with two mods");
    {
        tp::Need n;
        n.bytes = 2 * tp::kPage, n.textures = 2, n.mods.push_back({"Tiny", 2 * tp::kPage, 2});
        same(tp::boot_line(tp::plan(big, n)), "effect textures: the game's 256 MiB and 1 MiB of mods (Tiny 1) in a pool of 304 MiB", "little is not said as 0 MiB");
    }
    same(tp::boot_line(tp::plan(small, need_of(200, 300))),
         "effect textures: the game's 80 MiB and 200 MiB of mods (More Spells 200) in a pool of 208 MiB. "
         "4096 MiB of graphics memory allow 128 MiB more at most: 114 MiB may not fit, and some effects may be invisible",
         "the boot line of a card with too little");
    same(tp::boot_line(tp::plan({80 * MiB, 1, 512, 0}, need_of(60, 40))),
         "effect textures: the game's 80 MiB and 60 MiB of mods (More Spells 60) in a pool of 112 MiB. "
         "The graphics memory is not known, so Kiln adds 32 MiB at most: 37 MiB may not fit, and some effects may be invisible",
         "the boot line without the card's memory");
    same(tp::boot_line(tp::plan({256 * MiB, 0, 512, 24576 * MiB}, need_of(800, 100))),
         "effect textures: the game's 256 MiB and 800 MiB of mods (More Spells 800) in a pool of 1024 MiB. "
         "One pool holds 1024 MiB at most: 61 MiB may not fit, and some effects may be invisible",
         "the boot line of the largest pool");
    same(tp::boot_line(tp::plan(big, need_of(20, 400))),
         "effect textures: the game's 256 MiB and 20 MiB of mods (More Spells 20) in a pool of 342 MiB. "
         "The mods' 400 textures and the game's 147 are more than its 512 texture slots, and some effects may be invisible",
         "the boot line with more textures than slots");
    const tp::Plan own = tp::refused(tp::plan(big, need_of(127, 93)));
    same(tp::boot_line(own),
         "effect textures: the game could not make a pool of 411 MiB: it has its own 256 MiB, and the mods' 127 MiB (More Spells 127) share it. "
         "Some effects may be invisible",
         "the game could not make the larger pool");
    same(tp::boot_line(own, false),
         "effect textures: the game could not make a pool of 411 MiB, nor its own of 256 MiB: not enough graphics memory is free. Effects will be missing",
         "nor its own");
    same(tp::off_line(need_of(127, 93)),
         "effect textures: Kiln can't enlarge the game's pool in this start, so the mods' 127 MiB (More Spells 127) share the game's own. "
         "Some effects may be invisible",
         "a pool Kiln cannot change");
}

void lines() {
    tp::Miss m;
    check(tp::parse_game_line("[graphics] Could not create texture 'smoke_fog_loop_v2_albedo_8x16'", &m) && !m.slot &&
              m.name == "smoke_fog_loop_v2_albedo_8x16",
          "the game's line for a full pool");
    check(tp::parse_game_line("[E 00:01:15,451] [graphics] Could not create texture 'kiln_more-spells_ring'\n", &m) && m.name == "kiln_more-spells_ring",
          "with the game's time and a line end");
    check(tp::parse_game_line("[texture_loader] Failed to create texture id '0f3a', out of (free list) memory!", &m) && m.slot && m.name.empty(),
          "the game's line for a full table");
    check(tp::parse_game_line("[texture_loader] Failed to create texture id '0f3a', out of (map) memory!", &m) && m.slot, "and for its map");
    check(!tp::parse_game_line("[graphics] Could not create texture!", &m), "another line of the game's is not one of them");
    check(!tp::parse_game_line("[vfx] too many vfx resources", &m) && !tp::parse_game_line("", &m), "nor others");
}

std::vector<std::string> warnings() {
    const tp::Need two = named();
    tp::Need four = two;
    four.mods.push_back({"War Horse", 40 * MiB, 20});
    four.mods.push_back({"Ants", 2 * MiB, 4});
    four.mods.push_back({"Bears", 1 * MiB, 2});
    return {
        tp::warning({false, "smoke_fog_loop_v2_albedo_8x16"}, two, 512),
        tp::warning({true, ""}, two, 512),
        tp::warning({false, "kiln_more-spells_ring"}, four, 512),
        tp::warning({false, "vfx_ribbon_soft"}, need_of(0, 0), 512),
    };
}

void words_of_the_warning() {
    const auto w = warnings();
    same(w[0],
         "effect textures: no room in the game's pool for 'smoke_fog_loop_v2_albedo_8x16': effects that use it are invisible. "
         "Most used by More Spells 127 MiB, GlimmerFX 119 MiB",
         "the warning names the texture and the mods that use the most");
    same(w[1],
         "effect textures: all 512 of the game's texture slots are in use: effects that need another texture are invisible. "
         "Most used by More Spells 93, GlimmerFX 77",
         "the warning for a full table counts textures");
    same(w[2],
         "effect textures: no room in the game's pool for 'kiln_more-spells_ring': effects that use it are invisible. "
         "Most used by More Spells 127 MiB, GlimmerFX 119 MiB, War Horse 40 MiB, Ants 2 MiB and 1 more",
         "four mods at most are named");
    same(w[3], "effect textures: no room in the game's pool for 'vfx_ribbon_soft': effects that use it are invisible",
         "no mod has textures of its own: nothing to blame");
    same(tp::warning({true, ""}, need_of(0, 0), 0),
         "effect textures: all of the game's texture slots are in use: effects that need another texture are invisible",
         "a build Kiln does not know: the count of slots is not said");
}

void once() {
    std::atomic<bool> said{false};
    tp::Miss m;
    check(!tp::first_miss("[graphics] Could not create texture!", said, &m) && !said, "another line of the game's leaves the warning unsaid");
    check(tp::first_miss("[graphics] Could not create texture 'one'", said, &m) && m.name == "one", "the first texture without room is answered");
    check(!tp::first_miss("[graphics] Could not create texture 'two'", said, &m) &&
              !tp::first_miss("[graphics] Could not create texture 'one'", said, &m) &&
              !tp::first_miss("[texture_loader] Failed to create texture id '0f3a', out of (free list) memory!", said, &m),
          "once a session: no later one is, whatever it names");
}

void doctor(const char* file) {
    std::string made;
    for (const auto& l : warnings()) made += l + "\n";
    std::ifstream in(file, std::ios::binary);
    const std::string have((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    same(have, made, "the warnings Kiln Doctor reads are effect_texture_warnings.txt's");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && !std::strcmp(argv[1], "--write-warnings")) {
        std::ofstream out(argv[2], std::ios::binary);
        for (const auto& l : warnings()) out << l << "\n";
        return out ? 0 : 1;
    }
    sizes();
    sums();
    bounds();
    plans();
    everything_fits();
    what_stays();
    words();
    words_of_the_turns();
    lines();
    words_of_the_warning();
    once();
    doctor(argc > 1 ? argv[1] : "");
    std::printf("texture-pool-test: %s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
}
