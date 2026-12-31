//! Getting a version's record: the address, the checks, the taken-back list, what is kept, and `parts`.

use super::site::{ok, status};
use super::*;
use crate::crucible::catalog::record::{plain_file_name, verify};
use crate::crucible::catalog::{Record, Want};
use crate::manifest::ModKind;

/// The feed and these records.
fn bench(name: &str, records: &[(&str, &str)]) -> Bench {
    let b = Bench::new(name);
    b.open_site_with_feed();
    for (id, file) in records {
        b.site.put(&record_url(id), ok(fixture(file)));
    }
    b
}

fn get(b: &Bench, id: &str, project: Option<&str>, exact: bool) -> Result<Record, Failure> {
    b.client().record(&Want { id, project, exact })
}

#[test]
fn a_record_is_fetched_checked_against_the_feed_and_kept() {
    let b = bench("record", &[(RECORD, "record.json")]);
    let record = get(&b, RECORD, Some(PROJECT), false).unwrap();
    assert_eq!((record.project.as_str(), record.version.as_str(), record.primary().size), (PROJECT, "1.4.0", 153_755));
    assert_eq!(record.mods(), [("kiln", "steady-lanterns")]);
    assert!(!record.withdrawn);
    assert_eq!(record.deps[1].url.as_deref(), Some("https://example.org/tallow-core"));
    assert!(record.holds_exactly(0, &[(ModKind::Kiln, "Steady-Lanterns")]));
    assert!(!record.holds_exactly(0, &[(ModKind::Eml, "steady-lanterns")]));
    assert!(!record.holds_exactly(0, &[(ModKind::Kiln, "steady-lanterns"), (ModKind::Kiln, "other")]));
    assert!(!record.holds_exactly(0, &[]));
    assert_eq!(b.site.asked(&record_url(RECORD)), 1);

    b.site.forget();
    assert_eq!(get(&b, RECORD, None, false).unwrap(), record);
    assert_eq!(b.site.urls(), Vec::<String>::new(), "the kept record and the kept feed");

    // a broken kept file is thrown away and the record fetched again
    std::fs::write(b.cache(&format!("records/{RECORD}.json")), fixture("record-fail-bad-signature.json")).unwrap();
    assert_eq!(get(&b, RECORD, None, false).unwrap(), record);
    assert_eq!(b.site.asked(&record_url(RECORD)), 1);
}

#[test]
fn a_record_that_does_not_pass_is_not_kept() {
    for (file, why) in [
        ("record-fail-bad-signature.json", Check::BadSignature),
        ("record-fail-wrong-kind.json", Check::WrongKind),
        ("record-fail-other-id.json", Check::OtherId),
        ("record-fail-pack-relabelled.json", Check::WrongFormat),
        ("record-fail-no-files.json", Check::BadPayload),
        ("record-fail-unknown-key.json", Check::UnknownKey),
    ] {
        let b = bench("record-bad", &[(RECORD, file)]);
        assert_eq!(get(&b, RECORD, None, false), Err(untrusted(why)), "{file}");
        assert!(!b.cache(&format!("records/{RECORD}.json")).exists(), "{file}");
    }
}

#[test]
fn a_record_of_another_project_or_one_taken_back_is_refused() {
    let b = bench("record-project", &[(LIBRARY_RECORD, "record-fail-other-project.json"), (QUARANTINED, "record-fail-revoked.json")]);
    assert_eq!(get(&b, LIBRARY_RECORD, Some(PROJECT), false), Err(untrusted(Check::OtherProject)));
    assert_eq!(get(&b, LIBRARY_RECORD, Some(LIBRARY), false).unwrap().slug, "cinder-library");
    // the kept record is checked for the project asked for now
    assert_eq!(get(&b, LIBRARY_RECORD, Some(PROJECT), false), Err(untrusted(Check::OtherProject)));
    for exact in [false, true] {
        assert_eq!(get(&b, QUARANTINED, None, exact), Err(untrusted(Check::Revoked)));
    }
}

/// The API's answer for the withdrawn version.
fn shown(state: &str, state_at: &str) -> String {
    let mut v = json("mod-version.json");
    v["id"] = WITHDRAWN.into();
    v["project"] = serde_json::json!({"id": "prj_ipveuec6kkdykeljtkhqddd3ab", "slug": "quiet-workshop", "title": "Quiet Workshop"});
    v["state"] = state.into();
    v["stateAt"] = state_at.into();
    v.to_string()
}

#[test]
fn a_withdrawn_version_is_had_only_by_name_and_for_30_days() {
    let api = format!("{NEXUS}/mod-versions/{WITHDRAWN}");
    // the fixtures' clock is 2026-12-19T12:00:00Z
    for (answer, expected) in [
        (ok(shown("withdrawn", "2026-12-10T12:00:00.000Z")), Ok(())),
        (ok(shown("withdrawn", "2026-11-19T12:00:00.000Z")), Ok(())),
        (ok(shown("withdrawn", "2026-11-19T11:59:00.000Z")), Err(Failure::Gone)),
        (ok(shown("published", "2026-12-10T12:00:00.000Z")), Ok(())),
        (ok(shown("quarantined", "2026-12-10T12:00:00.000Z")), Err(untrusted(Check::Revoked))),
        (ok(shown("withdrawn", "yesterday")), Err(unavailable(Unavailable::BadAnswer))),
        (status(410), Err(Failure::Gone)),
        (status(500), Err(unavailable(Unavailable::Server(500)))),
    ] {
        let b = bench("withdrawn", &[(WITHDRAWN, "record-withdrawn.json")]);
        for base in [NEXUS, FROSTDEV] {
            b.site.put(&format!("{base}/mod-versions/{WITHDRAWN}"), answer.clone());
        }
        assert_eq!(get(&b, WITHDRAWN, None, false), Err(untrusted(Check::Revoked)));
        assert_eq!(b.site.asked(&api), 0, "not asked for by name");
        assert_eq!(get(&b, WITHDRAWN, None, true).map(|r| assert!(r.withdrawn)), expected);
    }
}

#[test]
fn without_a_checked_feed_there_is_no_record() {
    let b = Bench::new("record-no-feed");
    b.open_site();
    b.site.put(&record_url(RECORD), ok(fixture("record.json")));
    assert_eq!(get(&b, RECORD, None, false), Err(unavailable(Unavailable::Closed(404))));
    let b = bench("record-old-feed", &[(RECORD, "record.json")]);
    b.advance(48 * HOUR);
    assert_eq!(get(&b, RECORD, None, false), Err(untrusted(Check::Stale)));
}

#[test]
fn what_the_record_address_answers() {
    for (answer, failure) in [
        (status(404), Failure::NotFound),
        (status(410), Failure::Gone),
        (status(500), unavailable(Unavailable::Server(500))),
        (status(403), unavailable(Unavailable::Closed(403))),
        (ok(vec![b' '; 2 * 1024 * 1024]), unavailable(Unavailable::BadAnswer)),
    ] {
        let b = bench("record-status", &[]);
        b.site.put(&record_url(RECORD), answer);
        assert_eq!(get(&b, RECORD, None, false), Err(failure));
    }
    let b = bench("record-id", &[]);
    for id in ["", "../x", "mv_short", PROJECT] {
        assert_eq!(get(&b, id, None, false), Err(Failure::NotFound), "{id}");
    }
    assert_eq!(b.site.urls(), Vec::<String>::new());
}

// ------------------------------------------------------------------------------------------------ several mods

/// `record-parts.json` with its list of parts changed.
fn with_parts(change: impl FnOnce(&mut serde_json::Value)) -> Result<Record, Check> {
    verify(&signed("record-parts.json", |p| change(&mut p["parts"])), &test_keys(), PARTS_RECORD, None)
}

#[test]
fn a_record_with_parts_holds_all_of_them() {
    let four = with_parts(|_| {}).unwrap();
    assert_eq!(four.mods(), [("emf", "wildfold"), ("eml", "wildfold_bear"), ("eml", "wildfold_herds"), ("eml", "wildfold_trails")]);
    let list = four.parts.as_ref().unwrap();
    assert_eq!((list[0].api.as_deref(), list[1].api.as_deref(), list[3].side.as_str()), (Some(">=0.2.60"), None, "client"));
    let found = [
        (ModKind::Eml, "wildfold_trails"),
        (ModKind::Emf, "Wildfold"),
        (ModKind::Eml, "WILDFOLD_Bear"),
        (ModKind::Eml, "wildfold_herds"),
    ];
    assert!(four.holds_exactly(0, &found));
    assert!(!four.holds_exactly(0, &found[..3]), "one fewer");
    assert!(!four.holds_exactly(0, &[found[0], found[1], found[2], (ModKind::Eml, "stranger")]), "one other");
    assert!(!four.holds_exactly(0, &[found[0], found[1], found[2], found[3], (ModKind::Eml, "stranger")]), "one more");
    assert!(!four.holds_exactly(0, &[found[0], found[1], found[2], found[2]]), "one twice");
    assert!(!four.holds_exactly(0, &[found[0], (ModKind::Eml, "wildfold"), found[2], found[3]]), "one of another kind");
}

/// Entries `n` more than the four, each with an id of its own.
fn more(parts: &mut serde_json::Value, n: usize) {
    let list = parts.as_array_mut().unwrap();
    for i in 0..n {
        let mut part = list[1].clone();
        part["mod"] = format!("pack_{i}").into();
        list.push(part);
    }
}

#[test]
fn parts_have_2_to_20_entries_as_described() {
    assert_eq!(with_parts(|p| more(p, 16)).unwrap().mods().len(), 20);
    assert_eq!(with_parts(|p| p[2]["version"] = "".into()).unwrap().parts.unwrap()[2].version, "", "its files name none");
    assert!(with_parts(|p| p[1] = serde_json::json!({"kind": "kiln", "mod": "wildfold_herds", "version": "1", "side": "both", "api": null})).is_ok(), "one id, two kinds");
    type Change = fn(&mut serde_json::Value);
    let changes: [(&str, Change); 12] = [
        ("21 entries", |p| more(p, 17)),
        ("an empty list", |p| *p = serde_json::json!([])),
        ("null", |p| *p = serde_json::Value::Null),
        ("no list", |p| *p = "wildfold".into()),
        ("no version", |p| drop(p[1].as_object_mut().unwrap().remove("version"))),
        ("no api", |p| drop(p[1].as_object_mut().unwrap().remove("api"))),
        ("no side", |p| drop(p[1].as_object_mut().unwrap().remove("side"))),
        ("api of another type", |p| p[1]["api"] = 2.into()),
        ("a path for an id", |p| p[1]["mod"] = "../bear".into()),
        ("two lines in a version", |p| p[1]["version"] = "1\n2".into()),
        ("the main mod in other letter case", |p| p[0]["mod"] = "Wildfold".into()),
        ("the main mod of another kind", |p| p[0]["kind"] = "eml".into()),
    ];
    for (what, change) in changes {
        assert_eq!(with_parts(change), Err(Check::BadPayload), "{what}");
    }
}

// ------------------------------------------------------------------------------------------------ step 7's forms

fn checked(change: impl FnOnce(&mut serde_json::Value)) -> Result<Record, Check> {
    verify(&signed("record.json", change), &test_keys(), RECORD, None)
}

#[test]
fn a_field_the_client_does_not_know_is_ignored() {
    let record = checked(|p| {
        p["somethingNew"] = serde_json::json!({"a": [1, 2]});
        p["files"][0]["also"] = true.into();
        // Kiln's own mark is not the server's to set
        p["withdrawn"] = true.into();
    });
    assert_eq!(record.map(|r| (r.id, r.withdrawn)), Ok((RECORD.to_string(), false)));
}

#[test]
fn a_signed_record_can_name_a_ten_gib_file_but_no_larger() {
    let at = |n: u64| checked(|p| p["files"][0]["size"] = n.into()).map(|r| r.primary().size);
    assert_eq!(at(10_737_418_240), Ok(10_737_418_240));
    assert_eq!(at(10_737_418_241), Err(Check::BadPayload));
}

#[test]
fn a_signed_record_with_a_bad_value_is_a_bad_payload() {
    type Change = fn(&mut serde_json::Value);
    let changes: [(&str, Change); 19] = [
        ("no api field", |p| { p.as_object_mut().unwrap().remove("api"); }),
        ("no deps", |p| { p.as_object_mut().unwrap().remove("deps"); }),
        ("a dep without project", |p| { p["deps"][0].as_object_mut().unwrap().remove("project"); }),
        ("published as text", |p| p["published"] = "2026-12-18".into()),
        ("a bad id", |p| p["project"] = "prj_short".into()),
        ("a path for a slug", |p| p["slug"] = "../login".into()),
        ("no version", |p| p["version"] = "".into()),
        ("a version that turns the text around", |p| p["version"] = "1.0\u{202e}".into()),
        ("a path for a mod id", |p| p["mod"] = "../steady".into()),
        ("a path for a name", |p| p["files"][0]["name"] = "../../evil.kiln".into()),
        ("a device name", |p| p["files"][0]["name"] = "CON.zip".into()),
        ("another extension", |p| p["files"][0]["name"] = "lanterns.exe".into()),
        ("a key elsewhere", |p| p["files"][0]["key"] = format!("f/{}.zip", "b".repeat(64)).into()),
        ("a short sha256", |p| p["files"][0]["sha256"] = "abc".into()),
        ("a file beyond bounds", |p| p["files"][0]["size"] = (1u64 << 40).into()),
        ("no primary first", |p| p["files"][0]["role"] = "extra".into()),
        ("one name twice", |p| {
            let mut second = p["files"][0].clone();
            second["role"] = "extra".into();
            second["name"] = "Steady-Lanterns-1.4.0.KILN".into();
            p["files"].as_array_mut().unwrap().push(second);
        }),
        ("a link that is not https", |p| p["deps"][1]["url"] = "file:///etc/passwd".into()),
        ("a link with a user", |p| p["deps"][1]["url"] = "https://me@example.org/".into()),
    ];
    for (what, change) in changes {
        assert_eq!(checked(change), Err(Check::BadPayload), "{what}");
    }
}

#[test]
fn a_file_name_is_one_plain_name() {
    for good in ["a.kiln", "Mod Name (1.0).zip", "läterne.7z"] {
        assert!(plain_file_name(good), "{good}");
    }
    for bad in ["COM\u{b9}.zip", "conin$.zip", "aux .kiln", "a.zip\u{200b}", "\u{a0}a.zip", "a|b.zip", "a\u{85}.zip", "a.zip::$DATA", "", "a/b.zip", "a\\b.zip", "..", ".hidden.zip", "a.zip.", " a.zip", "a.zip ", "a:b.zip", "NUL", "com1.zip", "a\u{202e}piz.zip", "a\n.zip"] {
        assert!(!plain_file_name(bad), "{bad:?}");
    }
    assert!(!plain_file_name(&"a".repeat(300)));
}
