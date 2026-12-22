//! The cache folder: links, broken and foreign files, a disk that refuses, several launchers at once, and its bounds.

use super::site::ok;
use super::*;
use crate::crucible::catalog::{Need, Want};
use std::time::{Duration, SystemTime};

fn check(b: &Bench) -> Result<u64, Failure> {
    b.client().check_feed(Need::All).map(|f| f.seq)
}

fn names(dir: &std::path::Path) -> Vec<String> {
    let mut names: Vec<String> = std::fs::read_dir(dir).unwrap().map(|e| e.unwrap().file_name().into_string().unwrap()).collect();
    names.sort();
    names
}

#[cfg(unix)]
#[test]
fn a_link_in_the_cache_is_removed_and_what_it_leads_to_left_alone() {
    let b = Bench::new("cache-links");
    b.serve_split();
    let theirs = b.dirs.root.parent().unwrap().join("theirs");
    std::fs::create_dir_all(&theirs).unwrap();
    for name in ["mine.txt", "72.json", "feed.json"] {
        std::fs::write(theirs.join(name), "the player's").unwrap();
    }
    std::fs::create_dir_all(b.cache("")).unwrap();
    std::os::unix::fs::symlink(&theirs, b.cache("shards")).unwrap();
    std::os::unix::fs::symlink(theirs.join("feed.json"), b.cache("feed.json")).unwrap();
    assert_eq!(check(&b), Ok(4190));
    // and the cache's own folder
    std::fs::remove_dir_all(b.cache("")).unwrap();
    std::os::unix::fs::symlink(&theirs, crate::updates::root_of(&b.dirs).join("crucible")).unwrap();
    assert_eq!(b.client().kept_feed(), None);
    assert_eq!(check(&b), Ok(4190));
    assert_eq!(names(&theirs), ["72.json", "feed.json", "mine.txt"]);
    for name in names(&theirs) {
        assert_eq!(std::fs::read_to_string(theirs.join(name)).unwrap(), "the player's");
    }
    assert_eq!(names(&b.cache("shards")), ["0f.json", "72.json", "a9.json", "b5.json"]);
}

#[test]
fn a_folder_or_a_huge_file_in_a_file_s_place_is_thrown_away() {
    let b = Bench::new("cache-odd");
    b.open_site_with_feed();
    for name in ["feed.json", "feed-state.json", "state.json"] {
        std::fs::create_dir_all(b.cache(name).join("deeper")).unwrap();
    }
    std::fs::write(b.cache("shards"), "a file").unwrap();
    assert_eq!(check(&b), Ok(4182));
    std::fs::write(b.cache("feed.json"), vec![b' '; 5 * 1024 * 1024]).unwrap();
    assert_eq!(b.client().kept_feed(), None);
    assert!(!b.cache("feed.json").exists());
}

/// A disk that takes nothing: every answer is a failure, none is "nothing new".
#[test]
fn a_disk_that_refuses_is_no_check() {
    let b = Bench::new("cache-disk");
    b.open_site_with_feed();
    b.site.put(&record_url(RECORD), ok(fixture("record.json")));
    let updates = crate::updates::root_of(&b.dirs);
    std::fs::create_dir_all(updates.parent().unwrap()).unwrap();
    std::fs::write(&updates, "a file where the folder has to be").unwrap();
    assert!(matches!(b.client().check_feed(Need::All), Err(Failure::Disk(_))));
    assert_eq!(b.client().last_check(), Err(unavailable(Unavailable::NotChecked)));
    assert!(matches!(b.client().record(&Want { id: RECORD, project: None, exact: false }), Err(Failure::Disk(_))));
}

#[test]
fn launchers_at_once_ask_for_the_feed_once_and_agree() {
    let b = Bench::new("cache-two");
    b.serve_split();
    let feeds: Vec<_> = std::thread::scope(|s| {
        let runs: Vec<_> = (0..6)
            .map(|i| {
                let b = &b;
                s.spawn(move || {
                    let ours = [if i % 2 == 0 { PROJECT } else { LIBRARY }.to_string()];
                    // what another one reads meanwhile is a whole feed or none
                    let _ = b.client().last_check();
                    b.client().check_feed(Need::Projects(&ours)).map(|f| (f.seq, f.newest(&ours[0]).map(|e| e.is_some())))
                })
            })
            .collect();
        runs.into_iter().map(|r| r.join().unwrap()).collect()
    });
    assert_eq!(feeds, vec![Ok((4190, Ok(true))); 6]);
    assert_eq!((b.site.asked(FEED_URL), b.site.asked(&shard_url("72")), b.site.asked(&shard_url("a9"))), (1, 1, 1));
}

fn make_old(path: &std::path::Path, by: Duration) {
    std::fs::File::options().write(true).open(path).unwrap().set_modified(SystemTime::now() - by).unwrap();
}

#[test]
fn answers_stay_for_minutes_and_a_killed_write_leaves_nothing_for_good() {
    let b = Bench::new("cache-age");
    b.open_site_with_feed();
    for (address, file) in [(PROJECT, "project.json"), ("fogline-compass", "project-native.json")] {
        b.site.put(&format!("{FROSTDEV}/projects/{address}"), ok(fixture(file)));
    }
    b.client().project(PROJECT).unwrap();
    let first = b.cache("answers").join(&names(&b.cache("answers"))[0]);
    make_old(&first, Duration::from_secs(6 * 60));
    b.client().project("fogline-compass").unwrap();
    assert!(!first.exists(), "a page from before is not kept");
    assert_eq!(names(&b.cache("answers")).len(), 1);

    for (name, age) in [(".feed.json.0011223344556677.kiln-tmp", 7200), (".feed.json.8899aabbccddeeff.kiln-tmp", 60)] {
        std::fs::write(b.cache(name), "half").unwrap();
        make_old(&b.cache(name), Duration::from_secs(age));
    }
    assert_eq!(check(&b), Ok(4182));
    assert!(!b.cache(".feed.json.0011223344556677.kiln-tmp").exists());
    assert!(b.cache(".feed.json.8899aabbccddeeff.kiln-tmp").exists(), "it may be another launcher's, at work");
}
