//! A record's file: where it comes from, what is checked, and continuing one that broke off.

use super::site::{Answer, ok, status, with_header};
use super::*;
use crate::ErrorCode;
use crate::crucible::catalog::record::verify;
use crate::crucible::catalog::Record;
use crate::task::{NoProgress, Progress};

fn content() -> Vec<u8> {
    (0..5000u32).map(|i| (i % 251) as u8).collect()
}

/// `record.json` with its one file replaced by [`content`], signed again.
fn record() -> Record {
    let sha = crate::hash::sha256_hex(&content());
    let bytes = signed("record.json", |p| {
        p["files"][0]["sha256"] = sha.clone().into();
        p["files"][0]["size"] = content().len().into();
        p["files"][0]["key"] = format!("f/{sha}.zip").into();
    });
    verify(&bytes, &test_keys(), RECORD, Some(PROJECT)).unwrap()
}

fn file_url() -> String {
    format!("https://cdn.frostdev.io/{}", record().primary().key)
}

fn bench(name: &str, answer: Answer) -> Bench {
    let b = Bench::new(name);
    b.open_site();
    b.site.put(&file_url(), answer);
    b
}

fn part_of(b: &Bench) -> std::path::PathBuf {
    let r = record();
    crate::updates::root_of(&b.dirs).join("download").join(&r.primary().sha256[..16]).join(format!("{}.part", r.primary().name))
}

#[test]
fn a_file_is_downloaded_from_the_file_host_checked_and_reused() {
    let b = bench("download", ok(content()));
    let path = b.client().download(&record(), 0, &mut NoProgress).unwrap();
    assert_eq!(std::fs::read(&path).unwrap(), content());
    assert_eq!(path.file_name().unwrap(), "steady-lanterns-1.4.0.kiln");
    assert!(path.starts_with(crate::updates::root_of(&b.dirs).join("download")));
    let sent = b.site.seen().into_iter().find(|s| s.url == file_url()).unwrap();
    assert_eq!(sent.header("User-Agent"), Some("Kiln/0.2.0-dev.33.26 (launcher)"));
    assert_eq!(sent.header("Authorization"), None);
    b.site.forget();
    assert_eq!(b.client().download(&record(), 0, &mut NoProgress).unwrap(), path);
    assert_eq!(b.site.asked(&file_url()), 0);
    assert!(b.client().download(&record(), 1, &mut NoProgress).is_err(), "it has one file");
}

#[test]
fn a_download_that_broke_off_is_continued() {
    let b = bench("download-cut", ok(content()));
    b.site.first(&file_url(), Answer::Cut { body: content(), after: 1234 });
    let e = b.client().download(&record(), 0, &mut NoProgress).unwrap_err();
    assert_eq!(e.code, ErrorCode::Network, "{}", e.message);
    assert_eq!(std::fs::metadata(part_of(&b)).unwrap().len(), 1234);
    b.site.forget();
    let path = b.client().download(&record(), 0, &mut NoProgress).unwrap();
    assert_eq!(std::fs::read(path).unwrap(), content());
    let sent = b.site.seen().into_iter().find(|s| s.url == file_url()).unwrap();
    assert_eq!(sent.header("Range"), Some("bytes=1234-"));
}

#[test]
fn a_first_half_of_other_bytes_is_not_put_together_with_the_rest() {
    let b = bench("download-mixed", ok(content()));
    std::fs::create_dir_all(part_of(&b).parent().unwrap()).unwrap();
    std::fs::write(part_of(&b), vec![7u8; 1234]).unwrap();
    let path = b.client().download(&record(), 0, &mut NoProgress).unwrap();
    assert_eq!(std::fs::read(path).unwrap(), content());
    let ranges: Vec<Option<String>> = b.site.seen().iter().filter(|s| s.url == file_url()).map(|s| s.header("Range").map(str::to_string)).collect();
    assert_eq!(ranges, [Some("bytes=1234-".to_string()), None], "the rest, then the whole file once more");
}

#[test]
fn a_record_that_did_not_come_from_the_client_names_no_path() {
    let b = bench("download-forged", ok(content()));
    for name in ["../../../evil.kiln", "C:evil.kiln", "NUL.kiln", "steady-lanterns.exe"] {
        let mut forged = record();
        forged.files[0].name = name.into();
        assert!(b.client().download(&forged, 0, &mut NoProgress).is_err(), "{name}");
    }
    let mut forged = record();
    forged.files[0].key = "u/v1/feed.json".into();
    assert!(b.client().download(&forged, 0, &mut NoProgress).is_err());
    assert_eq!(b.site.urls(), Vec::<String>::new());
}

#[test]
fn bytes_that_are_not_the_record_s_are_thrown_away() {
    let mut wrong = content();
    wrong[100] ^= 1;
    for body in [wrong, content()[..4999].to_vec(), [content(), vec![0]].concat()] {
        let b = bench("download-wrong", ok(body));
        let e = b.client().download(&record(), 0, &mut NoProgress).unwrap_err();
        assert_eq!(e.code, ErrorCode::HashMismatch, "{}", e.message);
        assert!(e.message.contains("kiln.nexus lists"), "{}", e.message);
        assert!(!part_of(&b).exists());
        assert!(!part_of(&b).with_file_name("steady-lanterns-1.4.0.kiln").exists());
    }
}

#[test]
fn a_redirect_is_refused() {
    for location in ["https://example.com/file.zip", "https://cdn.frostdev.io/f/other.zip"] {
        let b = bench("download-redirect", with_header(302, "Location", location, ""));
        let e = b.client().download(&record(), 0, &mut NoProgress).unwrap_err();
        assert_eq!(e.code, ErrorCode::Refused, "{}", e.message);
        assert_eq!(b.site.asked(location), 0);
        assert!(!part_of(&b).exists());
    }
}

#[test]
fn a_file_the_host_does_not_have() {
    let b = bench("download-404", status(404));
    let e = b.client().download(&record(), 0, &mut NoProgress).unwrap_err();
    assert_eq!(e.code, ErrorCode::Network);
    assert!(e.message.contains("kiln.nexus says"), "{}", e.message);
}

#[test]
fn an_address_off_the_file_host_downloads_nothing() {
    let b = Bench::new("download-off-host");
    b.site.put(&format!("{FROSTDEV}/"), status(404));
    b.site.put(&format!("{NEXUS}/"), ok(fixture("index-closed.json")));
    let e = b.client().download(&record(), 0, &mut NoProgress).unwrap_err();
    assert_eq!(e.code, ErrorCode::Refused, "{}", e.message);
    assert_eq!(b.site.urls(), [format!("{FROSTDEV}/"), format!("{NEXUS}/")]);
}

#[test]
fn a_canceled_download_stops() {
    struct Canceled;
    impl Progress for Canceled {
        fn report(&mut self, _: Option<f32>, _: &str) {}
        fn canceled(&self) -> bool {
            true
        }
    }
    let b = bench("download-canceled", ok(content()));
    let e = b.client().download(&record(), 0, &mut Canceled).unwrap_err();
    assert_eq!(e.code, ErrorCode::Canceled);
}
