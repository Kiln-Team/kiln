// SPDX-License-Identifier: MIT
//! The catalog client (`src/crucible/catalog/`) is behind feature `catalog`: a build without it has none of its
//! addresses, words, keys or format names, and nothing turns it on by default. This test runs without the feature and
//! reads the sources: what is outside the client's folder says none of its words, and the folder is compiled only with
//! the feature.

use std::path::{Path, PathBuf};

/// What only the client may say.
const ITS_OWN: [&str; 13] = [
    "kiln.nexus/api",
    "signed-mod-version",
    "signed-feed",
    "crucible.mod-version",
    "crucible.feed",
    "mod-versions",
    "updates/crucible",
    "CATALOG_KEY",
    "crucible::catalog",
    // the contract's test keys
    "bd1eb9e16f2c5785",
    "7478056b12068185",
    "3e0qDYB4E7ni0mbUacaa1dVD6pRTc8/wKOzB/dXGOfU=",
    "fPi5mG3YMsfYf6U61u+IpBJFpmp6wnCQGCrQFaLxvUM=",
];

/// Where the programs that use this crate have their sources.
const SOURCES: [&str; 4] = ["crates", "launcher", "runner", "tools"];

/// Files that say its words and are in no program: the release's checks, and the tests against a local site.
const IN_NO_PROGRAM: [&str; 6] = [
    "launcher/scripts/catalog-off-programs.ts",
    "launcher/scripts/site-e2e.mjs",
    "launcher/src-tauri/src/commands/site/e2e.rs",
    "tools/release/lib/sitekey.py",
    "tools/release/release.sh",
    "tools/release/test_sitekey.py",
];

fn crate_dir() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
}

fn repo() -> PathBuf {
    crate_dir().parent().and_then(Path::parent).unwrap().to_path_buf()
}

fn module() -> PathBuf {
    repo().join("crates/kiln-manage/src/crucible/catalog")
}

fn read(path: &Path) -> String {
    let bytes = std::fs::read(path).unwrap_or_else(|e| panic!("{}: {e}", path.display()));
    String::from_utf8_lossy(&bytes).into_owned()
}

/// Files below `dir` that `wanted` takes, without what a build or a package manager made.
fn files(dir: &Path, wanted: &dyn Fn(&Path) -> bool, out: &mut Vec<PathBuf>) {
    for e in std::fs::read_dir(dir).unwrap_or_else(|e| panic!("{}: {e}", dir.display())) {
        let e = e.unwrap();
        let (path, name) = (e.path(), e.file_name());
        let kind = e.file_type().unwrap();
        if kind.is_dir() {
            if !["target", "node_modules", "dist", "gen", ".git"].iter().any(|n| name == *n) {
                files(&path, wanted, out);
            }
        } else if kind.is_file() && wanted(&path) {
            out.push(path);
        }
    }
}

fn is_source(path: &Path) -> bool {
    path.extension().and_then(|e| e.to_str()).is_some_and(|e| {
        ["rs", "ts", "tsx", "js", "jsx", "mjs", "json", "html", "css", "toml", "conf", "nsi", "nsh", "wxs", "desktop", "py", "sh"].contains(&e)
    })
}

/// The value of `CATALOG_KEY`, once it is filled in.
fn shipped_key() -> Option<String> {
    let keys = read(&module().join("keys.rs"));
    let value = keys.split_once("pub const CATALOG_KEY: &str = \"").expect("CATALOG_KEY").1.split_once('"').unwrap().0;
    (!value.is_empty()).then(|| value.to_string())
}

#[test]
fn nothing_of_it_is_outside_its_folder() {
    let mut words: Vec<String> = ITS_OWN.iter().map(|w| w.to_string()).collect();
    words.extend(shipped_key());
    let mut sources = Vec::new();
    for dir in SOURCES {
        files(&repo().join(dir), &is_source, &mut sources);
    }
    // the front end, the launcher's Rust side and this crate are among them
    for must in ["launcher/index.html", "launcher/src-tauri/Cargo.toml", "crates/kiln-manage/src/lib.rs", "runner/kilnctl/Cargo.toml"] {
        assert!(sources.contains(&repo().join(must)), "{must} was not read");
    }
    let this = repo().join("crates/kiln-manage/tests/catalog_gate.rs");
    let mut found = Vec::new();
    let mut said = Vec::new();
    for file in sources.iter().filter(|f| !f.starts_with(module()) && **f != this) {
        let name = file.strip_prefix(repo()).unwrap().to_string_lossy().replace('\\', "/");
        let mut text = read(file);
        if *file == repo().join("crates/kiln-manage/Cargo.toml") {
            // a comment is in no build
            text = manifest(&text).join("\n");
        }
        if IN_NO_PROGRAM.contains(&&*name) {
            said.extend(words.iter().any(|w| text.contains(w.as_str())).then_some(name));
            continue;
        }
        for word in words.iter().filter(|w| text.contains(w.as_str())) {
            found.push(format!("{name}: {word}"));
        }
    }
    assert!(found.is_empty(), "{found:#?}");
    // a name that says none of the words, or is gone, has no place in that list
    said.sort();
    assert_eq!(said, IN_NO_PROGRAM);
    // the tests' module is compiled into tests only
    let site = read(&repo().join("launcher/src-tauri/src/commands/site.rs"));
    assert!(site.contains("#[cfg(test)]\nmod e2e;"), "commands/site.rs: e2e is for tests only");
}

/// The words are the client's: one that was renamed there would be looked for in vain.
#[test]
fn the_words_looked_for_are_the_ones_it_has() {
    let mut sources = Vec::new();
    files(&module(), &is_source, &mut sources);
    let text: String = sources.iter().map(|f| read(f)).collect();
    for word in ITS_OWN {
        assert!(text.contains(word), "{word}");
    }
}

#[test]
fn the_module_is_declared_only_with_its_feature() {
    let text = read(&crate_dir().join("src/crucible/mod.rs"));
    let lines: Vec<&str> = text.lines().map(str::trim).collect();
    let at = lines.iter().position(|l| *l == "pub mod catalog;").expect("the module is declared");
    assert!(lines[at - 1].starts_with("#[cfg(feature = \"catalog\")]"), "{}", lines[at - 1]);
    assert_eq!(lines.iter().filter(|l| l.ends_with("mod catalog;")).count(), 1);
    // and no other file takes the folder in
    let mut sources = Vec::new();
    files(&repo().join("crates"), &|p| p.extension().is_some_and(|e| e == "rs"), &mut sources);
    let this = repo().join("crates/kiln-manage/tests/catalog_gate.rs");
    for file in sources.iter().filter(|f| !f.starts_with(module()) && **f != this) {
        assert!(!read(file).contains("crucible/catalog"), "{}", file.display());
    }
}

#[test]
fn its_test_files_and_fixtures_are_in_test_code_only() {
    let mut sources = Vec::new();
    files(&module(), &|p| p.extension().is_some_and(|e| e == "rs"), &mut sources);
    for path in sources.iter().filter(|p| !p.starts_with(module().join("tests"))) {
        let text = read(path);
        assert!(!text.contains("include_str!") && !text.contains("include_bytes!"), "{}", path.display());
        assert!(!text.contains("fixtures/"), "{}", path.display());
    }
    let text = read(&module().join("mod.rs")).replace("\r\n", "\n");
    assert!(text.contains("#[cfg(test)]\nmod tests;"));
}

/// A manifest's lines without their comments.
fn manifest(text: &str) -> Vec<String> {
    text.lines().map(|l| l.split(" #").next().unwrap_or("").trim().to_string()).filter(|l| !l.starts_with('#')).collect()
}

/// Whether a manifest turns this crate's feature on: `kiln-manage/catalog` in a feature, or `"catalog"` among the
/// features of a `kiln-manage` dependency, on one line, over several, or as a table of its own.
fn turns_it_on(text: &str) -> bool {
    let lines = manifest(text);
    let mut in_table = false;
    let mut in_entry = false;
    for line in &lines {
        if line.ends_with(']') && line.strip_prefix('[').is_some_and(|l| l.starts_with(|c: char| c == '[' || c.is_ascii_alphabetic())) {
            in_table = line.ends_with(".kiln-manage]");
            in_entry = false;
        }
        in_entry |= line.starts_with("kiln-manage ") || line.starts_with("kiln-manage=") || line.starts_with("kiln-manage.");
        if line.contains("kiln-manage/catalog") || line.contains("kiln-manage?/catalog") || ((in_table || in_entry) && line.contains("\"catalog\"")) {
            return true;
        }
        // an entry over several lines ends where its table does
        if in_entry && (line.ends_with('}') || (line.ends_with(']') && !line.contains('{')) || !line.contains(['{', '[', ',', '"'])) {
            in_entry = false;
        }
    }
    false
}

/// The launcher's `self-update` is the one place: the direct builds have it, the Nexus Mods build does not.
#[test]
fn only_the_launchers_self_update_turns_it_on() {
    let own = manifest(&read(&crate_dir().join("Cargo.toml")));
    assert!(own.contains(&"default = []".to_string()));
    let naming: Vec<&String> = own.iter().filter(|l| l.contains("\"catalog\"") || l.contains("/catalog\"")).collect();
    assert!(naming.is_empty(), "{naming:?}");
    let mut manifests = vec![repo().join("Cargo.toml")];
    for dir in SOURCES {
        files(&repo().join(dir), &|p| p.file_name().is_some_and(|n| n == "Cargo.toml"), &mut manifests);
    }
    let users: Vec<&PathBuf> = manifests.iter().filter(|m| read(m).contains("kiln-manage")).collect();
    assert!(users.len() >= 5, "{users:?}");
    let program = read(&repo().join("launcher/src-tauri/Cargo.toml"));
    let triggers: Vec<_> = manifest(&program).into_iter().filter(|l| l.contains("kiln-launcher-lib/mod-updates")).collect();
    assert!(triggers.len() == 1 && triggers[0].starts_with("self-update = ["), "{triggers:?}");
    let launcher = repo().join("launcher/src-tauri/src/Cargo.toml");
    assert!(users.contains(&&launcher));
    for user in users {
        let text = read(user);
        if *user != launcher {
            assert!(!turns_it_on(&text), "{}", user.display());
            continue;
        }
        let (mod_updates, rest): (Vec<String>, Vec<String>) = manifest(&text).into_iter().partition(|l| l.starts_with("mod-updates = ["));
        assert!(mod_updates.len() == 1 && mod_updates[0].contains("\"kiln-manage/catalog\""), "{mod_updates:?}");
        assert!(!turns_it_on(&rest.join("\n")), "something else in the launcher turns it on too");
    }
}

#[test]
fn every_way_to_turn_it_on_is_seen() {
    for on in [
        "[dependencies]\nkiln-manage = { path = \"x\", features = [\"zip\", \"catalog\"] }\n",
        "[dependencies]\nkiln-manage = { path = \"x\", features = [\n    \"zip\",\n    \"catalog\",\n] }\n",
        "[dependencies.kiln-manage]\npath = \"x\"\nfeatures = [\n  \"catalog\",\n]\n",
        "[target.'cfg(windows)'.dependencies.kiln-manage]\nfeatures = [\"catalog\"]\n",
        "[features]\nself-update = [\"kiln-manage/mod-updates\", \"kiln-manage/catalog\"]\n",
        "[features]\nself-update = [\n  \"kiln-manage?/catalog\",\n]\n",
        "[dependencies]\nkiln-manage.features = [\"catalog\"]\n",
    ] {
        assert!(turns_it_on(on), "{on}");
    }
    for off in [
        // kiln-cli's own feature of that name
        "[features]\ndefault = [\"catalog\", \"lint\"]\ncatalog = []\n[dependencies]\nkiln-manage = { path = \"x\", features = [\"full\"] }\n",
        "[dependencies]\nkiln-manage = { path = \"x\" }\n[features]\ndefault = [\"catalog\"]\n",
        "[dependencies]\n# kiln-manage/catalog\nkiln-manage = { path = \"x\" } # \"catalog\"\n",
    ] {
        assert!(!turns_it_on(off), "{off}");
    }
}
