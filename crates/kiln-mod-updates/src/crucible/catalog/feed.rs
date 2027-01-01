//! The update feed (the contract's 5.3 and 5.4): every project's newest version and every version taken back, signed.
//! Whole, or split into shards under a signed index, of which every one is fetched (unchanged ones come from the cache). The highest `seq`
//! accepted is kept, a feed older than 48 hours is a failed check, and the feed's address is asked at most once in 10
//! minutes.
//!
//! What the requests say: nothing about the player. The addresses of a whole or a split feed are the same for
//! everybody, so checking for updates never tells the site which mods a player has.

use super::cache::Bound;
use super::envelope::{self, Address, Check, required};
use super::failure::{Failure, Unavailable};
use super::keys::{Kind, Trusted};
use super::{Client, Index};
use crate::net::Request;
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};

/// At most one request for the feed in this long.
const MIN_REQUEST_MS: i64 = 10 * 60 * 1000;
/// A feed signed longer ago than this is a failed check.
const STALE_MS: i64 = 48 * 60 * 60 * 1000;
/// How long a check that passed counts as one ([`Client::last_check`]).
const CHECK_GOOD_MS: i64 = 24 * 60 * 60 * 1000;
/// The largest feed, index or shard taken. A whole feed is split once it passes 2 MB; base64 adds a third.
const MAX_FEED: u64 = 4 * 1024 * 1024;
/// The largest state file read.
const MAX_STATE: u64 = 64 * 1024;

const STATE: &str = "feed-state.json";
const FEED: &str = "feed.json";
const SHARDS: &str = "shards";
const SHARD_BOUND: Bound = Bound { files: 256, bytes: 64 * 1024 * 1024, age: None };

/// A project's current release or beta.
#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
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
    /// The `rev` of the version's record: a kept record with a lower one is out of date.
    #[serde(default, deserialize_with = "super::record::revision")]
    pub rev: u64,
}

#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
pub struct FeedProject {
    pub p: String,
    /// The owner mark: it changes when the project changes hands. None: the site gives none, so nobody can tell.
    #[serde(default, deserialize_with = "mark")]
    pub o: Option<String>,
    /// Every identity the project holds, as (kind, mod id), its parts' too.
    pub ids: Vec<(String, String)>,
    /// The mods of its optional files, in the same form: the project's, but no part of its download, so never in `ids`.
    /// An older list has none, and an entry that cannot be read is left out.
    #[serde(default, deserialize_with = "pairs")]
    pub opt: Vec<(String, String)>,
    /// Its author asks modpacks to leave it out (`"packs": "none"`). Without the word, or with any other value, nobody
    /// knows: an older list has none, and a value that cannot be read never makes the list unreadable.
    #[serde(rename = "packs", default, deserialize_with = "no_packs")]
    pub no_packs: bool,
    /// The Adult label. Without the word, or with any other value, nobody knows: as `packs`.
    #[serde(default, deserialize_with = "is_true")]
    pub adult: bool,
    #[serde(deserialize_with = "required")]
    pub release: Option<FeedEntry>,
    #[serde(deserialize_with = "required")]
    pub beta: Option<FeedEntry>,
}

fn no_packs<'de, D: serde::Deserializer<'de>>(d: D) -> Result<bool, D::Error> {
    Ok(serde_json::Value::deserialize(d).is_ok_and(|v| v.as_str() == Some("none")))
}

fn pairs<'de, D: serde::Deserializer<'de>>(d: D) -> Result<Vec<(String, String)>, D::Error> {
    let said = serde_json::Value::deserialize(d)?;
    Ok(said.as_array().into_iter().flatten().filter_map(|p| Some((p.get(0)?.as_str()?.to_string(), p.get(1)?.as_str()?.to_string()))).collect())
}

fn is_true<'de, D: serde::Deserializer<'de>>(d: D) -> Result<bool, D::Error> {
    Ok(serde_json::Value::deserialize(d).is_ok_and(|v| v == true))
}

/// An owner mark; an empty one is none.
fn mark<'de, D: serde::Deserializer<'de>>(d: D) -> Result<Option<String>, D::Error> {
    Ok(Option::<String>::deserialize(d)?.filter(|m| !m.trim().is_empty()))
}

impl FeedProject {
    /// Whether the project's own download holds the mod `kind`/`id` (ids are compared ignoring ASCII case, as the Library
    /// does).
    pub fn holds(&self, kind: &str, id: &str) -> bool {
        self.ids.iter().any(|(k, m)| k == kind && m.eq_ignore_ascii_case(id))
    }

    /// Whether the mod is the project's through one of its optional files.
    pub fn holds_optional(&self, kind: &str, id: &str) -> bool {
        self.opt.iter().any(|(k, m)| k == kind && m.eq_ignore_ascii_case(id))
    }

    /// [`FeedProject::holds`] or [`FeedProject::holds_optional`].
    pub fn has(&self, kind: &str, id: &str) -> bool {
        self.holds(kind, id) || self.holds_optional(kind, id)
    }
}

/// Why a version was taken back. A word Kiln does not know counts as `Removed`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RevokedWhy {
    /// `quarantined` with its files named: it may do harm. Whoever has one of the files is warned, wherever it is from.
    Harmful,
    /// A takedown, also one that reads `quarantined` (it names no files): only whoever has it from the site is warned,
    /// since the same bytes may be the true author's own file from elsewhere.
    Removed,
    /// Its author withdrew it: not offered any more; what is installed keeps working.
    Withdrawn,
    /// Staff hid it while they look at reports: like `Withdrawn`.
    Hidden,
}

#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
pub struct Revoked {
    pub mv: String,
    pub p: String,
    pub why: String,
    /// The sha256 of the files of a version that may do harm, without the ones a good version still has.
    #[serde(default)]
    pub sha: Option<Vec<String>>,
}

impl Revoked {
    pub fn why(&self) -> RevokedWhy {
        match self.why.as_str() {
            "quarantined" if self.sha.is_some() => RevokedWhy::Harmful,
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
#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
pub(super) struct ShardRef {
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
pub(super) enum Head {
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
pub(super) struct Shard {
    pub projects: Vec<FeedProject>,
    pub revoked: Vec<Revoked>,
}

/// The shard a project is in: the first two hex characters of the sha256 of its id.
pub(super) fn shard_of(project: &str) -> String {
    crate::hash::sha256_hex(project.as_bytes())[..2].to_string()
}

/// Steps 1 to 8 for the feed's address. `kept`: the highest `seq` accepted, with its `generated`.
pub(super) fn verify_head(bytes: &[u8], keys: &[Trusted], kept: Option<(u64, i64)>, now: i64) -> Result<Head, Check> {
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

/// The highest `seq` accepted, with its `generated`: what the kept feed itself says (its signature was just checked),
/// else the note in the state. Neither counts when it lies more than 48 hours ahead of this PC's clock: a server (or a
/// damaged note) that was wrong about the date once would keep every later feed out for good.
fn floor(kept: Option<&Head>, noted: &State, now: i64) -> Option<(u64, i64)> {
    let (seq, generated) = kept.map_or((noted.seq, noted.generated), |h| (h.seq(), h.generated()));
    (seq > 0 && generated.saturating_sub(now) <= STALE_MS).then_some((seq, generated))
}

/// Whether a feed signed at `generated` is too old for a client whose clock reads `now`.
fn stale(generated: i64, now: i64) -> bool {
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
pub(super) fn verify_shard(bytes: &[u8], keys: &[Trusted], of: &ShardRef, seq: u64, generated: i64) -> Result<Shard, Check> {
    let opened = envelope::open(bytes, keys, Address::Shard)?;
    let p: ShardPayload = envelope::shape(opened.payload)?;
    if bytes.len() as u64 != of.size || crate::hash::sha256_hex(bytes) != of.sha256 || p.shard != of.n || p.seq != seq || p.generated != generated {
        return Err(Check::ShardMismatch);
    }
    Ok(Shard { projects: p.projects, revoked: p.revoked })
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct SplitHeld {
    /// Every shard the index lists: what is not listed holds nothing.
    listed: BTreeSet<String>,
    held: BTreeSet<String>,
}

/// A feed that passed its checks. Every question to it is answered with `Err` ("couldn't check") when the part of a
/// split feed that has the answer is not held (the disk lost its copy), so that never reads as "nothing new" or
/// "nothing wrong".
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Feed {
    pub(super) seq: u64,
    /// When the server signed it, in milliseconds since 1970.
    pub(super) generated: i64,
    /// When the last check that passed it was, by this PC's clock, in milliseconds since 1970.
    pub checked: i64,
    pub(super) projects: Vec<FeedProject>,
    pub(super) revoked: Vec<Revoked>,
    split: Option<SplitHeld>,
}

impl Feed {
    fn has_shard_of(&self, project: &str) -> Result<(), Failure> {
        let n = shard_of(project);
        match &self.split {
            Some(s) if s.listed.contains(&n) && !s.held.contains(&n) => Err(Failure::NOT_CHECKED),
            _ => Ok(()),
        }
    }

    fn has_every_shard(&self) -> Result<(), Failure> {
        match &self.split {
            Some(s) if !s.listed.is_subset(&s.held) => Err(Failure::NOT_CHECKED),
            _ => Ok(()),
        }
    }

    /// A project; None when the site lists no version of it (any more).
    pub fn project(&self, id: &str) -> Result<Option<&FeedProject>, Failure> {
        self.has_shard_of(id)?;
        Ok(self.projects.iter().find(|p| p.p == id))
    }

    /// Why the project's latest taken-back version was.
    pub(super) fn revoked_of(&self, project: &str) -> Option<RevokedWhy> {
        // (the list's order says nothing: what may come back first, then what is worst)
        self.revoked.iter().filter(|r| r.p == project).map(Revoked::why).min_by_key(|why| match why {
            RevokedWhy::Hidden => 0,
            RevokedWhy::Harmful | RevokedWhy::Removed => 1,
            RevokedWhy::Withdrawn => 2,
        })
    }

    /// Whether and why a version of a project was taken back.
    pub fn revoked(&self, project: &str, mv: &str) -> Result<Option<&Revoked>, Failure> {
        self.has_shard_of(project)?;
        Ok(self.revoked.iter().find(|r| r.mv == mv))
    }

    /// What a project offers now: its release, or its beta when it has none; never one that was taken back. None: it
    /// offers nothing.
    pub fn newest(&self, project: &str) -> Result<Option<&FeedEntry>, Failure> {
        let Some(p) = self.project(project)? else { return Ok(None) };
        let fine = |e: &&FeedEntry| !self.revoked.iter().any(|r| r.mv == e.mv);
        Ok(p.release.as_ref().filter(fine).or_else(|| p.beta.as_ref().filter(fine)))
    }

    /// The `rev` the list gives the record of a version; 0: none, or the list does not name the version.
    pub(super) fn rev(&self, mv: &str) -> u64 {
        self.entry(mv).map_or(0, |e| e.rev)
    }

    /// Whether the version is what a project offers now, as its release or its beta.
    pub(super) fn names(&self, mv: &str) -> bool {
        self.entry(mv).is_some()
    }

    fn entry(&self, mv: &str) -> Option<&FeedEntry> {
        self.projects.iter().flat_map(|p| p.release.iter().chain(&p.beta)).find(|e| e.mv == mv)
    }

    /// The one project that has the mod `kind`/`id` in an optional file, when one of its current version's optional files
    /// has this sha256.
    pub fn by_optional_file(&self, kind: &str, id: &str, sha256: &str) -> Result<Option<(&FeedProject, &FeedEntry)>, Failure> {
        self.has_every_shard()?;
        let mut found = self.projects.iter().filter(|p| p.holds_optional(kind, id))
            .filter_map(|p| p.release.iter().chain(&p.beta).find(|e| e.sha.iter().skip(1).any(|s| s == sha256)).map(|e| (p, e)));
        Ok(found.next().filter(|_| found.next().is_none()))
    }

    /// The projects that hold the mod `kind`/`id` (ids are compared ignoring ASCII case, as the Library does).
    pub fn by_identity(&self, kind: &str, id: &str) -> Result<Vec<&FeedProject>, Failure> {
        self.has_every_shard()?;
        Ok(self.projects.iter().filter(|p| p.holds(kind, id)).collect())
    }

    /// The one project that holds the mod `kind`/`id` and whose current version's main file has this sha256. Somebody
    /// else's upload of the same file is no match, nor is a file beside the main one.
    pub fn by_file(&self, kind: &str, id: &str, sha256: &str) -> Result<Option<(&FeedProject, &FeedEntry)>, Failure> {
        let holders = self.by_identity(kind, id)?;
        let mut found = holders.into_iter()
            .filter_map(|p| p.release.iter().chain(p.beta.iter()).find(|e| e.sha.first().is_some_and(|s| s == sha256)).map(|e| (p, e)));
        Ok(found.next().filter(|_| found.next().is_none()))
    }

    /// Whether this is a file of a version that may do harm.
    pub fn harmful_file(&self, sha256: &str) -> bool {
        self.revoked.iter().filter(|r| r.why() == RevokedWhy::Harmful).flat_map(|r| r.sha.iter().flatten()).any(|s| s == sha256)
    }

    pub(super) fn names_harmful_files(&self) -> bool {
        self.revoked.iter().any(|r| r.why() == RevokedWhy::Harmful)
    }
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
struct State {
    /// The highest `seq` accepted, with its `generated`; 0 before the first.
    seq: u64,
    generated: i64,
    /// The `ETag` of the kept bytes, and the address that gave it: it goes back only there.
    etag: Option<String>,
    #[serde(default)]
    from: String,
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

    /// The file of the kept feed, its signature and shape checked again; one that does not pass is thrown away.
    fn kept_head(&self) -> Option<Head> {
        let bytes = self.cache.read(FEED, MAX_FEED)?;
        match open_head(&bytes, &self.keys) {
            Ok(h) => Some(h),
            Err(_) => {
                self.cache.remove(FEED);
                None
            }
        }
    }

    /// The kept feed with its shards, each checked again. None when the state says nothing about it: then nobody knows
    /// when it was checked.
    fn kept_parts(&self, head: Head, st: &State) -> Option<Kept> {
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

    /// The last feed that passed a check, of any age.
    pub(super) fn kept_feed(&self) -> Option<Feed> {
        // read without the lock, which a check holds while it waits for the site: a check that ends between the two
        // reads leaves files that do not belong together, so once more
        (0..3).find_map(|_| {
            let st = self.feed_state();
            Some(assemble(self.kept_parts(self.kept_head()?, &st)?, st.checked))
        })
    }

    /// What the last check found, without a request. "Couldn't check" when none passed in the last day (or the PC's
    /// clock went back behind it), or when its feed is over 48 hours old by now.
    pub fn last_check(&self) -> Result<Feed, Failure> {
        self.kept_feed().filter(|f| self.is_good(f)).ok_or(Failure::NOT_CHECKED)
    }

    /// Whether a kept feed still counts as a check that passed.
    pub(super) fn is_good(&self, f: &Feed) -> bool {
        let now = self.now();
        (0..=CHECK_GOOD_MS).contains(&now.saturating_sub(f.checked)) && !stale(f.generated, now)
    }

    /// The versions taken back by the last feed that passed, of whatever age and without a request: for the warning on
    /// an installed mod, which has to stay when the site cannot be reached. Of a version that is not in it nothing is
    /// known.
    pub fn known_revoked(&self) -> Vec<Revoked> {
        self.kept_feed().map(|f| f.revoked).unwrap_or_default()
    }

    /// Checks the feed: the newest one the site has, or the kept one when it was asked less than 10 minutes ago or
    /// says it is unchanged. Every failure means "not checked": what was kept is not replaced.
    pub fn check_feed(&self) -> Result<Feed, Failure> {
        let _alone = self.cache.lock("feed.lock").map_err(Failure::disk)?;
        self.cache.drop_leftovers();
        let mut st = self.feed_state();
        let now = self.now();
        let head = self.kept_head();
        let floor = floor(head.as_ref(), &st, now);
        let kept = head.and_then(|h| self.kept_parts(h, &st));
        let since = now.saturating_sub(st.asked);
        if st.asked > 0 && (0..MIN_REQUEST_MS).contains(&since) {
            match &st.failed {
                // what is left of it by now
                Some(Failure::Unavailable(Unavailable::Wait(secs))) => {
                    return Err(Failure::Unavailable(Unavailable::Wait(secs.saturating_sub(since as u64 / 1000).max(1))));
                }
                Some(f) => return Err(f.clone()),
                None => {}
            }
            if let Some(mut kept) = kept {
                if stale(kept.head.generated(), now) {
                    return Err(Failure::Untrusted(Check::Stale));
                }
                if missing(&kept) {
                    let (_, index) = self.index_with("feed")?;
                    let fetched = self.complete(&index, &mut kept)?;
                    self.keep_shards(&fetched)?;
                }
                return Ok(assemble(kept, st.checked));
            }
        }
        let (_, index) = self.index_with("feed")?;
        let etag = st.etag.clone().filter(|t| kept.is_some() && st.from == index.feed && is_etag(t));
        let mut req = Request::get(&index.feed).header("Accept", "application/json").max_response(MAX_FEED);
        if let Some(tag) = &etag {
            req = req.header("If-None-Match", tag);
        }
        // no answer at all (or a wait, when nothing was sent) is not held against the 10 minutes: "Try again" works as
        // soon as the line is back
        let resp = match self.send_over(self.feed, req) {
            Err(f @ Failure::Unavailable(Unavailable::Offline | Unavailable::Wait(_))) => return Err(f),
            other => other,
        };
        st.asked = now;
        let outcome = resp.and_then(|resp| match resp.status {
            200 => {
                let head = verify_head(&resp.body, &self.keys, floor, now).map_err(Failure::Untrusted)?;
                let mut next = Kept { head, shards: BTreeMap::new() };
                let fetched = self.complete(&index, &mut next)?;
                let tag = resp.header("etag").filter(|t| is_etag(t)).map(str::to_string);
                self.keep(&next, &resp.body, &fetched)?;
                st.seq = next.head.seq();
                st.generated = next.head.generated();
                st.etag = tag;
                st.from = index.feed.clone();
                Ok(next)
            }
            304 => {
                let mut kept = kept.filter(|_| etag.is_some()).ok_or(Failure::BAD_ANSWER)?;
                if stale(kept.head.generated(), now) {
                    return Err(Failure::Untrusted(Check::Stale));
                }
                let fetched = self.complete(&index, &mut kept)?;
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
                // the 10 minutes hold for a host that asks for a shorter wait too
                let f = match f {
                    Failure::Unavailable(Unavailable::Wait(secs)) => Failure::Unavailable(Unavailable::Wait(secs.max(MIN_REQUEST_MS as u64 / 1000))),
                    f => f,
                };
                st.failed = Some(f.clone());
                let _ = self.keep_state(&st);
                Err(f)
            }
        }
    }

    /// Fetches every shard of the index that is not held, each checked against it. One that cannot be had or
    /// does not check fails the whole check. Returns the fetched files, to be kept once everything passed: a failed
    /// check leaves what was held as it was.
    fn complete(&self, index: &Index, kept: &mut Kept) -> Result<Vec<(String, Vec<u8>)>, Failure> {
        let mut fetched = Vec::new();
        let Head::Split { seq, generated, shards } = &kept.head else { return Ok(fetched) };
        for r in shards {
            if kept.shards.contains_key(&r.n) {
                continue;
            }
            // one the disk has from before, of the same bytes
            if let Some(s) = self.kept_shard(r, *seq, *generated) {
                kept.shards.insert(r.n.clone(), s);
                continue;
            }
            let url = index.shard.replace("{shard}", &r.n);
            let resp = match self.send_over(self.feed, Request::get(&url).header("Accept", "application/json").max_response(r.size)) {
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

    /// Writes the feed that just passed, its shards first and the shards it no longer lists removed last. The state is
    /// written after it, so a crash in between leaves files that are not used rather than a state without them.
    fn keep(&self, next: &Kept, bytes: &[u8], fetched: &[(String, Vec<u8>)]) -> Result<(), Failure> {
        self.keep_shards(fetched)?;
        self.cache.write(FEED, bytes).map_err(Failure::disk)?;
        let listed: BTreeSet<String> = match &next.head {
            Head::Split { shards, .. } => shards.iter().map(|r| format!("{}.json", r.n)).collect(),
            Head::Whole { .. } => BTreeSet::new(),
        };
        for name in self.cache.names(SHARDS) {
            if !listed.contains(&name) {
                self.cache.remove(&format!("{SHARDS}/{name}"));
            }
        }
        Ok(())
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

/// An `ETag` as HTTP writes one: quoted, printable, short. Anything else is not sent back.
pub(super) fn is_etag(tag: &str) -> bool {
    let quoted = tag.strip_prefix("W/").unwrap_or(tag);
    (2..=200).contains(&quoted.len()) && quoted.starts_with('"') && quoted.ends_with('"') && tag.bytes().all(|b| (0x20..=0x7e).contains(&b))
}

fn missing(kept: &Kept) -> bool {
    match &kept.head {
        Head::Whole { .. } => false,
        Head::Split { shards, .. } => shards.iter().any(|r| !kept.shards.contains_key(&r.n)),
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
