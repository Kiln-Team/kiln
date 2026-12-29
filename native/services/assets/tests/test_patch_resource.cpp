// SPDX-License-Identifier: MIT
// A resource entry's "patch" list (assets.cpp patch_resource, cut out by tests/run.sh into patch_resource.inc): a patch that
// cannot be made (a refused path, an unreadable blob, an offset past the resource's end, a blob Kiln cannot serve, a blob this
// game's cook did not make) leaves the resource out whole, so the game is never handed a resource whose ContentHash was not
// filled in; a good list writes each blob's hash at its offset.
#include <algorithm>
#include <set>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "nlohmann/json.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

struct HashK {
    uint32_t size, h0, h1, h2;
};
static HashK content_hash_of(const void* data, size_t len) {
    const auto* p = static_cast<const uint8_t*>(data);
    return {static_cast<uint32_t>(len), len ? p[0] + 1u : 1u, 2u, 3u};
}
// a stand-in for assets.cpp safe_path: ".." refused, everything else under base
static bool safe_path(const fs::path& base, const std::string& rel, fs::path* out, std::string* why) {
    if (rel.empty() || rel.find("..") != std::string::npos) {
        *why = "outside the mod's assets folder";
        return false;
    }
    *out = base / rel;
    return true;
}

#include "../blob_file.h"
using ka::BlobFile;
struct TestFile final : BlobFile {
    using BlobFile::BlobFile;
    bool read(uint64_t, uint8_t*, size_t, std::string*) const override { return false; }
};
using KilnOwner = struct Mod*;
constexpr int KILN_OK = 0;
static int op_blob_add(KilnOwner, const void*, size_t, void*, std::shared_ptr<const BlobFile>, const HashK*);
#include "patch_resource.inc"

static int g_fail = 0;
static void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_fail;
}

struct Mod {
    std::map<std::string, std::vector<uint8_t>> files;  // blob name -> bytes; a missing name cannot be read
    std::string not_made;                               // a blob this game's cook did not make
    bool serve = true;
    ServedBlobs served;
    int reads = 0;
    std::vector<std::string> backed;
    int added = 0;
    std::weak_ptr<const BlobFile> previous;
    bool released = true;
    std::vector<std::string> fails;

    bool run(const char* list, std::vector<uint8_t>* res, bool look = false) {
        const fs::path base = "mod/assets";
        auto read = [&](const fs::path& p, std::vector<uint8_t>* out, std::string* why, std::shared_ptr<const BlobFile>* file) {
            const auto it = files.find(p.lexically_relative(base).generic_string());
            if (it == files.end()) {
                *why = "cannot be read";
                return false;
            }
            ++reads;
            *file = std::make_shared<TestFile>(it->first);
            *out = it->second;
            return true;
        };
        auto made_here = [&](const fs::path& p, const std::vector<uint8_t>&) {
            return p.lexically_relative(base).generic_string() != not_made;
        };
        auto fail = [&](const std::string& m) { fails.push_back(m); };
        return patch_resource(this, json::parse(list), base, res, read, made_here, fail, served, look);
    }
};
static int op_blob_add(KilnOwner mod, const void*, size_t, void*, std::shared_ptr<const BlobFile> file, const HashK*) {
    if (!mod->serve) return 1;
    // This stand-in takes no ownership. Its weak reference tracks the lifetime of the
    // ManifestBlob, including the byte vector used to stage Windows content files.
    mod->released &= mod->previous.expired();
    mod->previous = file;
    if (file) mod->backed.push_back(file->name);
    ++mod->added;
    return KILN_OK;
}

int main() {
    {
        using ka::Drive;
        ka::DriveCache cache;
        int calls = 0;
        auto other = [&] { ++calls; return Drive::Solid; };
        check(cache.get(1, false, other) == Drive::Unknown && !calls, "no volume probe on reload");
        auto first = cache.get(1, true, [&] {
            check(cache.get(1, true, other) == Drive::Unknown && !calls, "an active probe is never repeated");
            check(cache.get(2, true, other) == Drive::Solid, "another volume can finish during a probe");
            return Drive::Rotating;
        });
        check(first == Drive::Rotating && cache.get(1, false, other) == first && calls == 1, "reuse the boot drive result");
    }
    for (bool wine : {false, true}) {
        ka::BlobBudget budget;
        bool ok = true;
        for (unsigned i = 0; i < ka::BlobBudget::limit(wine); ++i) ok &= budget.take(wine);
        check(ok && !budget.take(wine), "excess files are refused");
        budget.release();
        check(budget.take(wine) && !budget.take(wine), "unloading releases one file slot");
    }
    {
        auto entries = json::parse(R"([{"kind":"blob","file":"tiny"},{"kind":"blob","file":"small"},
              {"kind":"resource","patch":[{"blob":"small"},{"blob":"huge"},{"blob":"huge"}]},
              {"kind":"blob","file":"client","side":"client"},{"kind":"blob","file":"../bad"},null])");
        const std::vector<bool> server(entries.size(), false);
        int hints = 0;
        auto size = [&](const fs::path& path) {
            ++hints;
            return path == "tiny" ? 1 : path == "small" ? 10 : 1000;
        };
        check(smaller_blobs(entries, {}, server, 3, size).empty() && hints == 0, "no size probes when the manifest fits");
        check(smaller_blobs(entries, {}, server, 2, size) == std::set<fs::path>{"tiny"} && hints == 3,
              "the large patch at the end wins a handle over the first tiny blob, once per path");
    }
    const std::vector<uint8_t> blank(48, 0xEE);
    {
        Mod m;
        auto res = blank;
        check(m.run("null", &res) && !m.added && res == blank, "a null optional list has no patches");
    }
    {
        Mod m;
        m.files = {{"a.blob", {7, 7}}, {"b.blob", {9}}};
        std::vector<uint8_t> res = blank;
        const bool ok = m.run(R"([{"blob": "a.blob", "offset": 0}, {"blob": "b.blob", "offset": 32}])", &res);
        HashK a, b;
        std::memcpy(&a, res.data(), 16);
        std::memcpy(&b, res.data() + 32, 16);
        check(m.released, "each staging copy is released before registering the next patch");
        check(m.backed == std::vector<std::string>{"a.blob", "b.blob"}, "patches pass both original files to the store");
        check(ok && m.fails.empty() && m.added == 2 && a.size == 2 && a.h0 == 8 && b.size == 1 && b.h0 == 10 && res[16] == 0xEE,
              "a good list writes each blob's hash at its offset and serves both blobs");
        auto next = blank;
        check(m.run(R"([{"blob":"a.blob"},{"blob":"a.blob","offset":16}])", &next) && m.reads == 2 && m.added == 2 &&
                  !std::memcmp(next.data(), &a, 16) && !std::memcmp(next.data() + 16, &a, 16),
              "a later patch reuses a served manifest blob without reading it again");
    }
    {
        Mod m;
        m.files = {{"coat.blob", {7, 7}}};
        const char* patch = R"([{"blob": "coat.blob", "offset": 0}])";
        auto res = blank;
        check(!m.run(patch, &res, true) && !m.added, "a stale list cannot patch a look onto another mesh");
        const auto expected = content_hash_of(m.files["coat.blob"].data(), 2);
        std::memcpy(res.data(), &expected, sizeof expected);
        check(m.run(patch, &res, true) && m.backed == std::vector<std::string>{"coat.blob"}, "a matching look keeps its file");
        m.files.clear();
        check(m.run(patch, &res, true) && m.added == 1, "another colour reuses the mesh already served");
        res = blank;
        check(!m.run(patch, &res, true), "another colour still has to match the shared mesh");
    }
    struct Case {
        const char* what;
        const char* list;
        const char* not_made;
        bool serve;
    };
    const Case bad[] = {
        {"a refused blob path", R"([{"blob": "a.blob", "offset": 0}, {"blob": "../x.blob", "offset": 16}])", "", true},
        {"an unreadable blob", R"([{"blob": "a.blob", "offset": 0}, {"blob": "gone.blob", "offset": 16}])", "", true},
        {"an offset past the resource's end", R"([{"blob": "a.blob", "offset": 0}, {"blob": "a.blob", "offset": 40}])", "", true},
        {"a negative offset", R"([{"blob": "a.blob", "offset": -1}])", "", true},
        {"an offset above 32 bits", R"([{"blob":"a.blob", "offset":4294967296}])", "", true},
        {"a fractional offset", R"([{"blob":"a.blob", "offset":0.5}])", "", true},
        {"a malformed list", "false", "", true},
        {"a blob this game's cook did not make", R"([{"blob": "a.blob", "offset": 0}])", "a.blob", true},
        {"a blob Kiln cannot serve", R"([{"blob": "a.blob", "offset": 0}])", "", false},
    };
    for (const Case& c : bad) {
        Mod m;
        m.files = {{"a.blob", {7, 7}}};
        m.not_made = c.not_made;
        m.serve = c.serve;
        std::vector<uint8_t> res = blank;
        const bool ok = m.run(c.list, &res);
        const bool said = !m.fails.empty() || *c.not_made;  // made_here says it itself for a cooked file
        const std::string what = std::string(c.what) + " leaves the resource out whole, with a reason";
        check(!ok && said && !m.added && res == blank, what.c_str());
    }
    std::printf("patch-resource: %d failures\n", g_fail);
    return g_fail ? 1 : 0;
}
