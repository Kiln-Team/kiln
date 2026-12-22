//! The contract's API answers read as the client's types: every fixture parses, an unknown field is ignored, a field a
//! table marks "never" absent is required.

use super::*;
use crate::crucible::catalog::answers::{Index, ModVersion, Project, VersionsPage};
use serde::de::DeserializeOwned;
use serde_json::Value;

fn named(prefix: &str) -> Vec<String> {
    let mut names: Vec<String> = std::fs::read_dir(fixtures_dir().join("api-v1"))
        .unwrap()
        .filter_map(|e| e.unwrap().file_name().into_string().ok())
        .filter(|n| n.starts_with(prefix) && n.ends_with(".json"))
        .collect();
    names.sort();
    names
}

/// Parses the fixture; then again with a field added; then without each field of `required`.
fn check<T: DeserializeOwned>(name: &str, required: &[&str]) -> T {
    let mut v = json(name);
    let parsed = |v: &Value| serde_json::from_value::<T>(v.clone());
    let first = parsed(&v).unwrap_or_else(|e| panic!("{name}: {e}"));
    v["aFieldOfLater"] = serde_json::json!({"x": [null]});
    assert!(parsed(&v).is_ok(), "{name} with an unknown field");
    for field in required {
        let mut less = v.clone();
        assert!(less.as_object_mut().unwrap().remove(*field).is_some(), "{name} has no {field}");
        assert!(parsed(&less).is_err(), "{name} without {field}");
    }
    first
}

#[test]
fn the_index() {
    for name in ["index.json", "index-closed.json"] {
        let ix: Index = check(name, &["api", "minClient", "features", "cdn", "feed", "shard", "record", "file"]);
        assert!(ix.has("mods") && ix.has("feed"));
    }
}

#[test]
fn projects() {
    let names = named("project");
    assert!(names.len() >= 7, "{names:?}");
    for name in names {
        let p: Project = check(
            &name,
            &["id", "slug", "url", "title", "summary", "icon", "cover", "owner", "team", "kinds", "sides", "categories", "adult", "downloads", "published",
                "updated", "latest", "upvotes", "comments", "lang", "body", "images", "banner", "links", "licence", "members", "latestRelease", "latestBeta",
                "created"],
        );
        assert!(crate::crucible::catalog::envelope::is_project_id(&p.id), "{name}");
    }
}

#[test]
fn versions() {
    let page: VersionsPage = check("versions.json", &["versions", "next"]);
    assert!(!page.versions.is_empty());
}

#[test]
fn mod_versions() {
    let names: Vec<String> = named("mod-version").into_iter().filter(|n| !["mod-version-notes.json", "mod-version-report.json"].contains(&n.as_str())).collect();
    assert!(names.len() >= 6, "{names:?}");
    for name in names {
        let v: ModVersion = check(
            &name,
            &["id", "project", "version", "channel", "state", "stateAt", "published", "api", "builds", "side", "changelog", "files", "deps", "downloads",
                "checks", "compat", "review", "record"],
        );
        assert!(v.parts.is_empty(), "{name}");
    }
}

#[test]
fn a_mod_version_of_several_mods_names_them() {
    let mut v = json("mod-version.json");
    v["parts"] = serde_json::json!([
        {"kind": "emf", "mod": "beastmaster", "name": "Beastmaster", "version": "1.2.0", "side": "both"},
        {"kind": "eml", "mod": "emf_beastmaster_bear", "name": "emf_beastmaster_bear", "version": "", "side": "both"}
    ]);
    let v: ModVersion = serde_json::from_value(v).unwrap();
    assert_eq!(v.parts.len(), 2);
    assert_eq!((v.parts[0].mod_id.as_str(), v.parts[1].version.as_str()), ("beastmaster", ""));
}
