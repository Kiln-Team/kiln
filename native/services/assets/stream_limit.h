// SPDX-License-Identifier: MIT
// gate: binder assets (the renderer's content-hash map, checked by assets.stream_limit)
// The game's limit on streamed textures (kiln#536). The renderer keeps them in a map from content hash to place, and a material
// that asks for a hash that is not in it stops the game. So a mod's texture that does not fit is never just left out: before the
// game's first registration its hash goes into that map as another name for a plain texture of the game's. The game's own loop
// then finds the hash and takes no place for it, and every material that asks for it finds the plain one. No list, resource or
// code of the game's changes. The game has such textures for every format but the HDR one: 16 x 16 constant maps, which its own
// materials name all the time. A start within the limit only gets its textures counted. See docs/re/texture-shapes.md.
#pragma once

#include "stream_shapes.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace ka::limit {
using shapes::Hash;
using shapes::number;

constexpr uint32_t kNearly = 500;  // with fewer places free than this, say what fills them
// kiln-game-value: sigdb assets/stream.map and stream.count, and the disp32s of the lookup. Checked before the first write.
constexpr size_t kMap = 0xf88, kMapBits = 0x08, kMapCapacity = 0x10, kMapKeys = 0x28, kMapValues = 0x40, kMapThreshold = 0x50,
                 kMapCount = 0x54;
constexpr uint32_t kMaxReferences = 0xffff;  // the game counts the materials holding a texture in 16 bits
constexpr uint32_t kPlainSide = 16;          // the game's constant maps
constexpr size_t kPlainRead = 32;            // of each format, the most named ones whose colour is looked at
constexpr int kLike = 80;                    // a plain one further off than this in some channel is no good likeness
constexpr int kDark = 64;                    // a colour map this dark may be a glow map: nothing brighter may stand in
constexpr uint8_t kSolid = 250;              // alpha from here on is opaque
constexpr size_t kNamed = 10;                // mods a line names before it counts the rest

// kiln-game-value: kept: keen::RenderStreamedTexture as the cook writes it. The content hash at +08 is what the registration reads (sigdb assets.stream_limit).
constexpr size_t kHeight = 2, kFormat = 5, kContent = 8, kTail = 0x28, kDescriptor = 0x58;
constexpr uint8_t kBc1 = 131, kBc1Srgb = 132, kBc4 = 139, kBc5 = 141, kBc7 = 145, kBc7Srgb = 146;
// The order a mod's textures are left out in: what is missed least comes first.
enum class Kind : uint8_t { normal, surface, mask, colour, other };

inline Kind kind_of(uint8_t format) {
    switch (format) {
        case kBc5: return Kind::normal;
        case kBc1:
        case kBc7: return Kind::surface;
        case kBc4: return Kind::mask;
        case kBc1Srgb:
        case kBc7Srgb: return Kind::colour;
        default: return Kind::other;
    }
}

// The renderer's own numbers. places: the table's size, slot zero included. ok: the map reads the way the game's code uses it.
struct Table {
    uint32_t places;
    uint64_t buckets = 0;
    bool ok = false;
};
template <class T>
T read(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}
// known: the number the renderer was made with (stream_places(), assets.h), for a map that can't be read.
inline Table table_of(const uint8_t* renderer, uint32_t known = shapes::kTextures) {
    Table t{known};
    if (!renderer) return t;
    const uint8_t* map = renderer + kMap;
    const auto places = read<uint32_t>(map + kMapThreshold);
    const auto buckets = read<uint64_t>(map + kMapCapacity);
    // A place is a 16-bit number, and the game makes at least twice as many buckets as places, a power of two of them.
    if (places < 2 || places > 0x10000 || !std::has_single_bit(buckets) || buckets < 2ull * places || buckets > (1u << 20)) return t;
    t.places = places;
    t.buckets = buckets;
    t.ok = true;
    return t;
}

// One content hash of the boot list, in the order the game meets it first.
struct Texture {
    Hash hash{};
    uint16_t width = 0, height = 0;
    uint8_t format = 0;
    uint32_t uses = 0;   // descriptors naming it: the most materials that can hold it at once
    bool stock = false;  // some descriptor of it has no mod's name
    bool card = false;   // one of a card cluster's four maps
    std::string mod;     // of the mods that name it, the first in alphabetical order
    const uint8_t* descriptor = nullptr;
};

struct HashOf {
    size_t operator()(const Hash& h) const { return (size_t{h[1]} << 32) ^ (size_t{h[2]} << 16) ^ h[3] ^ h[0]; }
};

struct Boot {
    std::vector<Texture> textures;
    std::unordered_map<Hash, uint32_t, HashOf> at;

    // Exactly as the game's loop: an empty hash is skipped, and the first descriptor of a hash is the one that counts.
    template <class Source>
    void note(const uint8_t* descriptor, Source source) {
        const auto hash = read<Hash>(descriptor + kContent);
        if (!hash[0]) return;
        const auto [it, fresh] = at.try_emplace(hash, static_cast<uint32_t>(textures.size()));
        if (fresh) {
            Texture t;
            t.hash = hash;
            t.width = read<uint16_t>(descriptor);
            t.height = read<uint16_t>(descriptor + kHeight);
            t.format = descriptor[kFormat];
            t.descriptor = descriptor;
            textures.push_back(std::move(t));
        }
        Texture& t = textures[it->second];
        ++t.uses;
        std::string mod = source(hash, descriptor);
        if (mod.empty()) t.stock = true;
        else if (t.mod.empty() || mod < t.mod) t.mod = std::move(mod);
    }
};

using Rgba = std::array<uint8_t, 4>;

struct Alias {
    uint32_t texture, stand;  // indices into Boot::textures
};

struct Result {
    uint32_t total = 0, usable = shapes::usable_textures(), over = 0, eligible = 0;
    bool written = false;
    std::vector<Alias> aliases;  // what was written
    std::string fill, warning;   // empty: nothing to say
};

// The plain textures of the game's that can stand in, and which one suits a mod's texture. They are of the same kind: a normal
// map for a normal map, a mask for a mask, and a colour only where a colour belongs (the sRGB formats keep those apart).
class Stands {
public:
    // added[i]: somebody added that texture; it is not one of the game's.
    template <class Colour>
    Stands(const Boot& boot, const std::vector<uint8_t>& added, Colour colour) : boot_(boot) {
        std::map<uint8_t, std::vector<uint32_t>> plain;
        for (uint32_t i = 0; i < boot.textures.size(); ++i) {
            const Texture& t = boot.textures[i];
            if (!added[i] && t.width && t.width <= kPlainSide && t.height && t.height <= kPlainSide) plain[t.format].push_back(i);
        }
        for (auto& [format, all] : plain) {
            std::sort(all.begin(), all.end(), [&](uint32_t a, uint32_t b) {
                const Texture &x = boot_.textures[a], &y = boot_.textures[b];
                return x.uses != y.uses ? x.uses > y.uses : x.hash < y.hash;
            });
            if (all.size() > kPlainRead) all.resize(kPlainRead);
            for (const uint32_t i : all) {
                Plain p{i, false, {}, boot_.textures[i].uses};
                p.read = colour(boot_.textures[i].hash, format, boot_.textures[i].descriptor, p.colour.data());
                plain_.push_back(p);
            }
        }
    }

    // Whether the game has anything plain for a texture of this format at all.
    bool any(uint8_t format) const {
        return std::any_of(plain_.begin(), plain_.end(), [&](const Plain& p) { return suits(p, kind_of(format), nullptr, false) >= 0; });
    }

    // The plain one nearest to what the texture is on the whole, and takes it. -1: none can stand in.
    // rgba: the texture's own last level, null when unread. like: only one that is a good likeness.
    int take(const Texture& t, const uint8_t* rgba, bool like) {
        const Kind kind = kind_of(t.format);
        Plain* best = nullptr;
        std::array<uint32_t, 3> best_score{};
        for (Plain& p : plain_) {
            const int distance = suits(p, kind, rgba, like);
            if (distance < 0 || p.references + t.uses > kMaxReferences) continue;
            const Texture& c = boot_.textures[p.texture];
            const std::array<uint32_t, 3> score{static_cast<uint32_t>(distance), c.format == t.format ? 0u : 1u,
                                                uint32_t{c.width} * c.height};
            // Equal ones: the more named one came first in plain_.
            if (!best || score < best_score) best = &p, best_score = score;
        }
        if (!best) return -1;
        best->references += t.uses;
        return static_cast<int>(best->texture);
    }

private:
    struct Plain {
        uint32_t texture;
        bool read;
        Rgba colour;
        uint32_t references;
    };
    static constexpr int kUnread = 1000;  // after every one whose colour is known

    // A mask's or a surface map's meaning depends on the slot it is in (metal, roughness, height), which its average keeps.
    // Unread ones get what shows least: a surface that is neither metal nor shiny, a mask of a half, and a black that does not glow.
    static Rgba target(Kind kind, const uint8_t* rgba) {
        if (rgba) return {rgba[0], rgba[1], rgba[2], rgba[3]};
        switch (kind) {
            case Kind::surface: return {0, 204, 255, 255};
            case Kind::mask: return {128, 128, 128, 255};
            default: return {0, 0, 0, 255};
        }
    }

    // How far the plain one is from what is wanted; -1: it cannot stand in.
    int suits(const Plain& p, Kind kind, const uint8_t* rgba, bool like) const {
        const Kind own = kind_of(boot_.textures[p.texture].format);
        if (own != kind || kind == Kind::other) return -1;  // nothing says which HDR texture is a dark one
        if (kind == Kind::normal) {
            if (!p.read) return like ? -1 : kUnread;
            // The flat one, whatever the mod's looks like. A leaning one lights the surface wrongly: rather leave out another texture.
            const int x = std::abs(int{p.colour[0]} - 128), y = std::abs(int{p.colour[1]} - 128);
            return x > 24 || y > 24 ? -1 : x + y;
        }
        if (like && (!rgba || !p.read)) return -1;
        // The game cuts a surface out where its colour map is see-through, so a see-through plain one would hide the model.
        if (kind == Kind::colour && p.read && p.colour[3] < kSolid) return -1;
        if (!p.read) return kUnread;
        const Rgba want = target(kind, rgba);
        int sum = 0;
        for (size_t c = 0; c < (kind == Kind::mask ? 1 : 3); ++c) {
            const int off = std::abs(int{p.colour[c]} - int{want[c]});
            if (like && off > kLike) return -1;
            // Red counts twice in a surface map: how much of it is metal, or how far it leans when it is a normal map in this format.
            sum += kind == Kind::surface && !c ? 2 * off : off;
        }
        if (like && kind == Kind::colour) {
            if (want[3] < kSolid) return -1;  // cut out or a decal: any plain one fills it in
            const bool dark = want[0] < kDark && want[1] < kDark && want[2] < kDark;
            if (dark && (p.colour[0] > want[0] || p.colour[1] > want[1] || p.colour[2] > want[2])) return -1;
        }
        return sum;
    }

    const Boot& boot_;
    std::vector<Plain> plain_;  // by format, the most named first
};

// A foliage card's four maps lie in one resource right behind each other (every other resource keeps its maps in an array with
// 8 bytes between them). Its mask is the card's shape and its normal map is in a surface map's format, so a plain one would
// show a slab or nothing at all: these maps always stay.
// kiln-game-value: kept: keen::CardClusterResource, the boot loop's list of it (docs/re/texture-shapes.md).
inline void mark_cards(Boot& boot, const uint8_t* const* list, size_t count) {
    std::vector<uintptr_t> places(count);
    for (size_t i = 0; i < count; ++i) places[i] = reinterpret_cast<uintptr_t>(list[i]);
    std::sort(places.begin(), places.end());
    const auto listed = [&](uintptr_t p) { return std::binary_search(places.begin(), places.end(), p); };
    for (size_t i = 0; i < count; ++i) {
        const auto p = reinterpret_cast<uintptr_t>(list[i]);
        if (!listed(p + kDescriptor) && !listed(p - kDescriptor)) continue;
        const auto it = boot.at.find(read<Hash>(list[i] + kContent));
        if (it != boot.at.end()) boot.textures[it->second].card = true;
    }
}

// The places of the textures that stay, written into the map as further names. All of the map is checked first, so it is
// changed as a whole or not at all: the constructor's one entry (a zero hash at slot zero) and nothing else.
inline bool write(uint8_t* renderer, const Boot& boot, const std::vector<Alias>& aliases) {
    const Table table = table_of(renderer);
    if (!table.ok) return false;
    uint8_t* map = renderer + kMap;
    auto* bits = read<uint8_t*>(map + kMapBits);
    auto* keys = read<uint8_t*>(map + kMapKeys);
    auto* values = read<uint8_t*>(map + kMapValues);
    if (!bits || !keys || !values || read<uint32_t>(map + kMapCount) != 1 || read<uint64_t>(bits) != 1 ||
        read<Hash>(keys) != Hash{} || read<uint16_t>(values) != 0) return false;
    for (uint64_t word = 1; word < table.buckets / 64; ++word)
        if (read<uint64_t>(bits + word * 8)) return false;

    // The places the game's loop will give: one by one, in list order, to every hash that is not in the map yet.
    std::vector<uint8_t> stays_out(boot.textures.size(), 0);
    for (const Alias& a : aliases) stays_out[a.texture] = 1;
    std::vector<uint16_t> place(boot.textures.size(), 0);
    uint32_t next = 1;
    for (size_t i = 0; i < boot.textures.size(); ++i)
        if (!stays_out[i]) place[i] = static_cast<uint16_t>(next++);
    if (next > table.places) return false;

    const uint64_t mask = table.buckets - 1;
    for (const Alias& a : aliases) {
        const Hash& hash = boot.textures[a.texture].hash;
        uint64_t slot = hash[1] & mask;
        while (bits[slot / 8] >> (slot % 8) & 1) slot = (slot + 1) & mask;
        std::memcpy(keys + slot * 16, hash.data(), 16);
        std::memcpy(values + slot * 2, &place[a.stand], 2);
        bits[slot / 8] = static_cast<uint8_t>(bits[slot / 8] | 1u << (slot % 8));
    }
    return true;
}

// "a.big 200 of 1,000, b.middle 20 of 300, and 2 more mods": the first ten of `mods`, each as `say` puts it.
template <class Mods, class Say>
std::string names(const Mods& mods, Say say) {
    std::string out;
    for (size_t i = 0; i < mods.size() && i < kNamed; ++i) out += (i ? ", " : "") + say(mods[i]);
    if (mods.size() > kNamed) out += ", and " + number(mods.size() - kNamed) + (mods.size() == kNamed + 1 ? " more mod" : " more mods");
    return out;
}

// "game or unknown 15,233, a.big 1,000, ... and 2 more mods": what fills the table, the biggest ten mods.
inline std::string fill_line(const Boot& boot, uint32_t usable) {
    std::map<std::string, uint32_t> mods;
    uint32_t stock = 0;
    for (const Texture& t : boot.textures) {
        if (t.stock || t.mod.empty()) ++stock;
        else ++mods[t.mod];
    }
    std::vector<std::pair<std::string, uint32_t>> order(mods.begin(), mods.end());
    std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    const auto total = static_cast<uint32_t>(boot.textures.size());
    std::string out = "streamed textures: " + number(total) + " of " + number(usable) + ", " +
                      (total > usable ? number(total - usable) + " over" : number(usable - total) + " free") + "; game or unknown " +
                      number(stock);
    if (!order.empty()) out += ", " + names(order, [](const auto& m) { return m.first + " " + number(m.second); });
    return out;
}

// Which of the mods' textures stay out, and what shows in their place. Fewer than r.over in r.aliases: not enough of them can.
// brought: how many textures each mod added.
template <class Added, class Colour>
void choose(Result& r, const Table& table, Boot& boot, const uint8_t* const* list, size_t count, Added added, Colour colour,
            std::map<std::string, uint32_t>& brought) {
    // A name goes by the bytes, so a mod that brings bytes the game has too would own the game's texture. What ships is the game's.
    std::vector<uint8_t> is_added(boot.textures.size());
    for (size_t i = 0; i < boot.textures.size(); ++i) {
        Texture& t = boot.textures[i];
        is_added[i] = added(t.hash);
        if (!is_added[i]) t.stock = true, t.mod.clear();
    }
    mark_cards(boot, list, count);
    Stands stands(boot, is_added, colour);
    // Only a mod's own textures can stay out: new content that no nameless descriptor asks for.
    std::map<std::string, std::vector<uint32_t>> candidates;
    for (uint32_t i = 0; i < boot.textures.size(); ++i) {
        const Texture& t = boot.textures[i];
        if (t.stock || t.mod.empty()) continue;
        ++brought[t.mod];
        if (t.card || !stands.any(t.format)) continue;
        candidates[t.mod].push_back(i);
        ++r.eligible;
    }
    // Further names take buckets, never places. Leave an eighth of the buckets empty so that a search stays short.
    if (r.over > r.eligible || r.over > table.buckets - table.places - table.buckets / 8) return;
    // The mod with the most gives first, so that as few mods as possible lose any; equal ones go by name.
    std::vector<std::pair<std::string, std::vector<uint32_t>>> order(candidates.begin(), candidates.end());
    std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.second.size() > b.second.size(); });
    for (auto& [_, textures] : order)
        std::sort(textures.begin(), textures.end(), [&](uint32_t a, uint32_t b) {
            const Texture &x = boot.textures[a], &y = boot.textures[b];
            return kind_of(x.format) != kind_of(y.format) ? kind_of(x.format) < kind_of(y.format) : x.hash < y.hash;
        });
    struct Own {
        bool asked = false, read = false, out = false;
        Rgba rgba{};
    };
    std::vector<Own> own(boot.textures.size());  // each is read once at most
    // Over all mods first what hardly shows, then the colour maps that have a likeness, and only when the start still needs it the
    // ones that have none (cut out, or far from every plain one): those look wrong, but the game starts.
    for (int pass = 0; pass < 3; ++pass)
        for (const auto& [_, textures] : order)
            for (const uint32_t i : textures) {
                if (r.aliases.size() == r.over) return;
                const Texture& t = boot.textures[i];
                const Kind kind = kind_of(t.format);
                Own& o = own[i];
                if (o.out || (pass < 2 && (kind == Kind::colour) != (pass == 1))) continue;
                if (!o.asked && kind != Kind::normal) o.asked = true, o.read = colour(t.hash, t.format, t.descriptor, o.rgba.data());
                const int stand = stands.take(t, o.read ? o.rgba.data() : nullptr, pass < 2);
                if (stand < 0) continue;
                o.out = true;
                r.aliases.push_back({i, static_cast<uint32_t>(stand)});
            }
}

// source(hash, descriptor): the mod a descriptor is from, empty for unknown. added(hash): somebody added this content; the game
// does not ship it. colour(hash, format, descriptor, rgba): the texture's last 1 x 1 level; false: unread. Those two may read
// files, and a start within the limit asks neither.
template <class Source, class Added, class Colour>
Result relieve(uint8_t* renderer, const uint8_t* const* list, size_t count, Source source, Added added, Colour colour,
               uint32_t known = shapes::kTextures) {
    Result r;
    const Table table = table_of(renderer, known);
    r.usable = shapes::usable_textures(table.places);
    Boot boot;
    for (size_t i = 0; i < count; ++i) boot.note(list[i], source);
    r.total = static_cast<uint32_t>(boot.textures.size());
    r.over = r.total > r.usable ? r.total - r.usable : 0;
    std::map<std::string, uint32_t> brought;
    if (r.over && table.ok) choose(r, table, boot, list, count, added, colour, brought);
    if (r.total + kNearly > r.usable) r.fill = fill_line(boot, r.usable);
    if (!r.over) return r;
    const bool enough = r.aliases.size() == r.over;
    r.written = enough && write(renderer, boot, r.aliases);

    const std::string head = "streamed textures: " + number(r.over) + " more than the game's " + number(r.usable) + " (" +
                             number(r.total) + " in all)";
    const std::string which = " off some mods with many textures (a world can lose the items of a mod that is off).";
    if (!r.written) {
        std::string why = " and Kiln cannot leave any out on this game build";
        if (table.ok && !r.eligible) why = " and Kiln knows of none that it can leave out (only textures that mods added)";
        else if (table.ok && r.eligible < r.over) why = " and Kiln can leave out only " + number(r.eligible) + " of them (only textures that mods added)";
        else if (table.ok && !enough) why = " and Kiln cannot leave out that many";
        r.aliases.clear();
        r.warning = head + why + ", so the game stops at start with \"too many streamed textures\". Switch" + which;
        return r;
    }
    std::map<std::string, uint32_t> lost;
    for (const Alias& a : r.aliases) ++lost[boot.textures[a.texture].mod];
    std::vector<std::pair<std::string, uint32_t>> most(lost.begin(), lost.end());
    std::stable_sort(most.begin(), most.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    r.warning = head + ". So that the game can start, " + number(r.over) + (r.over == 1 ? " texture of mods shows" : " textures of mods show") +
                " a plain one of the game's instead: " +
                names(most, [&](const auto& m) { return m.first + " " + number(m.second) + " of " + number(brought[m.first]); }) +
                ". To get them all back, switch" + which;
    return r;
}
}  // namespace ka::limit
