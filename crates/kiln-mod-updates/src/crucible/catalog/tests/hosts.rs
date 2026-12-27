//! Hosts, the index, waits, the API's answers and the install count.

use super::site::{Answer, ok, status, with_header};
use super::*;
use crate::crucible::catalog::answers::Index;
use crate::crucible::catalog::{REQUEST_TIMEOUT, project_of_source, source_of};
use crate::net::Method;
use std::time::Duration;

fn project_url(base: &str) -> String {
    format!("{base}/projects/{PROJECT}")
}

/// Both hosts serve the index and steady-lanterns' page.
fn bench(name: &str) -> Bench {
    let b = Bench::new(name);
    b.open_site();
    for base in [FROSTDEV, NEXUS] {
        b.site.put(&project_url(base), ok(fixture("project.json")));
    }
    b
}

fn title(b: &Bench) -> Result<String, Failure> {
    Ok(b.client().project(PROJECT)?.title)
}

fn index(b: &Bench) -> Result<Index, Failure> {
    b.client().index_with("mods").map(|(_, ix)| ix)
}

fn index_with_change(change: impl Fn(&mut serde_json::Value)) -> Answer {
    let mut ix = json("index.json");
    change(&mut ix);
    ok(ix.to_string())
}

#[test]
fn the_first_host_serves_and_the_second_is_not_asked() {
    let b = bench("first-host");
    assert_eq!(title(&b).unwrap(), "Steady Lanterns");
    assert_eq!(b.site.urls(), [format!("{FROSTDEV}/"), project_url(FROSTDEV)]);
}

#[test]
fn after_a_network_failure_or_a_5xx_the_second_host_is_asked() {
    let b = bench("failover-down");
    b.site.set_down("frostdev.io", true);
    assert_eq!(title(&b).unwrap(), "Steady Lanterns");
    assert_eq!(b.site.asked(&project_url(NEXUS)), 1);

    // the page itself fails on the first host, whose index is fine
    for answer in [status(500), status(502), Answer::Down, Answer::Slow] {
        let b = bench("failover-page");
        b.site.put(&project_url(FROSTDEV), answer);
        assert_eq!(title(&b).unwrap(), "Steady Lanterns");
        assert_eq!(b.site.asked(&project_url(NEXUS)), 1);
    }

    // and the index does
    for answer in [status(500), Answer::Slow] {
        let b = bench("failover-index");
        b.site.put(&format!("{FROSTDEV}/"), answer);
        assert_eq!(title(&b).unwrap(), "Steady Lanterns");
        assert_eq!(b.site.asked(&project_url(FROSTDEV)), 0);
    }
}

#[test]
fn a_host_without_mods_is_skipped() {
    let packs_only = || index_with_change(|ix| ix["features"] = serde_json::json!(["packs", "blueprints"]));
    for answer in [packs_only(), status(404)] {
        let b = bench("no-mods");
        b.site.put(&format!("{FROSTDEV}/"), answer);
        assert_eq!(title(&b).unwrap(), "Steady Lanterns");
        assert_eq!(b.site.asked(&project_url(FROSTDEV)), 0);
        assert_eq!(b.site.asked(&project_url(NEXUS)), 1);
    }
    let b = bench("no-mods-anywhere");
    b.site.put(&format!("{FROSTDEV}/"), packs_only());
    b.site.put(&format!("{NEXUS}/"), status(404));
    assert_eq!(title(&b), Err(unavailable(Unavailable::NoCatalog)));
    assert_eq!(index(&b).unwrap_err(), unavailable(Unavailable::NoCatalog));
}

#[test]
fn a_refusal_means_couldnt_check_and_is_not_taken_to_the_other_host() {
    for code in [401, 403] {
        let b = bench("refused");
        b.site.put(&format!("{FROSTDEV}/"), status(code));
        assert_eq!(title(&b), Err(unavailable(Unavailable::Closed(code))));
        assert_eq!(b.site.urls(), [format!("{FROSTDEV}/")]);
    }
    // an index that is "gone" says nothing about the mod
    let b = Bench::new("index-gone");
    for base in [FROSTDEV, NEXUS] {
        b.site.put(&format!("{base}/"), status(410));
    }
    assert_eq!(title(&b), Err(unavailable(Unavailable::BadAnswer)));
    // the site before its opening: nothing at frostdev.io, a sign-in at kiln.nexus
    let b = bench("closed");
    b.site.put(&format!("{FROSTDEV}/"), status(404));
    b.site.put(&format!("{NEXUS}/"), status(401));
    assert_eq!(title(&b), Err(unavailable(Unavailable::Closed(401))));
}

#[test]
fn a_project_that_is_not_there_is_not_found_and_a_taken_down_one_is_gone() {
    for (code, failure) in [(404, Failure::NotFound), (410, Failure::Gone)] {
        let b = bench("missing");
        b.site.put(&project_url(FROSTDEV), status(code));
        assert_eq!(title(&b), Err(failure));
        assert_eq!(b.site.asked(&project_url(NEXUS)), 0);
    }
}

#[test]
fn an_index_is_kept_for_5_minutes_and_then_asked_for_again() {
    let b = bench("index-kept");
    let address = format!("{FROSTDEV}/");
    index(&b).unwrap();
    b.advance(4 * MINUTE);
    index(&b).unwrap();
    assert_eq!(b.site.asked(&address), 1);
    b.advance(2 * MINUTE);
    index(&b).unwrap();
    assert_eq!(b.site.asked(&address), 2);
}

#[test]
fn an_index_with_an_address_elsewhere_is_not_used() {
    let elsewhere: [fn(&mut serde_json::Value); 12] = [
        |ix| ix["feed"] = "https://evil.example.com/feed.json".into(),
        |ix| ix["record"] = "http://cdn.frostdev.io/m/mv/{id}.json".into(),
        |ix| ix["file"] = "https://cdn.frostdev.io:8443/{key}".into(),
        |ix| ix["shard"] = "https://{shard}.example.com/feed.json".into(),
        |ix| ix["cdn"] = "https://cdn.frostdev.io.example.com".into(),
        |ix| ix["record"] = "https://cdn.frostdev.io/{who}".into(),
        |ix| ix["file"] = "https://me@cdn.frostdev.io/{key}".into(),
        |ix| ix["file"] = "https://cdn.frostdev.io@example.com/{key}".into(),
        |ix| ix["record"] = "https://kiln.nexus/api/v1/../../login/signout?{id}".into(),
        |ix| ix["record"] = "https://kiln.nexus/api/%2e%2e/login/{id}".into(),
        |ix| ix["feed"] = "https://cdn.frostdev.io/u/./feed.json".into(),
        |ix| ix["feed"] = "ftp://cdn.frostdev.io/feed.json".into(),
    ];
    for change in elsewhere {
        let b = Bench::new("index-elsewhere");
        b.open_site();
        for base in [FROSTDEV, NEXUS] {
            b.site.put(&format!("{base}/"), index_with_change(change));
        }
        assert_eq!(index(&b).unwrap_err(), unavailable(Unavailable::BadAnswer));
    }
    // after a good one, a bad one does not replace it
    let b = bench("index-last-good");
    let good = index(&b).unwrap();
    b.advance(6 * MINUTE);
    b.site.put(&format!("{FROSTDEV}/"), index_with_change(elsewhere[0]));
    assert_eq!(index(&b).unwrap(), good);
}

#[test]
fn the_contract_index_of_the_closed_site_names_addresses_on_kiln_nexus() {
    let b = Bench::new("index-closed");
    b.site.put(&format!("{FROSTDEV}/"), status(404));
    b.site.put(&format!("{NEXUS}/"), ok(fixture("index-closed.json")));
    assert_eq!(index(&b).unwrap().feed, format!("{NEXUS}/feed"));
}

#[test]
fn an_older_kiln_than_the_index_asks_for_is_told_to_update() {
    let b = bench("min-client");
    let old = b.client().with_version_for_tests("0.2.0-dev.33.1");
    assert_eq!(old.project(PROJECT).unwrap_err(), Failure::UpdateKiln { min: "0.2.0-dev.33.18".into() });
    assert_eq!(b.site.urls(), [format!("{FROSTDEV}/")]);
}

#[test]
fn a_429_is_obeyed_for_the_time_it_names() {
    let b = bench("retry-after");
    b.site.first(&project_url(FROSTDEV), with_header(429, "Retry-After", "120", ""));
    assert_eq!(title(&b), Err(unavailable(Unavailable::Wait(120))));
    assert_eq!(b.site.asked(&project_url(NEXUS)), 0, "the other host is the same service");
    b.site.forget();
    // a new client of the same data folder remembers it
    b.advance(30 * 1000);
    assert_eq!(title(&b), Err(unavailable(Unavailable::Wait(90))));
    assert_eq!(b.site.urls(), Vec::<String>::new());
    b.advance(91 * 1000);
    assert_eq!(title(&b).unwrap(), "Steady Lanterns");
}

#[test]
fn a_wait_is_at_most_an_hour_and_a_503_wait_sends_the_client_to_the_other_host() {
    let b = bench("retry-long");
    b.site.first(&project_url(FROSTDEV), with_header(429, "Retry-After", "86400", ""));
    assert_eq!(title(&b), Err(unavailable(Unavailable::Wait(3600))));

    // the time in the body when there is no header
    let b = bench("retry-body");
    b.site.first(&project_url(FROSTDEV), with_header(429, "Content-Type", "application/json", r#"{"error":"slow-down","retryAfter":40}"#));
    assert_eq!(title(&b), Err(unavailable(Unavailable::Wait(40))));

    let b = bench("retry-503");
    b.site.first(&project_url(FROSTDEV), with_header(503, "Retry-After", "600", ""));
    assert_eq!(title(&b).unwrap(), "Steady Lanterns");
    b.site.forget();
    b.advance(2 * MINUTE);
    assert_eq!(title(&b).unwrap(), "Steady Lanterns");
    assert!(b.site.urls().iter().all(|u| u.starts_with(NEXUS)), "frostdev.io is left alone: {:?}", b.site.urls());
    // both hosts busy
    b.site.first(&project_url(NEXUS), with_header(503, "Retry-After", "60", ""));
    b.advance(2 * MINUTE);
    assert_eq!(title(&b), Err(unavailable(Unavailable::Server(503))));
}

#[test]
fn a_request_waits_at_most_10_seconds() {
    // the transport made with it is bounded as a whole (crate::net's own tests)
    assert_eq!(REQUEST_TIMEOUT, Duration::from_secs(10));
    let b = bench("slow");
    for base in [FROSTDEV, NEXUS] {
        b.site.put(&format!("{base}/"), Answer::Slow);
    }
    assert_eq!(title(&b), Err(unavailable(Unavailable::Offline)));
}

#[test]
fn a_hostile_answer_is_refused() {
    let project = |change: fn(&mut serde_json::Value)| {
        let mut p = json("project.json");
        change(&mut p);
        ok(p.to_string())
    };
    let deep = format!("{}{}", "[".repeat(100_000), "]".repeat(100_000));
    let hostile = [
        ok(format!("{{\"id\":\"{}\"}}", "x".repeat(2 * 1024 * 1024))),
        ok(deep.clone()),
        ok("<html>sign in</html>"),
        ok("[]"),
        project(|p| p["adult"] = "no".into()),
        project(|p| p["slug"] = "../../login".into()),
        project(|p| p["id"] = "prj_aaaaaaaaaaaaaaaaaaaaaaaaaa".into()),
        project(|p| {
            p.as_object_mut().unwrap().remove("adult");
        }),
    ];
    for answer in hostile {
        let b = bench("hostile");
        b.site.put(&project_url(FROSTDEV), answer);
        assert_eq!(title(&b), Err(unavailable(Unavailable::BadAnswer)));
    }
    let b = bench("hostile-index");
    for base in [FROSTDEV, NEXUS] {
        b.site.put(&format!("{base}/"), ok(deep.clone()));
    }
    assert_eq!(title(&b), Err(unavailable(Unavailable::BadAnswer)));
    b.site.put(&format!("{FROSTDEV}/"), ok(vec![b' '; 70 * 1024]));
    assert_eq!(title(&b), Err(unavailable(Unavailable::BadAnswer)));
}

#[test]
fn an_answer_is_kept_for_a_minute_and_a_broken_one_thrown_away() {
    let b = bench("answer-kept");
    title(&b).unwrap();
    b.advance(30 * 1000);
    title(&b).unwrap();
    assert_eq!(b.site.asked(&project_url(FROSTDEV)), 1);
    let kept: Vec<_> = std::fs::read_dir(b.cache("answers")).unwrap().map(|e| e.unwrap().path()).collect();
    assert_eq!(kept.len(), 1);
    std::fs::write(&kept[0], "{\"fetched\":").unwrap();
    assert_eq!(title(&b).unwrap(), "Steady Lanterns");
    assert_eq!(b.site.asked(&project_url(FROSTDEV)), 2);
}

#[test]
fn a_project_is_asked_for_by_its_address() {
    let b = bench("link");
    let slug = format!("{FROSTDEV}/projects/steady-lanterns");
    b.site.put(&slug, ok(fixture("project.json")));
    assert_eq!(b.client().project("Steady-Lanterns").unwrap().id, PROJECT);
    b.site.forget();
    for bad in ["", "a", "../me", "steady/lanterns", "steady lanterns", "steady-lanterns?x=1", "%2e%2e"] {
        assert_eq!(b.client().project(bad).unwrap_err(), Failure::NotFound, "{bad:?}");
        assert_eq!(b.client().version(bad).unwrap_err(), Failure::NotFound, "{bad:?}");
    }
    assert_eq!(b.site.urls(), Vec::<String>::new());
}

#[test]
fn a_picture_comes_only_from_the_file_host_and_matches_its_name() {
    let png = crate::mod_icons::tests::header(256, 256, 6, &[]);
    let url = format!("https://cdn.frostdev.io/im/{}", crate::hash::sha256_hex(&png));
    let b = bench("picture");
    b.site.put(&url, ok(png.clone()));
    assert_eq!(b.client().picture(&url).unwrap(), png);
    b.site.put(&url, ok(b"\x89PNG\r\n\x1a\nanother".to_vec()));
    assert_eq!(b.client().picture(&url), Err(unavailable(Unavailable::BadAnswer)));
    // no PNG, a broken one, more pixels than the site has pictures of, an animation: the bytes are the ones named, all the same
    use crate::mod_icons::tests::header;
    for bad in [b"<html></html>".to_vec(), b"<svg xmlns=\"http://www.w3.org/2000/svg\"/>".to_vec(), b"\xff\xd8\xff\xe0 jpeg".to_vec(), png[..40].to_vec(),
        [b"\x89PNG\r\n\x1a\n".as_slice(), b"not much of a picture"].concat(), header(40_000, 40_000, 6, &[]), header(2561, 1, 6, &[]),
        header(64, 64, 6, &[(b"acTL", &[0, 0, 0, 9, 0, 0, 0, 0])])] {
        let url = format!("https://cdn.frostdev.io/im/{}", crate::hash::sha256_hex(&bad));
        b.site.put(&url, ok(bad));
        assert_eq!(b.client().picture(&url), Err(unavailable(Unavailable::BadAnswer)));
    }
    b.site.forget();
    for other in ["https://example.com/im/a", "https://cdn.frostdev.io/im/../x", "https://kiln.nexus/api/v1/pictures/1"] {
        assert!(b.client().picture(other).is_err(), "{other}");
    }
    assert_eq!(b.site.urls(), Vec::<String>::new());
}

#[test]
fn the_install_count_is_anonymous_and_obeys_the_setting() {
    let url = format!("{FROSTDEV}/mod-versions/{RECORD}/installed");
    let b = bench("count");
    b.site.put(&url, status(204));
    b.client().count_install(RECORD, false);
    b.client().count_install("../me", true);
    assert_eq!(b.site.urls(), Vec::<String>::new(), "nothing at all with counting off");

    b.client().count_install(RECORD, true);
    let sent = b.site.seen().into_iter().find(|s| s.url == url).unwrap();
    assert_eq!((sent.method, sent.body_len), (Method::Post, 0));
    assert_eq!(sent.headers, [("User-Agent".to_string(), "Kiln/0.2.0-dev.33.26 (launcher)".to_string())]);
    assert_eq!(b.site.asked(&format!("{NEXUS}/mod-versions/{RECORD}/installed")), 0);

    // the first host out of reach or failing: the other one counts it, once
    for answer in [Answer::Down, status(502)] {
        let b = bench("count-failover");
        let second = format!("{NEXUS}/mod-versions/{RECORD}/installed");
        b.site.put(&url, answer);
        b.site.put(&second, status(204));
        b.client().count_install(RECORD, true);
        assert_eq!(b.site.asked(&second), 1);
    }
}

#[test]
fn a_library_source_names_a_project_by_id() {
    assert_eq!(source_of(PROJECT), format!("crucible:{PROJECT}"));
    assert_eq!(project_of_source(&source_of(PROJECT)), Some(PROJECT));
    for other in ["github:a/b", "crucible:steady-lanterns", "crucible:", PROJECT] {
        assert_eq!(project_of_source(other), None, "{other}");
    }
}
