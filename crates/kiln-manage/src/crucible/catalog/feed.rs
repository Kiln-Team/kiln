//! The update feed (the contract's 5.3 and 5.4): every project's newest version and every version taken back, signed.
//! Whole, or split into shards under a signed index, of which only the ones asked for are fetched. The highest `seq`
//! accepted is kept, a feed older than 48 hours is a failed check, and the site is asked at most once in 10 minutes.
//! Nothing about the player's Library is sent: every request is a plain read of a fixed address.

use super::cache::Bound;
use super::envelope::{self, Address, Check, required};
use super::failure::{Failure, Unavailable};
use super::keys::{Kind, Trusted};
use super::{Client, Index};
use crate::net::Request;
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};

/// At most one request for the feed in this long.
pub const MIN_REQUEST_MS: i64 = 10 * 60 * 1000;
/// A feed signed longer ago than this is a failed check.
pub const STALE_MS: i64 = 48 * 60 * 60 * 1000;
/// The largest feed, index or shard taken. A whole feed is split once it passes 2 MB; base64 adds a third.
pub const MAX_FEED: u64 = 4 * 1024 * 1024;
/// The largest state file read.
const MAX_STATE: u64 = 64 * 1024;

const STATE: &str = "feed-state.json";
const FEED: &str = "feed.json";
const SHARDS: &str = "shards";
const SHARD_BOUND: Bound = Bound { files: 256, bytes: 64 * 1024 * 1024 };

/// A project's current release or beta.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct FeedEntry {
    /// The version's id (`mv_...`).
    pub mv: String,
    pub v: String,
    #[serde(deserialize_with = "required")]
    pub api: Option<String>,
    /// Game build ids, or `["any"]`.
    pub b: Vec<String>,
    /// The sha256 of every file of the version, the primary one first.
    pub sha: Vec<String>,
    /// `stale`: it failed a later check against a newer Kiln.
    #[serde(default)]
    pub c: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct FeedProject {
    pub p: String,
    /// The owner mark: it changes when the project changes hands.
    pub o: String,
    /// Every identity the project holds, as (kind, mod id), its parts' too.
    pub ids: Vec<(String, String)>,
    #[serde(deserialize_with = "required")]
    pub release: Option<FeedEntry>,
    #[serde(deserialize_with = "required")]
    pub beta: Option<FeedEntry>,
}

/// Why a version was taken back. A word Kiln does not know counts as `Removed`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RevokedWhy {
    /// A scan or staff pulled it: warn whoever has it.
    Quarantined,
    /// A takedown: warn whoever has it.
    Removed,
    /// Its author withdrew it: not offered any more; what is installed keeps working.
    Withdrawn,
    /// Staff hid it while they look at reports: like `Withdrawn`.
    Hidden,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Revoked {
    pub mv: String,
    pub p: String,
    pub why: String,
}

impl Revoked {
    pub fn why(&self) -> RevokedWhy {
        match self.why.as_str() {
            "quarantined" => RevokedWhy::Quarantined,
            "withdrawn" => RevokedWhy::Withdrawn,
            "hidden" => RevokedWhy::Hidden,
            _ => RevokedWhy::Removed,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
struct WholePayload {
    seq: u64,
    generated: i64,
    projects: Vec<FeedProject>,
    revoked: Vec<Revoked>,
}

#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
struct ShardPayload {
    seq: u64,
    generated: i64,
    shard: String,
    projects: Vec<FeedProject>,
    revoked: Vec<Revoked>,
}

/// One shard as the index names it.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ShardRef {
    pub n: String,
    pub sha256: String,
    pub size: u64,
}

#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
struct IndexPayload {
    seq: u64,
    generated: i64,
    shards: Vec<ShardRef>,
}

/// What the feed's address held: the whole feed, or the index of a split one.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Head {
    Whole { seq: u64, generated: i64, projects: Vec<FeedProject>, revoked: Vec<Revoked> },
    Split { seq: u64, generated: i64, shards: Vec<ShardRef> },
}

impl Head {
    pub fn seq(&self) -> u64 {
        match self {
            Head::Whole { seq, .. } | Head::Split { seq, .. } => *seq,
        }
    }

    pub fn generated(&self) -> i64 {
        match self {
            Head::Whole { generated, .. } | Head::Split { generated, .. } => *generated,
        }
    }
}

/// One shard's projects and revoked entries.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Shard {
    pub projects: Vec<FeedProject>,
    pub revoked: Vec<Revoked>,
}

/// The shard a project is in: the first two hex characters of the sha256 of its id.
pub fn shard_of(project: &str) -> String {
    crate::hash::sha256_hex(project.as_bytes())[..2].to_string()
}

/// Steps 1 to 8 for the feed's address. `kept`: the highest `seq` accepted, with its `generated`.
pub fn verify_head(bytes: &[u8], keys: &[Trusted], kept: Option<(u64, i64)>, now: i64) -> Result<Head, Check> {
    let head = open_head(bytes, keys)?;
    if let Some((seq, generated)) = kept
        && (head.seq() < seq || (head.seq() == seq && head.generated() != generated))
    {
        return Err(Check::LowerSeq);
    }
    if stale(head.generated(), now) {
        return Err(Check::Stale);
    }
    Ok(head)
}

/// Whether a feed signed at `generated` is too old for a client whose clock reads `now`.
pub fn stale(generated: i64, now: i64) -> bool {
    now.saturating_sub(generated) > STALE_MS
}

/// Steps 1 to 7 for the feed's address.
fn open_head(bytes: &[u8], keys: &[Trusted]) -> Result<Head, Check> {
    let opened = envelope::open(bytes, keys, Address::Feed)?;
    if opened.kind == Kind::FeedIndex {
        let p: IndexPayload = envelope::shape(opened.payload)?;
        let mut seen = BTreeSet::new();
        let hex2 = |n: &str| n.len() == 2 && n.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b));
        if !p.shards.iter().all(|s| hex2(&s.n) && seen.insert(s.n.clone()) && crate::release_binding::is_sha256_hex(&s.sha256) && s.size <= MAX_FEED) {
            return Err(Check::BadPayload);
        }
        return Ok(Head::Split { seq: p.seq, generated: p.generated, shards: p.shards });
    }
    let p: WholePayload = envelope::shape(opened.payload)?;
    Ok(Head::Whole { seq: p.seq, generated: p.generated, projects: p.projects, revoked: p.revoked })
}

/// Steps 1 to 8 for one shard of the index with this `seq` and `generated`.
pub fn verify_shard(bytes: &[u8], keys: &[Trusted], of: &ShardRef, seq: u64, generated: i64) -> Result<Shard, Check> {
    let opened = envelope::open(bytes, keys, Address::Shard)?;
    let p: ShardPayload = envelope::shape(opened.payload)?;
    if bytes.len() as u64 != of.size || crate::hash::sha256_hex(bytes) != of.sha256 || p.shard != of.n || p.seq != seq || p.generated != generated {
        return Err(Check::ShardMismatch);
    }
    Ok(Shard { projects: p.projects, revoked: p.revoked })
}

/// What of a split feed has to be held. A whole feed has everything.
#[derive(Debug, Clone, Copy)]
pub enum Need<'a> {
    /// Every shard: to match mods without a source by their files' hashes.
    All,
    /// The shards of these projects (installed from the catalog, or shown).
    Projects(&'a [String]),
}

impl Need<'_> {
    fn of(self, refs: &[ShardRef]) -> Vec<&ShardRef> {
        match self {
            Need::All => refs.iter().collect(),
            Need::Projects(ids) => {
                let wanted: BTreeSet<String> = ids.iter().map(|p| shard_of(p)).collect();
                refs.iter().filter(|r| wanted.contains(&r.n)).collect()
            }
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct SplitHeld {
    /// Every shard the index lists: what is not listed holds nothing.
    listed: BTreeSet<String>,
    held: BTreeSet<String>,
}

/// A feed that passed its checks.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Feed {
    pub seq: u64,
    /// When the server signed it, in milliseconds since 1970.
    pub generated: i64,
    /// When the last check that passed it was, by this PC's clock, in milliseconds since 1970.
    pub checked: i64,
    pub projects: Vec<FeedProject>,
    pub revoked: Vec<Revoked>,
    split: Option<SplitHeld>,
}

impl Feed {
    /// Whether this feed can say anything about a project: false only for a split feed whose shard was not fetched.
    /// Ask [`Client::check_feed`] with the project for it.
    pub fn covers(&self, project: &str) -> bool {
        match &self.split {
            None => true,
            Some(s) => {
                let n = shard_of(project);
                !s.listed.contains(&n) || s.held.contains(&n)
            }
        }
    }

    pub fn project(&self, id: &str) -> Option<&FeedProject> {
        self.projects.iter().find(|p| p.p == id)
    }

    pub fn revoked(&self, mv: &str) -> Option<&Revoked> {
        self.revoked.iter().find(|r| r.mv == mv)
    }

    /// The projects that hold the mod `kind`/`id` (ids are compared ignoring ASCII case, as the Library does).
    pub fn by_identity<'a>(&'a self, kind: &'a str, id: &'a str) -> impl Iterator<Item = &'a FeedProject> {
        self.projects.iter().filter(move |p| p.ids.iter().any(|(k, m)| k == kind && m.eq_ignore_ascii_case(id)))
    }

    /// The project and entry one of whose files has this sha256.
    pub fn by_sha(&self, sha256: &str) -> Option<(&FeedProject, &FeedEntry)> {
        self.projects
            .iter()
            .flat_map(|p| p.release.iter().chain(p.beta.iter()).map(move |e| (p, e)))
            .find(|(_, e)| e.sha.iter().any(|s| s == sha256))
    }

    /// What a project offers now: its release, or its beta when it has none; never one that was taken back.
    pub fn newest(&self, project: &str) -> Option<&FeedEntry> {
        let p = self.project(project)?;
        let fine = |e: &&FeedEntry| self.revoked(&e.mv).is_none();
        p.release.as_ref().filter(fine).or_else(|| p.beta.as_ref().filter(fine))
    }
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
struct State {
    /// The highest `seq` accepted, with its `generated`; 0 before the first.
    seq: u64,
    generated: i64,
    /// The `ETag` of the kept bytes.
    etag: Option<String>,
    /// When a check last passed.
    checked: i64,
    /// When the site last answered a request for the feed, and how that ended if it did not pass.
    asked: i64,
    failed: Option<Failure>,
}

/// The kept files of the last feed that passed.
struct Kept {
    head: Head,
    shards: BTreeMap<String, Shard>,
}

impl Client<'_> {
    fn feed_state(&self) -> State {
        self.cache.read_json(STATE, MAX_STATE).unwrap_or_default()
    }

    fn keep_state(&self, st: &State) -> Result<(), Failure> {
        self.cache.write_json(STATE, st).map_err(Failure::disk)
    }

    /// The kept feed, every file of it checked again. A file that fails its own checks is thrown away; one that only
    /// does not belong to the kept state is left, and not used.
    fn kept_parts(&self, st: &State) -> Option<Kept> {
        let bytes = self.cache.read(FEED, MAX_FEED)?;
        let head = match open_head(&bytes, &self.keys) {
            Ok(h) => h,
            Err(_) => {
                self.cache.remove(FEED);
                return None;
            }
        };
        if st.checked == 0 || head.seq() != st.seq || head.generated() != st.generated {
            return None;
        }
        let mut shards = BTreeMap::new();
        if let Head::Split { seq, generated, shards: refs } = &head {
            for r in refs {
                if let Some(s) = self.kept_shard(r, *seq, *generated) {
                    shards.insert(r.n.clone(), s);
                }
            }
        }
        Some(Kept { head, shards })
    }

    fn kept_shard(&self, r: &ShardRef, seq: u64, generated: i64) -> Option<Shard> {
        let name = format!("{SHARDS}/{}.json", r.n);
        let bytes = self.cache.read(&name, MAX_FEED)?;
        match verify_shard(&bytes, &self.keys, r, seq, generated) {
            Ok(s) => Some(s),
            Err(Check::ShardMismatch) => None,
            Err(_) => {
                self.cache.remove(&name);
                None
            }
        }
    }

    /// The last feed that passed a check, from the disk; no request. Its age is in [`Feed::checked`] and
    /// [`Feed::generated`]: the caller says "couldn't check" for one that is too old for what it is about to do.
    pub fn kept_feed(&self) -> Option<Feed> {
        let st = self.feed_state();
        let kept = self.kept_parts(&st)?;
        Some(assemble(kept, st.checked))
    }

    /// Checks the feed: the newest one the site has, or the kept one when it was asked less than 10 minutes ago or
    /// says it is unchanged. Every failure means "not checked": the kept feed stays as it was.
    pub fn check_feed(&self, need: Need<'_>) -> Result<Feed, Failure> {
        let _alone = self.cache.lock("feed.lock").map_err(Failure::disk)?;
        let mut st = self.feed_state();
        let kept = self.kept_parts(&st);
        let now = self.now();
        if st.asked > 0 && (0..MIN_REQUEST_MS).contains(&now.saturating_sub(st.asked)) {
            if let Some(f) = &st.failed {
                return Err(f.clone());
            }
            if let Some(mut kept) = kept {
                if stale(kept.head.generated(), now) {
                    return Err(Failure::Untrusted(Check::Stale));
                }
                if missing(&kept, need) {
                    let (_, index) = self.index_with("feed")?;
                    let fetched = self.complete(&index, &mut kept, need)?;
                    self.keep_shards(&fetched)?;
                }
                return Ok(assemble(kept, st.checked));
            }
        }
        let (_, index) = self.index_with("feed")?;
        let etag = st.etag.clone().filter(|_| kept.is_some());
        let mut req = Request::get(&index.feed).header("Accept", "application/json").max_response(MAX_FEED);
        if let Some(tag) = &etag {
            req = req.header("If-None-Match", tag);
        }
        // no answer at all (or a wait, when nothing was sent) is not held against the 10 minutes: "Try again" works as
        // soon as the line is back
        let resp = match self.send(req) {
            Err(f @ Failure::Unavailable(Unavailable::Offline | Unavailable::Wait(_))) => return Err(f),
            other => other,
        };
        st.asked = now;
        let outcome = resp.and_then(|resp| match resp.status {
            200 => {
                let kept_seq = (st.seq > 0).then_some((st.seq, st.generated));
                let head = verify_head(&resp.body, &self.keys, kept_seq, now).map_err(Failure::Untrusted)?;
                let mut next = Kept { head, shards: BTreeMap::new() };
                let fetched = self.complete(&index, &mut next, need)?;
                let tag = resp.header("etag").filter(|t| t.len() <= 200).map(str::to_string);
                self.keep(&next, &resp.body, &fetched)?;
                st.seq = next.head.seq();
                st.generated = next.head.generated();
                st.etag = tag;
                Ok(next)
            }
            304 => {
                let mut kept = kept.filter(|_| etag.is_some()).ok_or(Failure::BAD_ANSWER)?;
                if stale(kept.head.generated(), now) {
                    return Err(Failure::Untrusted(Check::Stale));
                }
                let fetched = self.complete(&index, &mut kept, need)?;
                self.keep_shards(&fetched)?;
                Ok(kept)
            }
            status => Err(not_served(self.refused(&index.feed, status, &resp))),
        });
        match outcome {
            Ok(next) => {
                st.checked = now;
                st.failed = None;
                self.keep_state(&st)?;
                Ok(assemble(next, now))
            }
            Err(f) => {
                st.failed = Some(f.clone());
                self.keep_state(&st)?;
                Err(f)
            }
        }
    }

    /// Fetches the shards `need` asks for that are not held, each checked against the index. One that cannot be had or
    /// does not check fails the whole check. Returns the fetched files, to be kept once everything passed: a failed
    /// check leaves what was held as it was.
    fn complete(&self, index: &Index, kept: &mut Kept, need: Need<'_>) -> Result<Vec<(String, Vec<u8>)>, Failure> {
        let mut fetched = Vec::new();
        let Head::Split { seq, generated, shards } = &kept.head else { return Ok(fetched) };
        for r in need.of(shards) {
            if kept.shards.contains_key(&r.n) {
                continue;
            }
            // one the disk has from before, of the same bytes
            if let Some(s) = self.kept_shard(r, *seq, *generated) {
                kept.shards.insert(r.n.clone(), s);
                continue;
            }
            let url = index.shard.replace("{shard}", &r.n);
            let resp = match self.send(Request::get(&url).header("Accept", "application/json").max_response(r.size)) {
                // longer than the index says: not the file it names
                Err(Failure::Unavailable(Unavailable::BadAnswer)) => return Err(Failure::Untrusted(Check::ShardMismatch)),
                other => other?,
            };
            if resp.status != 200 {
                return Err(not_served(self.refused(&url, resp.status, &resp)));
            }
            let shard = verify_shard(&resp.body, &self.keys, r, *seq, *generated).map_err(Failure::Untrusted)?;
            kept.shards.insert(r.n.clone(), shard);
            fetched.push((r.n.clone(), resp.body));
        }
        Ok(fetched)
    }

    fn keep_shards(&self, fetched: &[(String, Vec<u8>)]) -> Result<(), Failure> {
        for (n, bytes) in fetched {
            self.cache.write(&format!("{SHARDS}/{n}.json"), bytes).map_err(Failure::disk)?;
        }
        self.cache.trim(SHARDS, &SHARD_BOUND);
        Ok(())
    }

    /// Writes the feed that just passed, its shards first. The state is written after it, so a crash in between leaves
    /// files that are not used rather than a state without them.
    fn keep(&self, next: &Kept, bytes: &[u8], fetched: &[(String, Vec<u8>)]) -> Result<(), Failure> {
        let listed: BTreeSet<String> = match &next.head {
            Head::Split { shards, .. } => shards.iter().map(|r| format!("{}.json", r.n)).collect(),
            Head::Whole { .. } => BTreeSet::new(),
        };
        for name in self.cache.names(SHARDS) {
            if !listed.contains(&name) {
                self.cache.remove(&format!("{SHARDS}/{name}"));
            }
        }
        self.keep_shards(fetched)?;
        self.cache.write(FEED, bytes).map_err(Failure::disk)
    }
}

/// The feed's addresses answering "there is no such thing" means the site does not serve its feed here (today's
/// frostdev.io, or a closed site), which is "couldn't check", not "no such mod".
fn not_served(f: Failure) -> Failure {
    match f {
        Failure::NotFound => Failure::Unavailable(Unavailable::Closed(404)),
        Failure::Gone => Failure::BAD_ANSWER,
        other => other,
    }
}

fn missing(kept: &Kept, need: Need<'_>) -> bool {
    match &kept.head {
        Head::Whole { .. } => false,
        Head::Split { shards, .. } => need.of(shards).iter().any(|r| !kept.shards.contains_key(&r.n)),
    }
}

fn assemble(kept: Kept, checked: i64) -> Feed {
    let (seq, generated) = (kept.head.seq(), kept.head.generated());
    match kept.head {
        Head::Whole { projects, revoked, .. } => Feed { seq, generated, checked, projects, revoked, split: None },
        Head::Split { shards, .. } => {
            let split = SplitHeld { listed: shards.into_iter().map(|r| r.n).collect(), held: kept.shards.keys().cloned().collect() };
            let mut projects = Vec::new();
            let mut revoked = Vec::new();
            for s in kept.shards.into_values() {
                projects.extend(s.projects);
                revoked.extend(s.revoked);
            }
            Feed { seq, generated, checked, projects, revoked, split: Some(split) }
        }
    }
}
