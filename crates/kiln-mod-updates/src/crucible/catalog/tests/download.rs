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
    signed_file(crate::hash::sha256_hex(&content()), content().len() as u64)
}

fn signed_file(sha: String, size: u64) -> Record {
    let bytes = signed("record.json", |p| {
        p["files"][0]["sha256"] = sha.clone().into();
        p["files"][0]["size"] = size.into();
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

#[test]
fn a_complete_part_is_verified_even_when_the_host_has_no_more_bytes() {
    let b = bench("download-complete", status(416));
    let part = part_of(&b);
    std::fs::create_dir_all(part.parent().unwrap()).unwrap();
    std::fs::write(&part, content()).unwrap();
    let path = crate::fetch::with_free_space_for_tests(Some(0), ||
        b.client().download(&record(), 0, &mut NoProgress)).unwrap();
    assert_eq!(std::fs::read(path).unwrap(), content());
    assert!(!part.exists());
    assert_eq!(b.site.asked(&file_url()), 0);
}

#[test]
fn a_bad_complete_part_cannot_skip_the_room_check() {
    let b = bench("download-bad-complete", ok(content()));
    let part = part_of(&b);
    std::fs::create_dir_all(part.parent().unwrap()).unwrap();
    std::fs::write(&part, vec![1; content().len()]).unwrap();
    let error = crate::fetch::with_free_space_for_tests(Some(0), ||
        b.client().download(&record(), 0, &mut NoProgress)).unwrap_err();
    assert_eq!(error.code, ErrorCode::Io);
    assert_eq!(b.site.asked(&file_url()), 0);
    assert!(!part.exists());
}

#[test]
fn room_for_the_missing_bytes_is_checked_before_contacting_storage() {
    let b = bench("download-space", ok(content()));
    let part = part_of(&b);
    std::fs::create_dir_all(part.parent().unwrap()).unwrap();
    std::fs::write(&part, &content()[..1234]).unwrap();
    let error = crate::fetch::with_free_space_for_tests(Some(0), ||
        b.client().download(&record(), 0, &mut NoProgress)).unwrap_err();
    assert_eq!(error.code, ErrorCode::Io);
    assert_eq!(b.site.asked(&file_url()), 0);
    assert_eq!(std::fs::read(part).unwrap(), &content()[..1234]);
}

use std::io::{BufRead, BufReader, Read, Write};
use std::net::{TcpListener, TcpStream};

pub(super) fn storage() -> (TcpListener, crate::net::Cancelable) {
    use crate::crucible::dev::{Local, LocalTransport};
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = listener.local_addr().unwrap();
    let local = Local { addr, host: "cdn.frostdev.io".to_string(), host_header: addr.to_string() };
    (listener, crate::net::Cancelable::new(Arc::new(LocalTransport::new(vec![local]).unwrap())))
}

pub(super) fn request(listener: &TcpListener) -> (TcpStream, Option<u64>) {
    let (socket, _) = listener.accept().unwrap();
    let mut lines = BufReader::new(&socket).lines().map(|s| s.unwrap());
    assert!(lines.next().unwrap().starts_with("GET /f/"));
    let mut start = None;
    let mut identity = false;
    for line in lines.take_while(|l| !l.is_empty()) {
        let (name, value) = line.split_once(": ").unwrap();
        match name.to_ascii_lowercase().as_str() {
            "host" | "connection" | "user-agent" => {}
            "accept-encoding" => identity = value == "identity",
            "range" => start = Some(value.strip_prefix("bytes=").unwrap().strip_suffix('-').unwrap().parse().unwrap()),
            _ => panic!("unexpected header on storage request: {name}"),
        }
    }
    assert!(identity);
    (socket, start)
}

#[test]
fn a_wrong_range_restarts_without_waiting_for_its_body() {
    for first in ["200 OK", "416 Unsatisfiable", "206 Partial\r\nContent-Range: bytes 1235-4999/5000",
                  "206 Partial\r\nContent-Range: bytes 1234-4999/5000\r\nContent-Range: bytes 0-4999/5000"] {
        let b = Bench::new("range");
        b.open_site();
        let part = part_of(&b);
        std::fs::create_dir_all(part.parent().unwrap()).unwrap();
        std::fs::write(&part, &content()[..1234]).unwrap();
        let (listener, files) = storage();
        let server = std::thread::spawn(move || {
            let (mut socket, range) = request(&listener);
            assert_eq!(range, Some(1234));
            // A truncated answer would normally leave junk in the part and stop the download.
            write!(socket, "HTTP/1.1 {first}\r\nContent-Length: 100\r\n\r\njunk").unwrap();
            drop(socket);
            let (mut socket, range) = request(&listener);
            assert_eq!(range, None);
            write!(socket, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n").unwrap();
            for chunk in content().chunks(432) {
                write!(socket, "{:x}\r\n", chunk.len()).unwrap();
                socket.write_all(chunk).unwrap();
                socket.write_all(b"\r\n").unwrap();
            }
            socket.write_all(b"0\r\n\r\n").unwrap();
        });
        let mut client = b.client();
        client.files = &files;
        let path = client.download(&record(), 0, &mut NoProgress).unwrap();
        server.join().unwrap();
        assert_eq!(std::fs::read(path).unwrap(), content());
    }
}

#[test]
#[ignore = "needs 5 GiB of free disk space, run alone to measure peak RSS"]
fn five_gib_stopped_and_resumed() {
    use sha2::Digest;
    struct StopAtHalf(bool);
    impl Progress for StopAtHalf {
        fn report(&mut self, fraction: Option<f32>, _: &str) {
            self.0 |= fraction.is_some_and(|n| n >= 0.5);
        }
        fn canceled(&self) -> bool { self.0 }
    }
    const SIZE: u64 = 5 << 30;
    let mut hash = sha2::Sha256::new();
    let block = vec![0; 1 << 20];
    for _ in 0..SIZE / block.len() as u64 { hash.update(&block); }
    let record = signed_file(crate::hash::hex(&hash.finalize()), SIZE);
    let b = Bench::new("five-gib");
    b.open_site();
    let (listener, files) = storage();
    let server = std::thread::spawn(move || {
        let (mut socket, range) = request(&listener);
        assert_eq!(range, None);
        write!(socket, "HTTP/1.1 200 OK\r\nContent-Length: {SIZE}\r\n\r\n").unwrap();
        assert!(std::io::copy(&mut std::io::repeat(0).take(SIZE), &mut socket).is_err());
        let (mut socket, range) = request(&listener);
        let start = range.unwrap();
        write!(socket, "HTTP/1.1 206 Partial\r\nContent-Length: {}\r\nContent-Range: bytes {start}-{}/{SIZE}\r\n\r\n",
            SIZE - start, SIZE - 1).unwrap();
        assert_eq!(std::io::copy(&mut std::io::repeat(0).take(SIZE - start), &mut socket).unwrap(), SIZE - start);
        start
    });
    let mut client = b.client();
    client.files = &files;
    assert_eq!(client.download(&record, 0, &mut StopAtHalf(false)).unwrap_err().code, ErrorCode::Canceled);
    let file = record.primary();
    let part = crate::updates::root_of(&b.dirs).join("download").join(&file.sha256[..16]).join(format!("{}.part", file.name));
    let saved = std::fs::metadata(&part).unwrap().len();
    assert!((SIZE / 2..SIZE).contains(&saved));
    let done = client.download(&record, 0, &mut NoProgress).unwrap();
    assert_eq!(server.join().unwrap(), saved);
    assert!(!part.exists());
    assert_eq!(std::fs::metadata(done).unwrap().len(), SIZE);
    eprintln!("resumed at {saved}, verified {SIZE} bytes");
    #[cfg(target_os = "linux")]
    {
        let status = std::fs::read_to_string("/proc/self/status").unwrap();
        let peak = status.lines().find_map(|l| l.strip_prefix("VmHWM:")).unwrap();
        eprintln!("peak RSS {peak}");
        assert!(peak.split_whitespace().next().unwrap().parse::<u64>().unwrap() * 1024 < 200_000_000);
    }
}
