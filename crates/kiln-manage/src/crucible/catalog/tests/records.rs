//! Getting a version's record: the address, the checks, the taken-back list, what is kept, and `parts`.

use super::site::{ok, status};
use super::*;
use crate::crucible::catalog::record::{plain_file_name, verify};
use crate::crucible::catalog::{Record, Want};
use crate::manifest::ModKind;
use base64::Engine;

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
    assert_eq!(record.deps[1].url.as_deref(), Some("https://example.org/tallow-core"));
    assert!(record.holds_exactly(&[(ModKind::Kiln, "Steady-Lanterns")]));
    assert!(!record.holds_exactly(&[(ModKind::Eml, "steady-lanterns")]));
    assert!(!record.holds_exactly(&[(ModKind::Kiln, "steady-lanterns"), (ModKind::Kiln, "other")]));
    assert!(!record.holds_exactly(&[]));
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
    let api = format!("{FROSTDEV}/mod-versions/{WITHDRAWN}");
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
        for base in [FROSTDEV, NEXUS] {
            b.site.put(&format!("{base}/mod-versions/{WITHDRAWN}"), answer.clone());
        }
        assert_eq!(get(&b, WITHDRAWN, None, false), Err(untrusted(Check::Revoked)));
        assert_eq!(b.site.asked(&api), 0, "not asked for by name");
        assert_eq!(get(&b, WITHDRAWN, None, true).map(drop), expected);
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

const BEASTMASTER: &str = "mv_beastmasterpartsfixture234";

fn parts(name: &str) -> Vec<u8> {
    std::fs::read(fixtures_dir().join("parts").join(format!("{name}.json"))).unwrap()
}

#[test]
fn a_record_with_parts_holds_all_of_them() {
    let four = verify(&parts("parts-four"), &test_keys(), BEASTMASTER, None).unwrap();
    assert_eq!(
        four.mods(),
        [("emf", "beastmaster"), ("eml", "emf_beastmaster_bear"), ("eml", "emf_beastmaster_beasts"), ("eml", "emf_beastmaster_wilds")]
    );
    let list = four.parts.as_ref().unwrap();
    assert_eq!((list[0].api.as_deref(), list[2].version.as_str(), list[3].side.as_str()), (Some(">=0.2.60"), "", "server"));
    let found = [
        (ModKind::Eml, "emf_beastmaster_wilds"),
        (ModKind::Emf, "Beastmaster"),
        (ModKind::Eml, "EMF_Beastmaster_Bear"),
        (ModKind::Eml, "emf_beastmaster_beasts"),
    ];
    assert!(four.holds_exactly(&found));
    assert!(!four.holds_exactly(&found[..3]), "one fewer");
    assert!(!four.holds_exactly(&[found[0], found[1], found[2], (ModKind::Eml, "stranger")]), "one other");
    assert!(!four.holds_exactly(&[found[0], found[1], found[2], found[3], (ModKind::Eml, "stranger")]), "one more");
    assert!(!four.holds_exactly(&[found[0], found[1], found[2], found[2]]), "one twice");
    assert_eq!(verify(&parts("parts-twenty"), &test_keys(), BEASTMASTER, None).unwrap().mods().len(), 20);
    // what is kept reads back as it was
    let again: Record = serde_json::from_slice(&serde_json::to_vec(&four).unwrap()).unwrap();
    assert_eq!(again, four);
}

#[test]
fn parts_that_are_not_as_described_are_a_bad_payload() {
    let mut seen = 0;
    for entry in std::fs::read_dir(fixtures_dir().join("parts")).unwrap() {
        let file = entry.unwrap().file_name().into_string().unwrap();
        let Some(name) = file.strip_suffix(".json").filter(|n| n.starts_with("parts-fail-")) else { continue };
        assert_eq!(verify(&parts(name), &test_keys(), BEASTMASTER, None), Err(Check::BadPayload), "{name}");
        seen += 1;
    }
    assert_eq!(seen, 10);
}

// ------------------------------------------------------------------------------------------------ step 7's forms

/// `record.json`'s payload, changed and signed again with the test key.
pub(super) fn signed(change: impl FnOnce(&mut serde_json::Value)) -> Vec<u8> {
    let b64 = base64::engine::general_purpose::STANDARD;
    let mut env = json("record.json");
    let mut payload: serde_json::Value = serde_json::from_slice(&b64.decode(env["payload"].as_str().unwrap()).unwrap()).unwrap();
    change(&mut payload);
    // TEST-KEY.md: the seed of test key 1
    let seed = <sha2::Sha256 as sha2::Digest>::digest(b"kiln-nexus api-v1 fixtures: test key 1. It signs test data only.");
    let key = ring::signature::Ed25519KeyPair::from_seed_unchecked(seed.as_slice()).unwrap();
    let bytes = serde_json::to_vec(&payload).unwrap();
    env["signature"] = b64.encode(key.sign(&bytes).as_ref()).into();
    env["payload"] = b64.encode(bytes).into();
    env.to_string().into_bytes()
}

fn checked(change: impl FnOnce(&mut serde_json::Value)) -> Result<Record, Check> {
    verify(&signed(change), &test_keys(), RECORD, None)
}

#[test]
fn a_field_the_client_does_not_know_is_ignored() {
    let record = checked(|p| {
        p["somethingNew"] = serde_json::json!({"a": [1, 2]});
        p["files"][0]["also"] = true.into();
    });
    assert_eq!(record.unwrap().id, RECORD);
}

#[test]
fn a_signed_record_with_a_bad_value_is_a_bad_payload() {
    type Change = fn(&mut serde_json::Value);
    let changes: [(&str, Change); 16] = [
        ("no api field", |p| { p.as_object_mut().unwrap().remove("api"); }),
        ("no deps", |p| { p.as_object_mut().unwrap().remove("deps"); }),
        ("a dep without project", |p| { p["deps"][0].as_object_mut().unwrap().remove("project"); }),
        ("published as text", |p| p["published"] = "2026-12-18".into()),
        ("a bad id", |p| p["project"] = "prj_short".into()),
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
    for bad in ["", "a/b.zip", "a\\b.zip", "..", ".hidden.zip", "a.zip.", " a.zip", "a.zip ", "a:b.zip", "NUL", "com1.zip", "a\u{202e}piz.zip", "a\n.zip"] {
        assert!(!plain_file_name(bad), "{bad:?}");
    }
    assert!(!plain_file_name(&"a".repeat(300)));
}
