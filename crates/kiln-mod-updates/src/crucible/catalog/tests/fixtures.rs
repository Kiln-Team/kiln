//! Every signed fixture of the contract (its 5.5), offered as the table says, with the outcome the table says.

use super::*;
use crate::crucible::catalog::feed::{Head, verify_head, verify_shard};
use crate::crucible::catalog::record::{check_revoked, verify};
use crate::crucible::catalog::Feed;

#[derive(Debug, Clone, Copy)]
enum Offered {
    /// (id, the project installed for, asked for exactly this version)
    Record(&'static str, Option<&'static str>, bool),
    Feed,
    Shard(&'static str),
}

/// (file, offered as, whether `feed.json` was accepted before, the reason name or "ok")
const TABLE: &[(&str, Offered, bool, &str)] = &[
    ("record.json", Offered::Record(RECORD, None, false), false, "ok"),
    ("record.json", Offered::Record(RECORD, Some(PROJECT), false), true, "ok"),
    ("record-library.json", Offered::Record(LIBRARY_RECORD, None, false), false, "ok"),
    ("feed.json", Offered::Feed, false, "ok"),
    ("feed.json", Offered::Feed, true, "ok"),
    ("feed-optional.json", Offered::Feed, false, "ok"),
    ("feed-optional-rev.json", Offered::Feed, false, "ok"),
    ("feed-split-index.json", Offered::Feed, false, "ok"),
    ("feed-split-0f.json", Offered::Shard("0f"), false, "ok"),
    ("feed-split-72.json", Offered::Shard("72"), false, "ok"),
    ("feed-split-a9.json", Offered::Shard("a9"), false, "ok"),
    ("feed-split-b5.json", Offered::Shard("b5"), false, "ok"),
    ("record-fail-bad-signature.json", Offered::Record(RECORD, None, false), false, "bad-signature"),
    ("record-fail-wrong-kind.json", Offered::Record(RECORD, None, false), false, "wrong-kind"),
    ("record-fail-other-id.json", Offered::Record(RECORD, None, false), false, "other-id"),
    ("record-fail-feed-relabelled.json", Offered::Record(RECORD, None, false), false, "wrong-format"),
    ("record-fail-pack-relabelled.json", Offered::Record(RECORD, None, false), false, "wrong-format"),
    ("record-fail-other-project.json", Offered::Record(LIBRARY_RECORD, Some(PROJECT), false), false, "other-project"),
    ("record-fail-revoked.json", Offered::Record(QUARANTINED, None, false), true, "revoked"),
    ("record-fail-revoked.json", Offered::Record(QUARANTINED, None, true), true, "revoked"),
    ("record-withdrawn.json", Offered::Record(WITHDRAWN, None, false), true, "revoked"),
    ("record-withdrawn.json", Offered::Record(WITHDRAWN, None, true), true, "ok"),
    ("record-fail-envelope-format.json", Offered::Record(RECORD, None, false), false, "bad-envelope"),
    ("record-fail-no-files.json", Offered::Record(RECORD, None, false), false, "bad-payload"),
    ("record-fail-unknown-key.json", Offered::Record(RECORD, None, false), false, "unknown-key"),
    ("record-fail-alg-case.json", Offered::Record(RECORD, None, false), false, "bad-alg"),
    ("record-parts.json", Offered::Record(PARTS_RECORD, None, false), false, "ok"),
    ("record-optional.json", Offered::Record(OPTIONAL_RECORD, None, false), false, "ok"),
    ("record-optional-rev.json", Offered::Record(OPTIONAL_RECORD, None, false), false, "ok"),
    ("record-fail-parts-one.json", Offered::Record(PARTS_RECORD, None, false), false, "bad-payload"),
    ("record-fail-parts-twice.json", Offered::Record(PARTS_RECORD, None, false), false, "bad-payload"),
    ("record-fail-parts-main.json", Offered::Record(PARTS_RECORD, None, false), false, "bad-payload"),
    ("feed-fail-bad-signature.json", Offered::Feed, false, "bad-signature"),
    ("feed-fail-wrong-kind.json", Offered::Feed, false, "wrong-kind"),
    ("feed-fail-record-relabelled.json", Offered::Feed, false, "wrong-format"),
    ("feed-fail-index-relabelled.json", Offered::Feed, false, "wrong-format"),
    ("feed-fail-shard-as-feed.json", Offered::Feed, false, "wrong-format"),
    ("feed-fail-lower-seq.json", Offered::Feed, true, "lower-seq"),
    ("feed-fail-same-seq.json", Offered::Feed, true, "lower-seq"),
    ("feed-fail-stale.json", Offered::Feed, false, "stale"),
    ("feed-split-fail-old-shard.json", Offered::Shard("72"), false, "shard-mismatch"),
    ("feed-split-a9.json", Offered::Shard("72"), false, "shard-mismatch"),
    ("feed.json", Offered::Shard("72"), false, "wrong-format"),
    ("feed-split-index.json", Offered::Shard("72"), false, "wrong-kind"),
];

/// `feed.json`, accepted by a client.
fn kept_feed() -> Feed {
    let b = Bench::new("table");
    b.open_site_with_feed();
    b.client().check_feed().unwrap()
}

fn offer(file: &str, offered: Offered, kept: &Feed, with_kept: bool) -> Result<(), Check> {
    let bytes = fixture(file);
    let keys = test_keys();
    match offered {
        Offered::Record(id, project, exact) => {
            let record = verify(&bytes, &keys, id, project)?;
            if with_kept {
                match check_revoked(&record, kept, exact) {
                    Err(Failure::Untrusted(c)) => return Err(c),
                    other => drop(other.unwrap()),
                }
            }
            Ok(())
        }
        Offered::Feed => verify_head(&bytes, &keys, with_kept.then_some((kept.seq, kept.generated)), NOW).map(drop),
        Offered::Shard(n) => {
            let Ok(Head::Split { seq, generated, shards }) = verify_head(&fixture("feed-split-index.json"), &keys, None, NOW) else { panic!("the split index") };
            let of = shards.iter().find(|s| s.n == n).unwrap();
            verify_shard(&bytes, &keys, of, seq, generated).map(drop)
        }
    }
}

#[test]
fn every_signed_fixture_has_its_outcome() {
    let kept = kept_feed();
    assert_eq!((kept.seq, kept.generated), (4182, 1_797_678_000_000));
    let wrong: Vec<String> = TABLE
        .iter()
        .filter_map(|&(file, offered, with_kept, expected)| {
            let got = offer(file, offered, &kept, with_kept).map_or_else(Check::name, |()| "ok");
            (got != expected).then(|| format!("{file} as {offered:?}: {got}, not {expected}"))
        })
        .collect();
    assert!(wrong.is_empty(), "{wrong:#?}");
}

#[test]
fn the_table_names_every_signed_fixture() {
    let missing: Vec<String> = std::fs::read_dir(fixtures_dir().join("api-v1"))
        .unwrap()
        .filter_map(|e| e.unwrap().file_name().into_string().ok())
        .filter(|n| n.starts_with("record") || n.starts_with("feed"))
        .filter(|n| !TABLE.iter().any(|row| row.0 == n))
        .collect();
    assert!(missing.is_empty(), "not in the table: {missing:?}");
}

/// The same files against what a build ships with: no catalog key yet, so nothing is accepted, and nothing is "up to
/// date".
#[test]
fn a_shipped_build_accepts_none_of_them_yet() {
    let keys = crate::crucible::catalog::keys::production();
    for &(file, offered, _, _) in TABLE {
        let bytes = fixture(file);
        let got = match offered {
            Offered::Record(id, project, _) => verify(&bytes, &keys, id, project).map(drop),
            Offered::Feed => verify_head(&bytes, &keys, None, NOW).map(drop),
            Offered::Shard(_) => continue,
        };
        assert!(
            matches!(got, Err(Check::UnknownKey | Check::BadEnvelope | Check::BadAlg)),
            "{file}: {got:?}"
        );
    }
}
