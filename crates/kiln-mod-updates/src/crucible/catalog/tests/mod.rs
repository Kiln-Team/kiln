//! The client's tests. The signed fixtures are Crucible's, byte for byte (`fixtures/api-v1/`, see its TEST-KEY.md): they
//! are signed with a test key that only test code trusts, and [`sign`] makes more with it.

mod addons;
mod answers;
mod at_once;
mod browse;
mod cache;
mod download;
mod envelope;
mod feed;
mod fixtures;
mod flights;
mod hosts;
mod install;
mod keys;
mod marks;
mod optional;
mod packs;
mod records;
mod server;
mod site;
mod updates;
mod updates_edges;
mod updates_world;

use super::envelope::Check;
use super::keys::{CATALOG_KINDS, Trusted};
use super::{Client, Failure, Unavailable};
use crate::crucible::sign::PublicKey;
use crate::paths::DataDirs;
use base64::Engine;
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
pub const PARTS_RECORD: &str = "mv_m4nwrnb3vub4ifpmiiar35sbdw";
pub const OPTIONAL_RECORD: &str = "mv_lxz3fibjm6k26jjwbvcfrwzpl3";
pub const OPTIONAL_PROJECT: &str = "prj_lgugp25k6wcmeq3gyxug2re42l";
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

/// A signed fixture's payload.
pub fn payload(name: &str) -> serde_json::Value {
    let b64 = base64::engine::general_purpose::STANDARD;
    serde_json::from_slice(&b64.decode(json(name)["payload"].as_str().unwrap()).unwrap()).unwrap()
}

/// These payload bytes in an envelope of this kind, signed with the test key.
pub fn sign(kind: &str, payload: &[u8]) -> serde_json::Value {
    let b64 = base64::engine::general_purpose::STANDARD;
    // TEST-KEY.md: the seed of test key 1
    let seed = <sha2::Sha256 as sha2::Digest>::digest(b"kiln-nexus api-v1 fixtures: test key 1. It signs test data only.");
    let key = ring::signature::Ed25519KeyPair::from_seed_unchecked(seed.as_slice()).unwrap();
    serde_json::json!({"format": 2, "kind": kind, "alg": "ed25519", "keyId": TEST_KEY_ID, "payload": b64.encode(payload),
        "signature": b64.encode(key.sign(payload).as_ref())})
}

/// A signed fixture, its payload changed and signed again.
pub fn signed(name: &str, change: impl FnOnce(&mut serde_json::Value)) -> Vec<u8> {
    let mut p = payload(name);
    change(&mut p);
    sign(json(name)["kind"].as_str().unwrap(), p.to_string().as_bytes()).to_string().into_bytes()
}

/// A data folder of one test, the fake site, and a clock the test moves.
pub struct Bench {
    /// The data folder's parent: removed with the bench.
    _tmp: crate::library::TempDir,
    pub dirs: DataDirs,
    pub site: Arc<Site>,
    pub clock: Arc<AtomicI64>,
}

impl Bench {
    pub fn new(name: &str) -> Bench {
        crate::register();
        let tmp = crate::library::TempDir::new(&std::env::temp_dir(), &format!("kiln-catalog-{name}")).unwrap();
        let dirs = DataDirs::at(tmp.path().join("data"));
        Bench { _tmp: tmp, dirs, site: Arc::default(), clock: Arc::new(AtomicI64::new(NOW)) }
    }

    /// A client as a build would make it, but trusting the test key and reading the test's clock.
    pub fn client(&self) -> Client<'_> {
        let clock = self.clock.clone();
        Client::new(&self.dirs, &*self.site, &*self.site, &*self.site)
            .with_keys_for_tests(test_keys())
            .with_clock_for_tests(move || clock.load(Ordering::SeqCst))
            .with_version_for_tests("0.2.0-dev.33.26")
    }

    /// Both hosts serve the contract's index; its addresses are on the file host.
    pub fn open_site(&self) {
        for base in [NEXUS, FROSTDEV] {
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

/// The same for the site's links to one mod (`?project=…`), which only a build that reads them knows.
#[test]
fn the_shared_bridge_cases_for_a_mod_hold() {
    crate::register();
    use kiln_manage::install_link::from_bridge;
    let table: serde_json::Value = serde_json::from_str(include_str!("bridge_cases_project.json")).unwrap();
    let cases = table["cases"].as_array().unwrap();
    assert_eq!(cases.len(), 37);
    for c in cases {
        let address = c["address"].as_str().unwrap();
        let want = c["link"].as_str();
        assert_eq!(from_bridge(address).as_deref(), want, "{address}");
        if let Some(l) = want {
            assert!(crate::crucible::links::accepted(l), "{l}");
            assert!(matches!(crate::crucible::parse_target(l), Some(crate::crucible::Target::Mod(_))), "{l}");
        }
    }
}
