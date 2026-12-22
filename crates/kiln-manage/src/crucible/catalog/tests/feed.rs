//! Checking the feed over the fake site: the 10 minutes, `ETag` and `304`, age, `seq`, split feeds and the disk.

use super::site::{Answer, ok, status, with_header};
use super::*;
use crate::crucible::catalog::{Need, RevokedWhy};

/// Past the 10 minutes in which the site is not asked again.
const LATER: i64 = 11 * MINUTE;

fn feed_requests(b: &Bench) -> usize {
    b.site.asked(FEED_URL)
}

fn serve(b: &Bench, name: &str) {
    b.site.put(FEED_URL, with_header(200, "ETag", "\"other\"", fixture(name)));
}

fn check(b: &Bench) -> Result<u64, Failure> {
    b.client().check_feed(Need::All).map(|f| f.seq)
}

fn kept_seq(b: &Bench) -> Option<u64> {
    b.client().kept_feed().map(|f| f.seq)
}

#[test]
fn a_checked_feed_is_kept_and_the_site_asked_at_most_once_in_10_minutes() {
    let b = Bench::new("feed-kept");
    b.open_site_with_feed();
    assert_eq!(kept_seq(&b), None);
    let feed = b.client().check_feed(Need::All).unwrap();
    assert_eq!((feed.seq, feed.generated, feed.checked, feed.projects.len()), (4182, NOW - HOUR, NOW, 18));
    assert!(feed.covers(PROJECT));
    assert_eq!(feed.project(PROJECT).unwrap().release.as_ref().unwrap().mv, RECORD);
    assert_eq!(feed.newest(PROJECT).unwrap().v, "1.4.0");
    assert_eq!(feed.by_identity("kiln", "Steady-Lanterns").map(|p| p.p.as_str()).collect::<Vec<_>>(), [PROJECT]);
    let sha = feed.project(PROJECT).unwrap().release.as_ref().unwrap().sha[0].clone();
    assert_eq!(feed.by_sha(&sha).unwrap().0.p, PROJECT);
    assert_eq!(feed.revoked(QUARANTINED).unwrap().why(), RevokedWhy::Quarantined);
    assert_eq!(feed.revoked(WITHDRAWN).unwrap().why(), RevokedWhy::Withdrawn);
    let first = b.site.seen().into_iter().find(|s| s.url == FEED_URL).unwrap();
    assert_eq!(first.header("If-None-Match"), None);

    b.advance(9 * MINUTE);
    b.site.forget();
    assert_eq!(b.client().check_feed(Need::All).unwrap(), feed);
    assert_eq!(b.site.urls(), Vec::<String>::new());

    b.advance(2 * MINUTE);
    b.site.put(FEED_URL, status(304));
    let again = b.client().check_feed(Need::All).unwrap();
    assert_eq!(again.checked, NOW + 11 * MINUTE);
    assert_eq!(b.site.seen().last().unwrap().header("If-None-Match"), Some("\"f4182\""));
    assert_eq!(b.client().kept_feed(), Some(again));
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
    b.advance(LATER);
    b.site.forget();
    assert_eq!(check(&b), Err(unavailable(Unavailable::Wait(540))));
    assert!(!b.site.urls().iter().any(|u| u.starts_with("https://cdn.")), "{:?}", b.site.urls());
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
fn a_split_feed_fetches_only_the_shards_asked_for() {
    let b = Bench::new("split");
    b.serve_split();
    let ours = [PROJECT.to_string()];
    let feed = b.client().check_feed(Need::Projects(&ours)).unwrap();
    assert_eq!(feed.seq, 4190);
    assert_eq!(b.site.urls(), [format!("{FROSTDEV}/"), FEED_URL.to_string(), shard_url("72")]);
    assert_eq!(feed.projects.iter().map(|p| p.p.as_str()).collect::<Vec<_>>(), [PROJECT]);
    assert!(feed.covers(PROJECT));
    assert!(!feed.covers(LIBRARY), "its shard is listed and was not fetched");
    // no shard is listed for it: the feed holds nothing of it
    assert!(feed.covers("prj_ipveuec6kkdykeljtkhqddd3ab"));

    // inside the 10 minutes another project's shard is fetched against the kept index
    b.site.forget();
    b.advance(MINUTE);
    let other = [LIBRARY.to_string()];
    let feed = b.client().check_feed(Need::Projects(&other)).unwrap();
    assert_eq!(b.site.urls(), [shard_url("a9")]);
    assert!(feed.covers(LIBRARY) && feed.project(LIBRARY).is_some() && feed.project(PROJECT).is_some());

    b.site.forget();
    let feed = b.client().check_feed(Need::All).unwrap();
    assert_eq!(b.site.urls(), [shard_url("0f"), shard_url("b5")]);
    assert_eq!(feed.revoked(QUARANTINED).unwrap().why(), RevokedWhy::Quarantined);
    assert_eq!(b.client().kept_feed(), Some(feed.clone()));

    // the index unchanged: the shards held are not fetched again
    b.advance(LATER);
    b.site.forget();
    b.site.put(FEED_URL, status(304));
    assert_eq!(b.client().check_feed(Need::All).unwrap().projects, feed.projects);
    assert_eq!(b.site.urls(), [format!("{FROSTDEV}/"), FEED_URL.to_string()]);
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

#[test]
fn nothing_about_the_player_is_sent() {
    let b = Bench::new("feed-privacy");
    b.serve_split();
    let ours = [PROJECT.to_string(), LIBRARY.to_string()];
    b.client().check_feed(Need::Projects(&ours)).unwrap();
    b.advance(LATER);
    b.client().check_feed(Need::Projects(&ours)).unwrap();
    let fixed = [format!("{FROSTDEV}/"), FEED_URL.to_string(), shard_url("72"), shard_url("a9")];
    for s in b.site.seen() {
        assert!(fixed.contains(&s.url), "{}", s.url);
        assert_eq!(s.body_len, 0);
        for (name, value) in &s.headers {
            assert!(["accept", "user-agent", "if-none-match"].contains(&name.to_ascii_lowercase().as_str()), "{name}: {value}");
        }
    }
}
