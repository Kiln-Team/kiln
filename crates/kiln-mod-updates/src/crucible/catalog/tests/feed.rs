//! Checking the feed over the fake site: the 10 minutes, `ETag` and `304`, age, `seq`, split feeds, the disk, and what a
//! caller is told when something was not checked.

use super::site::{Answer, ok, status, with_header};
use super::*;
use crate::crucible::catalog::{Feed, RevokedWhy};

/// Past the 10 minutes in which the site is not asked again.
const LATER: i64 = 11 * MINUTE;

fn feed_requests(b: &Bench) -> usize {
    b.site.asked(FEED_URL)
}

fn serve(b: &Bench, name: &str) {
    b.site.put(FEED_URL, with_header(200, "ETag", "\"other\"", fixture(name)));
}

fn check(b: &Bench) -> Result<u64, Failure> {
    b.client().check_feed().map(|f| f.seq)
}

fn kept_seq(b: &Bench) -> Option<u64> {
    b.client().kept_feed().map(|f| f.seq)
}

const DAY: i64 = 24 * HOUR;
/// "Couldn't check": nobody asked, or not for this.
const NOT_CHECKED: Failure = Failure::Unavailable(Unavailable::NotChecked);

/// `feed.json` with this `seq` and `generated`.
fn feed_of(seq: u64, generated: i64) -> Vec<u8> {
    signed("feed.json", |p| {
        p["seq"] = seq.into();
        p["generated"] = generated.into();
    })
}

fn state(b: &Bench) -> serde_json::Value {
    serde_json::from_slice(&std::fs::read(b.cache("feed-state.json")).unwrap()).unwrap()
}

fn why(feed: &Feed, project: &str, mv: &str) -> Option<RevokedWhy> {
    feed.revoked(project, mv).unwrap().map(|r| r.why())
}

#[test]
fn a_checked_feed_is_kept_and_the_site_asked_at_most_once_in_10_minutes() {
    let b = Bench::new("feed-kept");
    b.open_site_with_feed();
    assert_eq!(kept_seq(&b), None);
    let feed = b.client().check_feed().unwrap();
    assert_eq!((feed.seq, feed.generated, feed.checked, feed.projects.len()), (4182, NOW - HOUR, NOW, 18));
    let release = feed.project(PROJECT).unwrap().unwrap().release.clone().unwrap();
    assert_eq!(release.mv, RECORD);
    assert_eq!(feed.newest(PROJECT).unwrap(), Some(&release));
    assert_eq!(feed.by_identity("kiln", "Steady-Lanterns").unwrap().iter().map(|p| p.p.as_str()).collect::<Vec<_>>(), [PROJECT]);
    let by_file = |kind: &str, id: &str, sha: &str| feed.by_file(kind, id, sha).unwrap().map(|(p, e)| (p.p.clone(), e.mv.clone()));
    assert_eq!(by_file("kiln", "Steady-Lanterns", &release.sha[0]), Some((PROJECT.to_string(), RECORD.to_string())));
    assert_eq!(by_file("kiln", "cinder-library", &release.sha[0]), None, "the file of a mod it is not");
    assert_eq!(by_file("kiln", "steady-lanterns", &"0".repeat(64)), None);
    assert_eq!(why(&feed, PROJECT, QUARANTINED), Some(RevokedWhy::Harmful));
    assert_eq!(why(&feed, PROJECT, WITHDRAWN), Some(RevokedWhy::Withdrawn));
    assert_eq!(why(&feed, PROJECT, RECORD), None);
    let first = b.site.seen().into_iter().find(|s| s.url == FEED_URL).unwrap();
    assert_eq!(first.header("If-None-Match"), None);

    b.advance(9 * MINUTE);
    b.site.forget();
    assert_eq!(b.client().check_feed().unwrap(), feed);
    assert_eq!(b.site.urls(), Vec::<String>::new());

    b.advance(2 * MINUTE);
    b.site.put(FEED_URL, status(304));
    let again = b.client().check_feed().unwrap();
    assert_eq!(again.checked, NOW + 11 * MINUTE);
    assert_eq!(b.site.seen().last().unwrap().header("If-None-Match"), Some("\"f4182\""));
    assert_eq!(b.client().kept_feed(), Some(again));
}

#[test]
fn the_list_says_which_authors_want_their_mods_in_no_pack_and_nothing_is_made_of_other_words() {
    let b = Bench::new("feed-packs");
    b.open_site_with_feed();
    let feed = b.client().check_feed().unwrap();
    assert_eq!(feed.projects.iter().filter(|p| p.no_packs).count(), 1, "the contract's list names one");
    for value in ["all", "NONE", "", "no"].map(serde_json::Value::from).into_iter().chain([5.into(), serde_json::Value::Null, serde_json::json!({ "none": 1 }), serde_json::json!(["none"])]) {
        let b = Bench::new("feed-packs-odd");
        b.open_site();
        b.site.put(FEED_URL, ok(signed("feed.json", |p| {
            for project in p["projects"].as_array_mut().unwrap() {
                project["packs"] = value.clone();
            }
        })));
        let feed = b.client().check_feed().unwrap_or_else(|e| panic!("{value}: {e:?}"));
        assert_eq!((feed.projects.len(), feed.projects.iter().filter(|p| p.no_packs).count()), (18, 0), "{value}");
    }
}

#[test]
fn a_bad_feed_is_refused_and_the_good_one_stays() {
    for (name, why) in [
        ("feed-fail-lower-seq.json", Check::LowerSeq),
        ("feed-fail-same-seq.json", Check::LowerSeq),
        ("feed-fail-bad-signature.json", Check::BadSignature),
        ("feed-fail-wrong-kind.json", Check::WrongKind),
        ("feed-fail-record-relabelled.json", Check::WrongFormat),
        ("feed-fail-shard-as-feed.json", Check::WrongFormat),
    ] {
        let b = Bench::new("feed-bad");
        b.open_site_with_feed();
        assert_eq!(check(&b), Ok(4182));
        b.advance(LATER);
        serve(&b, name);
        assert_eq!(check(&b), Err(untrusted(why)), "{name}");
        assert_eq!(kept_seq(&b), Some(4182));
        // and the failure stands for the rest of the 10 minutes
        b.advance(MINUTE);
        b.site.forget();
        assert_eq!(check(&b), Err(untrusted(why)), "{name}");
        assert_eq!(b.site.urls(), Vec::<String>::new());
    }
    let b = Bench::new("feed-stale");
    b.open_site();
    serve(&b, "feed-fail-stale.json");
    assert_eq!(check(&b), Err(untrusted(Check::Stale)));
    assert_eq!(kept_seq(&b), None);
}

#[test]
fn a_feed_older_than_48_hours_is_a_failed_check_however_it_is_learned() {
    let b = Bench::new("feed-old");
    b.open_site_with_feed();
    assert_eq!(check(&b), Ok(4182));
    // signed an hour before the fixtures' clock: 48 hours end 47 hours after it
    b.advance(47 * HOUR - MINUTE);
    b.site.put(FEED_URL, status(304));
    assert_eq!(check(&b), Ok(4182));
    b.advance(2 * MINUTE);
    assert_eq!(check(&b), Err(untrusted(Check::Stale)), "the kept one, inside the 10 minutes");
    b.advance(LATER);
    assert_eq!(check(&b), Err(untrusted(Check::Stale)), "the same one, unchanged on the site");
    assert_eq!(feed_requests(&b), 3);
}

#[test]
fn a_304_without_a_kept_feed_is_no_check() {
    let b = Bench::new("feed-304");
    b.open_site();
    b.site.put(FEED_URL, status(304));
    assert_eq!(check(&b), Err(unavailable(Unavailable::BadAnswer)));
}

#[test]
fn no_answer_is_not_held_against_the_10_minutes_but_an_error_answer_is() {
    for gone in [Answer::Down, Answer::Slow] {
        let b = Bench::new("feed-offline");
        b.open_site_with_feed();
        b.site.first(FEED_URL, gone);
        assert_eq!(check(&b), Err(unavailable(Unavailable::Offline)));
        assert_eq!(check(&b), Ok(4182));
    }
    for (code, failure) in [
        (500, unavailable(Unavailable::Server(500))),
        (401, unavailable(Unavailable::Closed(401))),
        (404, unavailable(Unavailable::Closed(404))),
        (410, unavailable(Unavailable::BadAnswer)),
    ] {
        let b = Bench::new("feed-status");
        b.open_site_with_feed();
        b.site.first(FEED_URL, status(code));
        assert_eq!(check(&b), Err(failure.clone()), "{code}");
        assert_eq!(check(&b), Err(failure), "{code}");
        assert_eq!(feed_requests(&b), 1);
        b.advance(LATER);
        assert_eq!(check(&b), Ok(4182));
    }
}

#[test]
fn a_wait_the_feed_asks_for_is_obeyed() {
    let b = Bench::new("feed-wait");
    b.open_site_with_feed();
    b.site.first(FEED_URL, with_header(429, "Retry-After", "1200", ""));
    assert_eq!(check(&b), Err(unavailable(Unavailable::Wait(1200))));
    b.advance(5 * MINUTE);
    assert_eq!(check(&b), Err(unavailable(Unavailable::Wait(900))), "what is left of it");
    b.advance(LATER - 5 * MINUTE);
    b.site.forget();
    assert_eq!(check(&b), Err(unavailable(Unavailable::Wait(540))));
    assert!(!b.site.urls().iter().any(|u| u.starts_with("https://cdn.")), "{:?}", b.site.urls());

    // a shorter one does not shorten the 10 minutes
    let b = Bench::new("feed-short-wait");
    b.open_site_with_feed();
    b.site.first(FEED_URL, with_header(429, "Retry-After", "5", ""));
    assert_eq!(check(&b), Err(unavailable(Unavailable::Wait(600))));
    b.advance(MINUTE);
    assert_eq!(check(&b), Err(unavailable(Unavailable::Wait(540))));
    assert_eq!(feed_requests(&b), 1);
}

#[test]
fn a_hostile_feed_is_refused() {
    let deep = format!("{}{}", "[".repeat(100_000), "]".repeat(100_000));
    let cases = [
        (deep.clone().into_bytes(), untrusted(Check::BadEnvelope)),
        (br#"{"format":2,"kind":"signed-feed"}"#.to_vec(), untrusted(Check::BadEnvelope)),
        (vec![b'x'; 5 * 1024 * 1024], unavailable(Unavailable::BadAnswer)),
    ];
    for (body, failure) in cases {
        let b = Bench::new("feed-hostile");
        b.open_site();
        b.site.put(FEED_URL, ok(body));
        assert_eq!(check(&b), Err(failure));
    }
}

#[test]
fn a_broken_kept_file_is_thrown_away_and_the_highest_seq_still_counts() {
    let b = Bench::new("feed-broken");
    b.open_site_with_feed();
    assert_eq!(check(&b), Ok(4182));
    std::fs::write(b.cache("feed.json"), "{ half a").unwrap();
    assert_eq!(kept_seq(&b), None);
    assert!(!b.cache("feed.json").exists());
    b.advance(LATER);
    serve(&b, "feed-fail-lower-seq.json");
    assert_eq!(check(&b), Err(untrusted(Check::LowerSeq)));
    b.advance(LATER);
    serve(&b, "feed.json");
    assert_eq!(check(&b), Ok(4182));
    assert_eq!(b.site.seen().last().unwrap().header("If-None-Match"), None, "nothing kept, so no ETag is sent");

    std::fs::write(b.cache("feed-state.json"), "\0\0\0").unwrap();
    assert_eq!(kept_seq(&b), None);
    assert_eq!(check(&b), Ok(4182));

    // a kept file that no longer passes its checks is not believed
    std::fs::write(b.cache("feed.json"), fixture("feed-fail-bad-signature.json")).unwrap();
    assert_eq!(kept_seq(&b), None);
}

#[test]
fn a_split_feed_is_fetched_whole_and_unchanged_shards_come_from_the_cache() {
    let b = Bench::new("split");
    b.serve_split();
    let feed = b.client().check_feed().unwrap();
    assert_eq!(feed.seq, 4190);
    assert_eq!(b.site.urls(), [format!("{NEXUS}/"), FEED_URL.to_string(), shard_url("0f"), shard_url("72"), shard_url("a9"), shard_url("b5")]);
    assert_eq!(feed.newest(PROJECT).unwrap().unwrap().mv, RECORD);
    assert!(feed.project(LIBRARY).unwrap().is_some());
    assert!(feed.revoked.iter().any(|r| r.mv == QUARANTINED));
    assert_eq!(feed.by_file("kiln", "steady-lanterns", &"0".repeat(64)), Ok(None), "every shard is here");
    // no shard is listed for it: the feed holds nothing of it
    assert_eq!(feed.newest("prj_ipveuec6kkdykeljtkhqddd3ab"), Ok(None));
    assert_eq!(b.client().kept_feed(), Some(feed.clone()));

    // a shard the disk lost: what is in it is "couldn't check", never "nothing new" or "nothing wrong"
    std::fs::remove_file(b.cache("shards/a9.json")).unwrap();
    let lost = b.client().kept_feed().unwrap();
    assert_eq!(lost.project(LIBRARY), Err(NOT_CHECKED));
    assert_eq!(lost.newest(LIBRARY), Err(NOT_CHECKED));
    assert_eq!(lost.revoked(LIBRARY, LIBRARY_RECORD), Err(NOT_CHECKED));
    assert_eq!(lost.by_file("kiln", "steady-lanterns", &"0".repeat(64)), Err(NOT_CHECKED));
    assert_eq!(lost.by_identity("kiln", "cinder-library"), Err(NOT_CHECKED));
    assert_eq!(b.client().last_check().unwrap().newest(LIBRARY), Err(NOT_CHECKED), "nor from the last check");
    // and inside the 10 minutes it is fetched again against the kept index
    b.site.forget();
    b.advance(MINUTE);
    let feed = b.client().check_feed().unwrap();
    assert_eq!(b.site.urls(), [shard_url("a9")]);
    assert!(feed.project(LIBRARY).unwrap().is_some() && feed.project(PROJECT).unwrap().is_some());

    // the index unchanged: the shards held are not fetched again
    b.advance(LATER);
    b.site.forget();
    b.site.put(FEED_URL, status(304));
    assert_eq!(b.client().check_feed().unwrap().projects, feed.projects);
    assert_eq!(b.site.urls(), [format!("{NEXUS}/"), FEED_URL.to_string()]);
}

#[test]
fn a_shard_that_is_missing_or_wrong_fails_the_whole_check_and_keeps_what_was_there() {
    let longer = [fixture("feed-split-a9.json"), vec![b' '; 10]].concat();
    for (answer, failure) in [
        (status(404), unavailable(Unavailable::Closed(404))),
        (status(500), unavailable(Unavailable::Server(500))),
        (Answer::Down, unavailable(Unavailable::Offline)),
        (ok(fixture("feed-split-fail-old-shard.json")), untrusted(Check::ShardMismatch)),
        (ok(fixture("feed-split-72.json")), untrusted(Check::ShardMismatch)),
        (ok(longer), untrusted(Check::ShardMismatch)),
        (ok(fixture("feed.json")), untrusted(Check::ShardMismatch)),
        (ok("not a shard"), untrusted(Check::BadEnvelope)),
    ] {
        let b = Bench::new("split-bad");
        b.open_site_with_feed();
        assert_eq!(check(&b), Ok(4182));
        b.advance(LATER);
        b.serve_split();
        b.site.put(&shard_url("a9"), answer);
        assert_eq!(check(&b), Err(failure));
        let kept = b.client().kept_feed().unwrap();
        assert_eq!((kept.seq, kept.projects.len()), (4182, 18));
        assert!(std::fs::read_dir(b.cache("shards")).map_or(true, |mut d| d.next().is_none()), "no shard of a failed check is kept");
    }
}

/// The requests of a check are the same whatever is installed: the feed's address and every shard's, with no id of
/// anything.
#[test]
fn the_requests_say_nothing_about_the_player() {
    let b = Bench::new("feed-privacy");
    b.serve_split();
    b.client().check_feed().unwrap();
    b.advance(LATER);
    b.client().check_feed().unwrap();
    let fixed = [format!("{NEXUS}/"), FEED_URL.to_string(), shard_url("0f"), shard_url("72"), shard_url("a9"), shard_url("b5")];
    for s in b.site.seen() {
        assert!(fixed.contains(&s.url), "{}", s.url);
        assert_eq!(s.body_len, 0);
        for (name, value) in &s.headers {
            assert!(["accept", "user-agent", "if-none-match"].contains(&name.to_ascii_lowercase().as_str()), "{name}: {value}");
        }
    }
}

// ------------------------------------------------------------------------------------------------ the kept `seq`

#[test]
fn a_damaged_note_of_the_seq_does_not_keep_every_later_feed_out() {
    let b = Bench::new("seq-damaged");
    b.open_site_with_feed();
    assert_eq!(check(&b), Ok(4182));
    let mut note = state(&b);
    note["seq"] = u64::MAX.into();
    std::fs::write(b.cache("feed-state.json"), note.to_string()).unwrap();
    b.advance(LATER);
    serve(&b, "feed-fail-lower-seq.json");
    assert_eq!(check(&b), Err(untrusted(Check::LowerSeq)), "the kept feed itself says which one is lower");
    b.advance(LATER);
    serve(&b, "feed.json");
    assert_eq!(check(&b), Ok(4182));
}

#[test]
fn without_the_note_the_kept_feed_still_keeps_an_older_one_out() {
    for broken in ["", "\0\0\0", "[]", r#"{"seq":"4182"}"#] {
        let b = Bench::new("seq-lost");
        b.open_site_with_feed();
        assert_eq!(check(&b), Ok(4182));
        std::fs::write(b.cache("feed-state.json"), broken).unwrap();
        serve(&b, "feed-fail-lower-seq.json");
        assert_eq!(check(&b), Err(untrusted(Check::LowerSeq)), "{broken:?}");
    }
}

#[test]
fn one_feed_from_the_future_does_not_lock_the_launcher_out() {
    // a server whose date was wrong once signs with a `seq` from its clock
    let future = NOW + 400 * DAY;
    let b = Bench::new("seq-future");
    b.open_site();
    b.site.put(FEED_URL, ok(feed_of(future as u64, future)));
    assert_eq!(check(&b), Ok(future as u64));
    b.advance(LATER);
    b.site.put(FEED_URL, ok(feed_of(NOW as u64, NOW)));
    assert_eq!(check(&b), Ok(NOW as u64));
    // the same with only the note of it left
    b.advance(LATER);
    std::fs::write(b.cache("feed-state.json"), serde_json::json!({"seq": future, "generated": future, "etag": null, "checked": NOW, "asked": 0, "failed": null}).to_string()).unwrap();
    std::fs::remove_file(b.cache("feed.json")).unwrap();
    assert_eq!(check(&b), Ok(NOW as u64));
    // a day ahead is a clock that is a little off, and counts
    b.advance(LATER);
    b.site.put(FEED_URL, ok(feed_of(NOW as u64 + 9, NOW + DAY)));
    assert_eq!(check(&b), Ok(NOW as u64 + 9));
    b.advance(LATER);
    b.site.put(FEED_URL, ok(feed_of(NOW as u64 + 8, NOW + HOUR)));
    assert_eq!(check(&b), Err(untrusted(Check::LowerSeq)));
}

#[test]
fn a_seq_is_compared_exactly_beyond_2_to_the_53() {
    let big = 1u64 << 53;
    let b = Bench::new("seq-big");
    b.open_site();
    b.site.put(FEED_URL, ok(feed_of(big + 1, NOW)));
    assert_eq!(check(&b), Ok(big + 1));
    b.advance(LATER);
    b.site.put(FEED_URL, ok(feed_of(big, NOW)));
    assert_eq!(check(&b), Err(untrusted(Check::LowerSeq)));
    for odd in [serde_json::json!(-1), serde_json::json!(4182.5), serde_json::json!(1e300), serde_json::json!("4182"), serde_json::Value::Null] {
        let b = Bench::new("seq-odd");
        b.open_site();
        b.site.put(FEED_URL, ok(signed("feed.json", |p| p["seq"] = odd.clone())));
        assert_eq!(check(&b), Err(untrusted(Check::BadPayload)), "{odd}");
    }
}

// ------------------------------------------------------------------------------------------------ not checked

#[test]
fn an_old_check_is_couldnt_check_and_its_warnings_stay() {
    let b = Bench::new("last-check");
    b.open_site_with_feed();
    assert_eq!(b.client().last_check(), Err(NOT_CHECKED), "never checked");
    assert_eq!(b.client().known_revoked(), []);
    let feed = b.client().check_feed().unwrap();
    b.site.forget();
    b.advance(DAY);
    assert_eq!(b.client().last_check(), Ok(feed.clone()));
    b.advance(1);
    assert_eq!(b.client().last_check(), Err(NOT_CHECKED));
    b.advance(30 * DAY);
    assert_eq!(b.client().last_check(), Err(NOT_CHECKED));
    assert_eq!(b.client().known_revoked(), feed.revoked);
    // the PC's clock went back behind the check: its age is not known
    b.clock.store(NOW - HOUR, Ordering::SeqCst);
    assert_eq!(b.client().last_check(), Err(NOT_CHECKED));
    assert_eq!(b.site.urls(), Vec::<String>::new());

    // checked today, of a feed that is over 48 hours old by now
    let b = Bench::new("last-check-stale");
    b.open_site();
    b.site.put(FEED_URL, ok(feed_of(5000, NOW - 47 * HOUR)));
    assert_eq!(check(&b), Ok(5000));
    b.advance(2 * HOUR);
    assert_eq!(b.client().last_check(), Err(NOT_CHECKED));
}

#[test]
fn a_pc_whose_clock_is_far_ahead_is_told_couldnt_check() {
    let b = Bench::new("clock-ahead");
    b.open_site_with_feed();
    b.advance(3 * DAY);
    assert_eq!(check(&b), Err(untrusted(Check::Stale)));
    let said = crate::Error::from(untrusted(Check::Stale)).message;
    assert!(said.starts_with("Couldn't check") && said.contains("date"), "{said}");
    // set right again, it checks (the 10 minutes ended with the change)
    b.clock.store(NOW, Ordering::SeqCst);
    assert_eq!(check(&b), Ok(4182));
}

/// Only a plain `true` is the label; anything else never makes the list unreadable.
#[test]
fn the_adult_label_of_the_list() {
    let b = Bench::new("feed-adult-contract");
    b.open_site_with_feed();
    let labeled = b.client().check_feed().unwrap().projects.into_iter().filter(|p| p.adult).count();
    assert_eq!(labeled, 2, "the contract's list names two");
    for (value, labeled) in [(serde_json::json!(true), 1), (serde_json::json!(false), 0), (serde_json::json!("yes"), 0), (serde_json::Value::Null, 0)] {
        let b = Bench::new("feed-adult");
        b.open_site();
        b.site.put(FEED_URL, ok(signed("feed.json", |p| {
            for project in p["projects"].as_array_mut().unwrap() {
                project.as_object_mut().unwrap().remove("adult");
            }
            p["projects"][0]["adult"] = value.clone();
        })));
        let feed = b.client().check_feed().unwrap_or_else(|e| panic!("{value}: {e:?}"));
        assert_eq!((feed.projects.len(), feed.projects.iter().filter(|p| p.adult).count()), (18, labeled), "{value}");
    }
}

/// The list moves to another address (the index names it): the other one's tag says nothing there.
#[test]
fn an_etag_goes_back_only_to_the_address_that_gave_it() {
    let b = Bench::new("etag-address");
    b.open_site_with_feed();
    assert_eq!(check(&b), Ok(4182));
    let mut ix = json("index.json");
    let moved = "https://kiln.nexus/api/v1/feed";
    ix["feed"] = moved.into();
    b.site.put(&format!("{NEXUS}/"), ok(ix.to_string()));
    b.site.put(moved, with_header(200, "ETag", "\"f4182\"", fixture("feed.json")));
    for tag in [None, Some("\"f4182\"")] {
        b.advance(LATER);
        assert_eq!(check(&b), Ok(4182));
        let asked = b.site.seen().pop().unwrap();
        assert_eq!((asked.url.as_str(), asked.header("If-None-Match")), (moved, tag));
    }
}

#[test]
fn an_etag_that_is_none_is_not_sent_back() {
    for tag in ["", "f4182", "\"", "\"\u{1}\"", &format!("\"{}\"", "x".repeat(300))] {
        let b = Bench::new("etag");
        b.open_site();
        b.site.put(FEED_URL, with_header(200, "ETag", tag, fixture("feed.json")));
        assert_eq!(check(&b), Ok(4182), "{tag:?}");
        b.advance(LATER);
        assert_eq!(check(&b), Ok(4182), "{tag:?}");
        assert_eq!(b.site.seen().last().unwrap().header("If-None-Match"), None, "{tag:?}");
    }
}
