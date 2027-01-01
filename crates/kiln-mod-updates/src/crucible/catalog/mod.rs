//! kiln.nexus's catalog of mods, as the launcher reads it (the contract: Crucible's `docs/api-v1-mods.md`). Only the
//! builds with feature `catalog` have any of it.
//!
//! - **Hosts**: kiln.nexus is asked (the privacy page says so); frostdev.io, the same service, only when kiln.nexus cannot
//!   be reached or answers with a 5xx. Any other answer of kiln.nexus is the site's word. At most 10 seconds a request ([`api_transport`]), 60 for the feed and each of its shards with
//!   no pause over 10 ([`feed_transport`]); `Retry-After` is obeyed per host, up to an hour. No request carries a
//!   credential: before the site opens, 401, 403 and 404 mean "couldn't check".
//! - **Trust**: installs come from signed records and the signed update feed only, checked against the keys compiled in
//!   ([`keys`]); the API's answers are for showing. A check that did not succeed is never "up to date".
//! - **Privacy**: no request has a list of the player's mods, an account or an id of the player or the PC, and the feed
//!   is always fetched whole (every shard of a split one), so checking for updates says nothing about which mods there
//!   are. A record, a file, a page or a picture says that this mod is looked at, installed or updated now. A host also
//!   gets back the `ETag` it gave with the feed.
//! - **State**: `<data>/updates/crucible/`, bounded; a broken file in it is thrown away.
//!
//! | module | what |
//! |---|---|
//! | `feed` | the signed update feed, whole or split, with its checks |
//! | `record` | a version's signed record, its `parts`, and the taken-back check |
//! | `download` | a record's files, resumable and checked |
//! | `link` | the site's `kiln://crucible/mod/…` link |
//! | [`install`] | installing the mod a link names |
//! | [`server`] | the same onto a server on this PC |
//! | [`at_once`] | a press on a card: goes in at once, or the window asks first |
//! | [`packs`] | where a pack's linked mods come from |
//! | [`updates`] | the site in the launcher's mod updates: the check, the update's steps, pulled versions |
//! | [`answers`] | the API's answers |
//! | [`browse`], [`flights`] | the catalog's pages in the launcher: the reads, and one request for one question |
//! | [`updates::marks`] | what a profile or a server has of the projects on a page |
//! | `envelope`, [`keys`] | the signed envelope and who may sign what |

pub mod answers;
pub mod at_once;
pub mod browse;
mod cache;
pub mod dev;
mod download;
mod envelope;
mod failure;
mod feed;
pub mod flights;
pub mod install;
pub mod keys;
mod link;
pub mod optional;
pub mod packs;
pub mod server;
mod record;
#[cfg(test)]
mod tests;
pub mod updates;

pub use answers::{ModVersion, Project, ProjectRef, VersionItem};
pub use envelope::Check;
pub use failure::{Failure, Unavailable};
pub use link::ModLink;
pub use feed::{Feed, FeedEntry, FeedProject, Revoked, RevokedWhy};
pub use record::{Part, Record, RecordDep, RecordFile, Want};

use crate::manifest::ModKind;
use crate::net::{self, Method, Policy, Request, Response, Transport, UreqTransport, policy};
use crate::paths::DataDirs;
use crate::semver::SemVersion;
use answers::{Index, VersionsPage};
use cache::{ANSWERS, Cache};
use keys::Trusted;
use serde::{Deserialize, Serialize, de::DeserializeOwned};
use std::collections::BTreeMap;
use std::time::Duration;

/// The site's API.
pub const SITE_API: &str = "https://kiln.nexus/api/v1";
/// The API's bases, in the order they are asked.
const APIS: [&str; 2] = [SITE_API, crate::crucible::API];
/// The only host files come from.
const CDN_HOST: &str = "cdn.frostdev.io";
/// The hosts an index may name.
const INDEX_HOSTS: [&str; 3] = [CDN_HOST, "kiln.nexus", "frostdev.io"];
/// What a picture's address starts with.
const PICTURES: &str = "https://cdn.frostdev.io/im/";
/// The longest one request may take, and the longest pause in one of the feed's.
const REQUEST_TIMEOUT: Duration = Duration::from_secs(10);
/// The longest the feed, or one of its shards, may take from end to end.
const FEED_TIMEOUT: Duration = Duration::from_secs(60);
/// The longest a host's `Retry-After` is kept.
const MAX_WAIT_SECS: u64 = 3600;
/// How long an index is used before it is asked for again.
const INDEX_FRESH_MS: i64 = 300 * 1000;
const MAX_INDEX: u64 = 64 * 1024;
const MAX_ANSWER: u64 = 1024 * 1024;
const MAX_PICTURE: u64 = 8 * 1024 * 1024;
/// The longest side of a picture, in pixels: the site's own limit. A small file can claim any size.
const MAX_EDGE: u32 = 2560;
const MAX_STATE: u64 = 256 * 1024;
const STATE: &str = "state.json";

/// The transport for every call but the feed's and downloads: the 10-second bound.
pub fn api_transport() -> UreqTransport {
    UreqTransport::with_timeouts(REQUEST_TIMEOUT, REQUEST_TIMEOUT)
}

/// The transport for the feed and its shards, which everybody fetches whole. A caller that keeps the player waiting
/// (Play) gives [`api_transport`] here instead.
pub fn feed_transport() -> UreqTransport {
    UreqTransport::with_silence_bound(REQUEST_TIMEOUT, FEED_TIMEOUT)
}

/// The transport for downloads: each read is bounded, a whole large file is not.
pub fn file_transport() -> net::Cancelable {
    net::Cancelable::new(std::sync::Arc::new(UreqTransport::new()))
}

/// Whether this build carries the server's key. Without it nothing from the site can be believed, so programs do not
/// ask it anything.
pub fn configured() -> bool {
    !keys::CATALOG_KEY.is_empty()
}

/// The Library source of a mod installed from a project: by id, never by slug (a slug is free again after a project
/// is deleted).
pub fn source_of(project: &str) -> String {
    format!("crucible:{project}")
}

/// A PNG that a window can draw: not an animation, and not more pixels than the site's largest picture.
fn is_still_png(data: &[u8]) -> bool {
    let mut at = 8;
    let fits = crate::mod_icons::png_header(data).is_some_and(|h| h.width <= MAX_EDGE && h.height <= MAX_EDGE);
    while fits && let Some(&[a, b, c, d, ref kind @ ..]) = data.get(at..at + 8) {
        match kind {
            b"IDAT" => return true,
            b"acTL" => return false,
            _ => at += 12 + u32::from_be_bytes([a, b, c, d]) as usize,
        }
    }
    false
}

/// The project id of a Library source of this catalog.
pub fn project_of_source(source: &str) -> Option<&str> {
    source.strip_prefix("crucible:").filter(|p| envelope::is_project_id(p))
}

/// The catalog's kind word as Kiln's kind; None for one this Kiln does not know.
pub fn mod_kind(word: &str) -> Option<ModKind> {
    serde_json::from_value(serde_json::Value::String(word.to_string())).ok()
}

fn user_agent(version: &str) -> String {
    format!("Kiln/{version} (launcher)")
}

fn system_clock() -> i64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis() as i64).unwrap_or(0)
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
struct NetState {
    /// Host name: asked to wait until, and by which status.
    #[serde(default)]
    waits: BTreeMap<String, Wait>,
    /// API base: its last good index.
    #[serde(default)]
    index: BTreeMap<String, KeptIndex>,
}

#[derive(Debug, Clone, Copy, Serialize, Deserialize)]
struct Wait {
    until: i64,
    status: u16,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
struct KeptIndex {
    fetched: i64,
    index: Index,
}

#[derive(Serialize, Deserialize)]
struct KeptAnswer {
    fetched: i64,
    body: serde_json::Value,
}

/// The catalog's client. Make one for a piece of work; what it remembers is on the disk.
pub struct Client<'a> {
    dirs: &'a DataDirs,
    api: &'a dyn Transport,
    feed: &'a dyn Transport,
    files: &'a dyn Transport,
    keys: Vec<Trusted>,
    cache: Cache,
    version: String,
    clock: Box<dyn Fn() -> i64 + Send + Sync + 'a>,
    /// Instead of the real hosts: the service on this machine ([`dev`]).
    elsewhere: Option<dev::Elsewhere>,
}

impl<'a> Client<'a> {
    /// `api`: [`api_transport`]; `feed`: [`feed_transport`]; `files`: [`file_transport`].
    pub fn new(dirs: &'a DataDirs, api: &'a dyn Transport, feed: &'a dyn Transport, files: &'a dyn Transport) -> Client<'a> {
        Client {
            dirs,
            api,
            feed,
            files,
            keys: keys::production(),
            cache: Cache::new(dirs),
            version: crate::version().to_string(),
            clock: Box::new(system_clock),
            elsewhere: None,
        }
    }

    pub fn dirs(&self) -> &'a DataDirs {
        self.dirs
    }

    /// The service on this machine instead of the real hosts, and its keys ([`dev::from_spec`]).
    pub fn elsewhere(mut self, at: &dev::Elsewhere) -> Client<'a> {
        self.keys = at.keys.clone();
        self.elsewhere = Some(at.clone());
        self
    }

    /// The API's bases, in the order they are asked.
    fn apis(&self) -> Vec<String> {
        match &self.elsewhere {
            Some(e) => vec![e.api.clone()],
            None => APIS.map(str::to_string).to_vec(),
        }
    }

    /// The one host files come from.
    fn cdn_host(&self) -> &str {
        self.elsewhere.as_ref().map_or(CDN_HOST, |e| &e.cdn_host)
    }

    /// The hosts that may be asked, and that an index may name.
    fn hosts(&self) -> Vec<&str> {
        match &self.elsewhere {
            Some(e) => vec![&e.cdn_host, "api.crucible.test", "mods.crucible.test"],
            None => INDEX_HOSTS.to_vec(),
        }
    }

    /// A local service's own addresses in its index, as the made-up hosts (nothing to do with the real ones).
    fn here(&self, mut ix: Index) -> Index {
        if let Some(e) = &self.elsewhere {
            for url in [&mut ix.cdn, &mut ix.feed, &mut ix.shard, &mut ix.record, &mut ix.file] {
                if let Some((to, rest)) = e.rewrites.iter().find_map(|(from, to)| Some((to, url.strip_prefix(from.as_str())?))) {
                    *url = format!("{to}{rest}");
                }
            }
        }
        ix
    }

    /// The fixtures' test key, or a test's own. Never in a shipped path.
    #[doc(hidden)]
    pub fn with_keys_for_tests(mut self, keys: Vec<Trusted>) -> Client<'a> {
        self.keys = keys;
        self
    }

    #[doc(hidden)]
    pub fn with_clock_for_tests(mut self, clock: impl Fn() -> i64 + Send + Sync + 'a) -> Client<'a> {
        self.clock = Box::new(clock);
        self
    }

    #[doc(hidden)]
    pub fn with_version_for_tests(mut self, version: &str) -> Client<'a> {
        self.version = version.to_string();
        self
    }

    /// Milliseconds since 1970 by this PC's clock.
    fn now(&self) -> i64 {
        (self.clock)()
    }

    // ------------------------------------------------------------------------------------------ one request

    fn state(&self) -> NetState {
        self.cache.read_json(STATE, MAX_STATE).unwrap_or_default()
    }

    /// Changes `state.json`; a disk that refuses loses only what would have been remembered.
    fn change_state(&self, change: impl FnOnce(&mut NetState)) {
        let Ok(_lock) = self.cache.lock("state.lock") else { return };
        let mut st = self.state();
        change(&mut st);
        let _ = self.cache.write_json(STATE, &st);
    }

    /// Seconds a host still has to be left alone, and the status that asked for it.
    fn waiting(&self, host: &str) -> Option<(u64, u16)> {
        let w = *self.state().waits.get(host)?;
        let left = w.until.saturating_sub(self.now());
        // more than the longest wait: the clock went back, not a wait
        (left > 0 && left <= MAX_WAIT_SECS as i64 * 1000).then(|| ((left as u64).div_ceil(1000), w.status))
    }

    fn note_wait(&self, host: &str, resp: &Response) {
        let asked = resp.header("retry-after").and_then(|v| v.trim().parse::<u64>().ok()).or_else(|| {
            serde_json::from_slice::<serde_json::Value>(&resp.body).ok()?.get("retryAfter")?.as_u64()
        });
        // a 429 without a time: the contract's reads wait a minute
        let Some(secs) = asked.or((resp.status == 429).then_some(60)).map(|s| s.min(MAX_WAIT_SECS)).filter(|s| *s > 0) else { return };
        let (until, status) = (self.now().saturating_add(secs as i64 * 1000), resp.status);
        self.change_state(|st| {
            st.waits.insert(host.to_string(), Wait { until, status });
        });
    }

    /// One request to a catalog host, without a credential. A host that asked for a wait is not asked.
    fn send(&self, req: Request) -> Result<Response, Failure> {
        self.send_over(self.api, req)
    }

    fn send_over(&self, transport: &dyn Transport, req: Request) -> Result<Response, Failure> {
        let url = policy::parse_url(&req.url).map_err(|_| Failure::BAD_ANSWER)?;
        if let Some((secs, _)) = self.waiting(&url.host) {
            return Err(Failure::Unavailable(Unavailable::Wait(secs)));
        }
        let allowed = self.hosts().iter().fold(Policy::new("kiln.nexus"), |p, h| p.plain_host(h));
        match net::Client::new(allowed, transport, &user_agent(&self.version)).send(req) {
            Ok(resp) => {
                if matches!(resp.status, 429 | 503) {
                    self.note_wait(&url.host, &resp);
                }
                Ok(resp)
            }
            Err(e) if net::is_too_large(&e) => Err(Failure::BAD_ANSWER),
            Err(e) if matches!(e.code, crate::ErrorCode::Network | crate::ErrorCode::Timeout | crate::ErrorCode::Io) => Err(Failure::OFFLINE),
            Err(_) => Err(Failure::BAD_ANSWER),
        }
    }

    /// What an answer that is not the file or the JSON means.
    fn refused(&self, url: &str, status: u16, resp: &Response) -> Failure {
        match status {
            401 | 403 => Failure::Unavailable(Unavailable::Closed(status)),
            404 => Failure::NotFound,
            410 => Failure::Gone,
            429 => {
                let host = policy::parse_url(url).map(|u| u.host).unwrap_or_default();
                let secs = self.waiting(&host).map(|(s, _)| s);
                let said = resp.header("retry-after").and_then(|v| v.trim().parse().ok());
                Failure::Unavailable(Unavailable::Wait(secs.or(said).unwrap_or(60)))
            }
            500..=599 => Failure::Unavailable(Unavailable::Server(status)),
            _ => Failure::BAD_ANSWER,
        }
    }

    // ------------------------------------------------------------------------------------------ the index

    /// An index this client may use: version 1 of the API, every address a plain one on a host it allows (no `.` or `..`
    /// step, nothing percent-encoded that could hide one).
    fn index_ok(&self, ix: &Index) -> bool {
        let address = |template: &str, placeholders: &[&str]| {
            let filled = placeholders.iter().fold(template.to_string(), |t, p| t.replace(p, "0"));
            !filled.contains(['{', '}', '%'])
                && policy::parse_url(&filled).is_ok_and(|u| {
                    self.hosts().contains(&u.host.as_str()) && !u.path_and_query.split(['/', '?']).any(|step| matches!(step, "." | ".."))
                })
        };
        ix.api == 1
            && address(&ix.cdn, &[])
            && address(&ix.feed, &[])
            && address(&ix.shard, &["{shard}"])
            && address(&ix.record, &["{id}"])
            && address(&ix.file, &["{id}", "{n}", "{key}"])
    }

    /// The index as this Kiln may use it: it offers mods, and does not ask for a newer Kiln.
    fn usable(&self, ix: Index) -> Result<Index, Failure> {
        if !ix.has("mods") {
            return Err(Failure::NO_CATALOG);
        }
        match (SemVersion::try_parse(&ix.min_client), SemVersion::try_parse(&self.version)) {
            (Some(min), Some(have)) if have.compare(&min).is_lt() => Err(Failure::UpdateKiln { min: ix.min_client }),
            (None, _) => Err(Failure::BAD_ANSWER),
            _ => Ok(ix),
        }
    }

    /// One host's index: the one of the last 5 minutes, else a fresh one, else (the host cannot be reached or sends
    /// something Kiln does not allow) the last good one.
    fn index_of(&self, base: &str) -> Result<Index, Failure> {
        let host = policy::parse_url(base).map_err(|_| Failure::BAD_ANSWER)?.host;
        match self.waiting(&host) {
            Some((secs, 429)) => return Err(Failure::Unavailable(Unavailable::Wait(secs))),
            Some((_, status)) => return Err(Failure::Unavailable(Unavailable::Server(status))),
            None => {}
        }
        let kept = self.state().index.remove(base).filter(|k| self.index_ok(&k.index));
        let now = self.now();
        if let Some(k) = &kept
            && (0..INDEX_FRESH_MS).contains(&now.saturating_sub(k.fetched))
        {
            return self.usable(k.index.clone());
        }
        let url = format!("{base}/");
        let failure = match self.send(Request::get(&url).header("Accept", "application/json").max_response(MAX_INDEX)) {
            Ok(resp) => match resp.status {
                200 => match serde_json::from_slice::<Index>(&resp.body).ok().map(|ix| self.here(ix)).filter(|ix| self.index_ok(ix)) {
                    Some(index) => {
                        let keep = KeptIndex { fetched: now, index: index.clone() };
                        self.change_state(|st| {
                            st.index.insert(base.to_string(), keep);
                        });
                        return self.usable(index);
                    }
                    None => Failure::BAD_ANSWER,
                },
                // today's frostdev.io and a site without the catalog answer this for a path they do not have
                404 => {
                    self.change_state(|st| {
                        st.index.remove(base);
                    });
                    return Err(Failure::NO_CATALOG);
                }
                status => {
                    let f = match self.refused(&url, status, &resp) {
                        // of an index "gone" says nothing about a mod
                        Failure::Gone => Failure::BAD_ANSWER,
                        f => f,
                    };
                    if !matches!(f, Failure::Unavailable(Unavailable::Server(_) | Unavailable::BadAnswer)) {
                        return Err(f);
                    }
                    f
                }
            },
            Err(f) => f,
        };
        match kept {
            Some(k) => self.usable(k.index),
            None => Err(failure),
        }
    }

    /// The index of the host that serves the catalog, when it offers `feature`.
    fn index_with(&self, feature: &str) -> Result<(String, Index), Failure> {
        let mut failure = Failure::NO_CATALOG;
        for base in self.apis() {
            let f = match self.index_of(&base) {
                Ok(ix) if ix.has(feature) => return Ok((base, ix)),
                Ok(_) => Failure::NO_CATALOG,
                Err(f) => f,
            };
            let ends = ends_the_search(&f);
            failure = tell(failure, f);
            if ends {
                break;
            }
        }
        Err(failure)
    }

    // ------------------------------------------------------------------------------------------ the API's answers

    /// `GET path` on the first host that serves the catalog; the next one after a network failure or a 5xx.
    fn api_get(&self, path: &str) -> Result<Response, Failure> {
        self.api_ask(path, None, |status| status == 200).map(|(_, resp)| resp)
    }

    /// [`Client::api_get`] with the API that answered, and every answer of a status the caller `takes`. `tag`: the `ETag`
    /// of the answer the caller has, for the API that gave it.
    fn api_ask(&self, path: &str, tag: Option<(&str, &str)>, takes: impl Fn(u16) -> bool) -> Result<(String, Response), Failure> {
        let mut failure = Failure::NO_CATALOG;
        for base in self.apis() {
            if let Err(f) = self.index_of(&base) {
                let ends = ends_the_search(&f);
                failure = tell(failure, f);
                if ends {
                    break;
                }
                continue;
            }
            let url = format!("{base}{path}");
            let mut req = Request::get(&url).header("Accept", "application/json").max_response(MAX_ANSWER);
            if let Some((_, etag)) = tag.filter(|(from, _)| *from == base) {
                req = req.header("If-None-Match", etag);
            }
            match self.send(req) {
                Ok(resp) if takes(resp.status) => return Ok((base, resp)),
                Ok(resp) => match self.refused(&url, resp.status, &resp) {
                    f @ Failure::Unavailable(Unavailable::Server(_)) => failure = f,
                    f => return Err(f),
                },
                Err(Failure::Unavailable(Unavailable::Offline)) => failure = Failure::OFFLINE,
                Err(f) => return Err(f),
            }
        }
        Err(failure)
    }

    /// An answer of this path: a kept one younger than `max_age` seconds, else a fresh one. `fits` rejects one that is
    /// not about what was asked for.
    fn answer<T: DeserializeOwned>(&self, path: &str, max_age: i64, fits: impl Fn(&T) -> bool) -> Result<T, Failure> {
        let name = format!("answers/{}.json", &crate::hash::sha256_hex(path.as_bytes())[..32]);
        let now = self.now();
        if let Some(k) = self.cache.read_json::<KeptAnswer>(&name, 2 * MAX_ANSWER)
            && (0..max_age * 1000).contains(&now.saturating_sub(k.fetched))
            && let Ok(v) = serde_json::from_value::<T>(k.body)
            && fits(&v)
        {
            return Ok(v);
        }
        let resp = self.api_get(path)?;
        let body: serde_json::Value = serde_json::from_slice(&resp.body).map_err(|_| Failure::BAD_ANSWER)?;
        let value: T = serde_json::from_value(body.clone()).map_err(|_| Failure::BAD_ANSWER)?;
        if !fits(&value) {
            return Err(Failure::BAD_ANSWER);
        }
        // only for the next minutes (no page is shown from it later), so a disk that refuses is no failure
        let _ = self.cache.write_json(&name, &KeptAnswer { fetched: now, body });
        self.cache.trim("answers", &ANSWERS);
        Ok(value)
    }

    /// A project by its id or slug (a slug from a link is lower-cased, as the contract asks).
    pub fn project(&self, id_or_slug: &str) -> Result<Project, Failure> {
        let asked = project_address(id_or_slug)?;
        self.answer(&format!("/projects/{asked}"), 60, |p: &Project| {
            // both go on from here: the id into the Library's source, the slug into the page's address
            envelope::is_project_id(&p.id) && envelope::is_slug(&p.slug) && (p.id == asked || p.slug == asked)
        })
    }

    /// A project's newest 50 published versions, newest first.
    pub fn versions(&self, id_or_slug: &str) -> Result<Vec<VersionItem>, Failure> {
        let asked = project_address(id_or_slug)?;
        let fits = |p: &VersionsPage| p.versions.iter().all(|v| envelope::is_version_id(&v.id));
        Ok(self.answer(&format!("/projects/{asked}/versions?limit=50"), 60, fits)?.versions)
    }

    /// One version: its changelog, checks and dependencies, for showing.
    pub fn version(&self, mv: &str) -> Result<ModVersion, Failure> {
        if !envelope::is_version_id(mv) {
            return Err(Failure::NotFound);
        }
        self.answer(&format!("/mod-versions/{mv}"), 300, |v: &ModVersion| v.id == mv && envelope::is_project_id(&v.project.id))
    }

    /// A project's icon from the file host: a PNG, checked against the hash in its name. Pictures on other addresses are
    /// not fetched (the closed site's picture route needs a sign-in this client does not have).
    pub fn picture(&self, url: &str) -> Result<Vec<u8>, Failure> {
        let sha = url
            .strip_prefix(self.elsewhere.as_ref().map_or(PICTURES, |e| &e.pictures))
            .filter(|s| crate::release_binding::is_sha256_hex(s))
            .ok_or(Failure::BAD_ANSWER)?;
        let resp = self.send(Request::get(url).max_response(MAX_PICTURE))?;
        if resp.status != 200 {
            return Err(self.refused(url, resp.status, &resp));
        }
        if !is_still_png(&resp.body) || crate::hash::sha256_hex(&resp.body) != sha {
            return Err(Failure::BAD_ANSWER);
        }
        Ok(resp.body)
    }

    /// The anonymous install count, after an install: nothing is sent when the player turned counting off
    /// (`counting`: the "Count my installs" setting). A count that fails is not tried again.
    pub fn count_install(&self, mv: &str, counting: bool) {
        if !counting || !envelope::is_version_id(mv) {
            return;
        }
        for base in self.apis() {
            match self.index_of(&base) {
                Ok(_) => {}
                Err(f) if ends_the_search(&f) => return,
                Err(_) => continue,
            }
            match self.send(Request::new(Method::Post, format!("{base}/mod-versions/{mv}/installed")).max_response(MAX_INDEX)) {
                Ok(resp) if resp.status < 500 => return,
                Err(f) if f != Failure::OFFLINE => return,
                _ => {}
            }
        }
    }
}

/// A project id, or a slug lower-cased.
fn project_address(id_or_slug: &str) -> Result<String, Failure> {
    if envelope::is_project_id(id_or_slug) {
        return Ok(id_or_slug.to_string());
    }
    let slug = id_or_slug.to_ascii_lowercase();
    if envelope::is_slug(&slug) { Ok(slug) } else { Err(Failure::NotFound) }
}

/// Whether the next host is left alone after this: it is the same service, so only one that could not be reached or failed
/// in itself is asked for elsewhere.
fn ends_the_search(f: &Failure) -> bool {
    !matches!(f, Failure::Unavailable(Unavailable::Offline | Unavailable::Server(_)))
}

/// Of the failures of the hosts asked, the one that says most: any beats "no catalog here".
fn tell(had: Failure, new: Failure) -> Failure {
    if new == Failure::NO_CATALOG { had } else { new }
}
