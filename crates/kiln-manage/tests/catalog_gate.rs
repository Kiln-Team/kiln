// SPDX-License-Identifier: MIT
//! The catalog client (`src/crucible/catalog/`) is behind feature `catalog`: a build without it has none of its
//! addresses, words, keys or format names, and nothing turns it on by default. This test runs without the feature.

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

fn crate_dir() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
}

fn read(path: &Path) -> String {
    std::fs::read_to_string(path).unwrap_or_else(|e| panic!("{}: {e}", path.display()))
}

fn rust_files(dir: &Path, out: &mut Vec<PathBuf>) {
    for e in std::fs::read_dir(dir).unwrap() {
        let path = e.unwrap().path();
        if path.is_dir() {
            rust_files(&path, out);
        } else if path.extension().is_some_and(|e| e == "rs") {
            out.push(path);
        }
    }
}

#[test]
fn nothing_of_it_is_outside_its_folder() {
    let src = crate_dir().join("src");
    let module = src.join("crucible/catalog");
    let mut files = Vec::new();
    rust_files(&src, &mut files);
    files.push(crate_dir().join("build.rs"));
    let mut found = Vec::new();
    for file in files.iter().filter(|f| !f.starts_with(&module) && f.exists()) {
        let text = read(file);
        // the one line that names the module
        let text = text.replace("pub mod catalog;", "");
        for word in ITS_OWN {
            if text.contains(word) {
                found.push(format!("{}: {word}", file.display()));
            }
        }
    }
    assert!(found.is_empty(), "{found:#?}");
}

#[test]
fn the_module_is_declared_only_with_its_feature() {
    let text = read(&crate_dir().join("src/crucible/mod.rs"));
    let lines: Vec<&str> = text.lines().map(str::trim).collect();
    let at = lines.iter().position(|l| *l == "pub mod catalog;").expect("the module is declared");
    assert!(lines[at - 1].starts_with("#[cfg(feature = \"catalog\")]"), "{}", lines[at - 1]);
    assert_eq!(lines.iter().filter(|l| l.ends_with("mod catalog;")).count(), 1);
}

#[test]
fn its_test_files_and_fixtures_are_in_test_code_only() {
    let module = crate_dir().join("src/crucible/catalog");
    for e in std::fs::read_dir(&module).unwrap() {
        let path = e.unwrap().path();
        if path.extension().is_some_and(|e| e == "rs") {
            let text = read(&path);
            assert!(!text.contains("include_str!") && !text.contains("include_bytes!"), "{}", path.display());
            assert!(!text.contains("fixtures/"), "{}", path.display());
        }
    }
    let text = read(&module.join("mod.rs"));
    assert!(text.contains("#[cfg(test)]\nmod tests;") || text.contains("#[cfg(test)]\r\nmod tests;"));
}

/// Lines of a manifest without their comments.
fn manifest(path: &Path) -> Vec<String> {
    read(path).lines().map(|l| l.split(" #").next().unwrap_or("").trim().to_string()).filter(|l| !l.starts_with('#')).collect()
}

#[test]
fn no_feature_and_no_program_turns_it_on() {
    let own = manifest(&crate_dir().join("Cargo.toml"));
    assert!(own.contains(&"default = []".to_string()));
    let naming: Vec<&String> = own.iter().filter(|l| l.contains("\"catalog\"") || l.contains("/catalog\"")).collect();
    assert!(naming.is_empty(), "{naming:?}");
    let root = crate_dir().join("../..");
    for other in ["launcher/src-tauri/Cargo.toml", "crates/kiln-cli/Cargo.toml", "runner/kilnctl/Cargo.toml"] {
        for line in manifest(&root.join(other)) {
            assert!(!(line.contains("kiln-manage") && (line.contains("\"catalog\"") || line.contains("kiln-manage/catalog"))), "{other}: {line}");
        }
    }
}
