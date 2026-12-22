//! The client's tests. The signed fixtures are Crucible's (`fixtures/api-v1/`, see its TEST-KEY.md): they are signed
//! with a test key that only test code trusts. The records with `parts` are made here (`fixtures/parts/`).

mod answers;
mod download;
mod feed;
mod fixtures;
mod hosts;
mod keys;
mod records;
mod site;

use super::envelope::Check;
use super::keys::{CATALOG_KINDS, Trusted};
use super::{Client, Failure, Unavailable};
use crate::crucible::sign::PublicKey;
use crate::paths::DataDirs;
use site::Site;
use std::path::PathBuf;
use std::sync::Arc;
use std::sync::atomic::{AtomicI64, Ordering};

/// The fixtures' test key, and the one nobody trusts.
pub const TEST_KEY: &str = "3e0qDYB4E7ni0mbUacaa1dVD6pRTc8/wKOzB/dXGOfU=";
pub const TEST_KEY_ID: &str = "bd1eb9e16f2c5785";
pub const UNTRUSTED_KEY: &str = "fPi5mG3YMsfYf6U61u+IpBJFpmp6wnCQGCrQFaLxvUM=";
pub const UNTRUSTED_KEY_ID: &str = "7478056b12068185";

/// The fixtures' clock: 2026-12-19T12:00:00Z.
pub const NOW: i64 = 1_797_681_600_000;
pub const MINUTE: i64 = 60 * 1000;
pub const HOUR: i64 = 60 * MINUTE;

pub const RECORD: &str = "mv_7uayz3hjut7wk4ndf5cekrmt5i";
pub const PROJECT: &str = "prj_qy2jnln2uelrgnv7l4aajb4n63";
pub const LIBRARY_RECORD: &str = "mv_o34ccae6l6xnnnzbnzta7svoed";
pub const LIBRARY: &str = "prj_fqac5g4kxoz3bvgz6hf636ulor";
pub const WITHDRAWN: &str = "mv_r4e5xrktu3soa6vfntuwbf22jb";
pub const QUARANTINED: &str = "mv_ejmagru5dmcejekwue5x73memw";

pub const FROSTDEV: &str = "https://frostdev.io/kiln/crucible/api/v1";
pub const NEXUS: &str = "https://kiln.nexus/api/v1";
pub const FEED_URL: &str = "https://cdn.frostdev.io/u/v1/feed.json";

pub fn record_url(id: &str) -> String {
    format!("https://cdn.frostdev.io/m/mv/{id}.json")
}

pub fn shard_url(n: &str) -> String {
    format!("https://cdn.frostdev.io/u/v1/feed-{n}.json")
}

pub fn test_keys() -> Vec<Trusted> {
    vec![Trusted { key: PublicKey::from_base64(TEST_KEY).unwrap(), kinds: CATALOG_KINDS.to_vec() }]
}

pub fn fixtures_dir() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("src/crucible/catalog/fixtures")
}

/// A contract fixture, byte for byte.
pub fn fixture(name: &str) -> Vec<u8> {
    let path = fixtures_dir().join("api-v1").join(name);
    std::fs::read(&path).unwrap_or_else(|e| panic!("{}: {e}", path.display()))
}

pub fn json(name: &str) -> serde_json::Value {
    serde_json::from_slice(&fixture(name)).unwrap()
}

/// A data folder of one test, the fake site, and a clock the test moves.
pub struct Bench {
    /// The data folder's parent: removed with the bench.
    _tmp: crate::library::TempDir,
    pub dirs: DataDirs,
    pub site: Site,
    pub clock: Arc<AtomicI64>,
}

impl Bench {
    pub fn new(name: &str) -> Bench {
        let tmp = crate::library::TempDir::new(&std::env::temp_dir(), &format!("kiln-catalog-{name}")).unwrap();
        let dirs = DataDirs::at(tmp.path().join("data"));
        Bench { _tmp: tmp, dirs, site: Site::default(), clock: Arc::new(AtomicI64::new(NOW)) }
    }

    /// A client as a build would make it, but trusting the test key and reading the test's clock.
    pub fn client(&self) -> Client<'_> {
        let clock = self.clock.clone();
        Client::new(&self.dirs, &self.site, &self.site)
            .with_keys_for_tests(test_keys())
            .with_clock_for_tests(move || clock.load(Ordering::SeqCst))
            .with_version_for_tests("0.2.0-dev.33.26")
    }

    /// Both hosts serve the contract's index; its addresses are on the file host.
    pub fn open_site(&self) {
        for base in [FROSTDEV, NEXUS] {
            self.site.put(&format!("{base}/"), site::ok(fixture("index.json")));
        }
    }

    /// [`Bench::open_site`] with the contract's whole feed.
    pub fn open_site_with_feed(&self) {
        self.open_site();
        self.site.put(FEED_URL, site::with_header(200, "ETag", "\"f4182\"", fixture("feed.json")));
    }

    /// The split feed: its index where the feed is, and its four shards.
    pub fn serve_split(&self) {
        self.open_site();
        self.site.put(FEED_URL, site::with_header(200, "ETag", "\"i4190\"", fixture("feed-split-index.json")));
        for n in ["0f", "72", "a9", "b5"] {
            self.site.put(&shard_url(n), site::ok(fixture(&format!("feed-split-{n}.json"))));
        }
    }

    pub fn advance(&self, ms: i64) {
        self.clock.fetch_add(ms, Ordering::SeqCst);
    }

    pub fn cache(&self, name: &str) -> PathBuf {
        crate::updates::root_of(&self.dirs).join("crucible").join(name)
    }
}

pub fn untrusted(c: Check) -> Failure {
    Failure::Untrusted(c)
}

pub fn unavailable(u: Unavailable) -> Failure {
    Failure::Unavailable(u)
}
