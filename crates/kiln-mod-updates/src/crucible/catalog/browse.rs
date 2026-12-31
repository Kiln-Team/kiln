//! Reading the catalog for the launcher's pages: the list with its filters, a project's page, its versions, and the
//! modpacks (the contract's section 2). For showing only: an install goes by the signed records ([`super::install`]).
//!
//! - An answer is used for a minute to an hour, then asked for again with its `ETag`. When the site cannot be asked, the
//!   last answer to exactly that question is given with its age ([`Got::as_of`]), never as if it were new.
//! - What breaks a rule of the document is no answer ("couldn't check"); fields and words Kiln does not know are fine.
//! - A picture is an address of the site's own file host with a hash in it, or nothing. A link is a plain https address.
//! - A request says what is looked for: words, filters, the mod API of the player's Kiln, an address. Nothing else.

use super::cache::BROWSE;
use super::envelope::{is_project_id, is_slug, is_version_id, required};
use super::{Client, Failure, MAX_ANSWER, Unavailable, project_address};
use crate::net::policy;
use crate::semver::SemVersion;
use crate::util::{one_line, parse_rfc3339, rfc3339};
use crate::{Error, Result};
use serde::{Deserialize, Deserializer, Serialize, de::DeserializeOwned, de::Error as _};
use serde_json::Value;
use std::collections::BTreeMap;

const MINUTE: i64 = 60;
/// Cards on one page of the list.
const CARDS: usize = 20;
/// Versions on one page of a project's list.
const VERSIONS: usize = 20;
/// Add-ons on a mod's page.
const ADDONS: usize = 50;
/// Versions on one page of the changelog: each is a request of its own.
const CHANGES: usize = 5;
/// The longest cursor taken back from a page.
const MAX_CURSOR: usize = 2048;
/// The pages of modpacks the site gives.
const PACK_PAGES: u32 = 50;

// ---------------------------------------------------------------------------------------------- an answer

/// Why the site could not be read, for the page's own words.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Trouble {
    pub why: &'static str,
    /// Seconds until the site may be asked again.
    pub retry_after: Option<u64>,
    /// The oldest Kiln the site still serves.
    pub min: Option<String>,
}

impl Trouble {
    fn of(why: &'static str) -> Trouble {
        Trouble { why, retry_after: None, min: None }
    }

    /// From a word of [`Failure::reason`] alone.
    pub fn of_reason(reason: &str) -> Trouble {
        let known = ["offline", "server", "closed", "wait", "update-kiln", "not-found", "gone"].into_iter().find(|w| *w == reason);
        Trouble::of(known.unwrap_or(if reason == "no-catalog" { "closed" } else { "bad-answer" }))
    }

    /// The page of a list that a cursor names is gone.
    fn bad_cursor() -> Trouble {
        Trouble::of("bad-cursor")
    }
}

impl From<Failure> for Trouble {
    fn from(f: Failure) -> Trouble {
        match f {
            Failure::Unavailable(Unavailable::Offline) => Trouble::of("offline"),
            Failure::Unavailable(Unavailable::Server(_)) => Trouble::of("server"),
            Failure::Unavailable(Unavailable::Closed(_) | Unavailable::NoCatalog) => Trouble::of("closed"),
            Failure::Unavailable(Unavailable::Wait(secs)) => Trouble { retry_after: Some(secs), ..Trouble::of("wait") },
            Failure::NotFound => Trouble::of("not-found"),
            Failure::Gone => Trouble::of("gone"),
            Failure::UpdateKiln { min } => Trouble { min: Some(min), ..Trouble::of("update-kiln") },
            Failure::Unavailable(Unavailable::BadAnswer | Unavailable::NotChecked) | Failure::Untrusted(_) | Failure::Canceled | Failure::Disk(_) => {
                Trouble::of("bad-answer")
            }
        }
    }
}

/// What the site says, or said.
#[derive(Debug, Clone, PartialEq)]
pub struct Got<T> {
    pub data: T,
    /// None: the site's word of the last minutes. Else it could not be asked now ([`Got::trouble`]) and this is what it
    /// said then (RFC 3339).
    pub as_of: Option<String>,
    pub trouble: Option<Trouble>,
}

impl<T> Got<T> {
    fn new(data: T) -> Got<T> {
        Got { data, as_of: None, trouble: None }
    }

    fn map<U>(self, f: impl FnOnce(T) -> U) -> Got<U> {
        Got { data: f(self.data), as_of: self.as_of, trouble: self.trouble }
    }
}

pub type Read<T> = std::result::Result<Got<T>, Trouble>;

/// An answer on the disk.
#[derive(Serialize, Deserialize)]
struct Kept {
    path: String,
    /// The API that gave it: an `ETag` goes back only there.
    base: String,
    etag: Option<String>,
    /// When the site last said that this is its answer.
    checked: i64,
    body: Value,
}

// ---------------------------------------------------------------------------------------------- fields

fn line<'de, D: Deserializer<'de>>(d: D) -> std::result::Result<String, D::Error> {
    Ok(one_line(&String::deserialize(d)?, 300))
}

fn date<'de, D: Deserializer<'de>>(d: D) -> std::result::Result<String, D::Error> {
    let text = String::deserialize(d)?;
    if parse_rfc3339(&text).is_some() { Ok(text) } else { Err(D::Error::custom("not a time")) }
}

fn date_or_none<'de, D: Deserializer<'de>>(d: D) -> std::result::Result<Option<String>, D::Error> {
    match Option::<String>::deserialize(d)? {
        Some(text) if parse_rfc3339(&text).is_none() => Err(D::Error::custom("not a time")),
        text => Ok(text),
    }
}

/// A picture's address as the page may load it: [`super::PICTURES`] or a modpack's icon, and a sha256.
fn is_picture(url: &str) -> bool {
    [super::PICTURES, "https://cdn.frostdev.io/i/"].iter().any(|at| url.strip_prefix(at).is_some_and(crate::release_binding::is_sha256_hex))
}

/// A picture on any other address (a closed site's, a local service's) is none.
fn picture<'de, D: Deserializer<'de>>(d: D) -> std::result::Result<Option<String>, D::Error> {
    Ok(Option::<String>::deserialize(d)?.filter(|url| is_picture(url)))
}

/// An address a click may open in the browser: plain https with a host and no name in it.
fn is_link(url: &str) -> bool {
    url.len() <= 300 && policy::parse_url(url.split('#').next().unwrap_or_default()).is_ok()
        && url.bytes().all(|b| (0x21..=0x7e).contains(&b))
}

fn link<'de, D: Deserializer<'de>>(d: D) -> std::result::Result<Option<String>, D::Error> {
    Ok(Option::<String>::deserialize(d)?.filter(|url| is_link(url)))
}

/// Something with a picture in it: none without one.
fn pictured<'de, D: Deserializer<'de>, T: Deserialize<'de> + Pictured>(d: D) -> std::result::Result<Option<T>, D::Error> {
    Ok(Option::<T>::deserialize(d)?.filter(Pictured::is_shown))
}

trait Pictured {
    fn is_shown(&self) -> bool;
}

/// Something beside a page, which is there without it: a site that does not say it yet, or says it in a way Kiln cannot
/// read, has none of it.
trait Beside: DeserializeOwned {
    fn is_whole(&self) -> bool;

    fn read(v: Value) -> Option<Self> {
        Self::deserialize(v).ok().filter(Self::is_whole)
    }
}

fn beside<'de, D: Deserializer<'de>, T: Beside>(d: D) -> std::result::Result<Option<T>, D::Error> {
    Ok(T::read(Value::deserialize(d)?))
}

fn all_beside<'de, D: Deserializer<'de>, T: Beside>(d: D) -> std::result::Result<Vec<T>, D::Error> {
    let Value::Array(list) = Value::deserialize(d)? else { return Ok(Vec::new()) };
    Ok(list.into_iter().take(ADDONS).filter_map(T::read).collect())
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Person {
    pub id: String,
    #[serde(deserialize_with = "line")]
    pub name: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct TeamRef {
    pub slug: String,
    #[serde(deserialize_with = "line")]
    pub name: String,
    #[serde(default, deserialize_with = "picture")]
    pub icon: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct KindLabel {
    pub id: String,
    #[serde(deserialize_with = "line")]
    pub label: String,
    #[serde(default)]
    pub needs: Option<String>,
    #[serde(default)]
    pub kiln_min: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Compat {
    pub state: String,
    #[serde(default)]
    pub kiln: Option<String>,
    #[serde(default)]
    pub api: Option<String>,
    #[serde(default)]
    pub at: Option<String>,
    #[serde(default)]
    pub reason: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Latest {
    pub id: String,
    #[serde(deserialize_with = "line")]
    pub version: String,
    pub channel: String,
    #[serde(deserialize_with = "required")]
    pub api: Option<String>,
    pub builds: Vec<String>,
    pub compat: Compat,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Cover {
    pub thumb: String,
    pub width: u32,
    pub height: u32,
}

impl Pictured for Cover {
    fn is_shown(&self) -> bool {
        is_picture(&self.thumb)
    }
}

/// The mod another one is an add-on of.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct MainMod {
    pub id: String,
    pub slug: String,
    #[serde(deserialize_with = "line")]
    pub title: String,
    #[serde(default, deserialize_with = "picture")]
    pub icon: Option<String>,
}

impl Beside for MainMod {
    fn is_whole(&self) -> bool {
        is_project_id(&self.id) && is_slug(&self.slug)
    }
}

/// What an install of an add-on brings now.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct AddonVersion {
    pub id: String,
    #[serde(deserialize_with = "line")]
    pub version: String,
    pub channel: String,
    #[serde(default)]
    pub size: Option<u64>,
    pub side: String,
    #[serde(default)]
    pub api: Option<String>,
}

/// An add-on on its main mod's page.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Addon {
    #[serde(flatten)]
    pub about: MainMod,
    #[serde(deserialize_with = "line")]
    pub summary: String,
    pub adult: bool,
    #[serde(default)]
    pub owner: Option<Person>,
    #[serde(default)]
    pub team: Option<TeamRef>,
    pub version: AddonVersion,
}

impl Beside for Addon {
    fn is_whole(&self) -> bool {
        self.about.is_whole() && is_version_id(&self.version.id)
    }
}

/// One card of the list.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Card {
    pub id: String,
    pub slug: String,
    #[serde(deserialize_with = "line")]
    pub title: String,
    #[serde(deserialize_with = "line")]
    pub summary: String,
    #[serde(deserialize_with = "picture")]
    pub icon: Option<String>,
    #[serde(default, deserialize_with = "pictured")]
    pub cover: Option<Cover>,
    #[serde(deserialize_with = "required")]
    pub owner: Option<Person>,
    #[serde(deserialize_with = "required")]
    pub team: Option<TeamRef>,
    pub kinds: Vec<KindLabel>,
    pub sides: Vec<String>,
    pub categories: Vec<String>,
    pub adult: bool,
    pub downloads: u64,
    #[serde(default)]
    pub upvotes: u64,
    #[serde(default)]
    pub comments: u64,
    #[serde(deserialize_with = "date_or_none")]
    pub published: Option<String>,
    #[serde(deserialize_with = "date")]
    pub updated: String,
    #[serde(deserialize_with = "required")]
    pub latest: Option<Latest>,
    #[serde(default, rename = "addonOf", deserialize_with = "beside")]
    pub addon_of: Option<MainMod>,
}

impl Card {
    fn is_whole(&self) -> bool {
        is_project_id(&self.id) && is_slug(&self.slug) && self.latest.as_ref().is_none_or(|l| is_version_id(&l.id))
    }
}

/// The Kiln "Works with my Kiln" was asked with.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Works {
    pub kiln: String,
    pub api: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct CardPage {
    pub mods: Vec<Card>,
    pub next: Option<String>,
    /// None: it was not asked for, or that Kiln cannot be told: the list is of every mod.
    pub works: Option<Works>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Count {
    pub id: String,
    pub count: u64,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Facets {
    pub kinds: Vec<Count>,
    pub sides: Vec<Count>,
    pub categories: Vec<Count>,
    pub builds: Vec<Count>,
    #[serde(default, skip_deserializing)]
    pub works: Option<Works>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Category {
    pub id: String,
    #[serde(deserialize_with = "line")]
    pub label: String,
    #[serde(deserialize_with = "required")]
    pub parent: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct GameBuild {
    pub id: String,
    pub side: String,
    pub steam: u64,
    #[serde(deserialize_with = "line")]
    pub label: String,
    #[serde(deserialize_with = "date_or_none")]
    pub released: Option<String>,
    pub kiln_support: String,
}

/// The filters' words.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct Lists {
    pub kinds: Vec<KindLabel>,
    pub categories: Vec<Category>,
    pub builds: Vec<GameBuild>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Picture {
    pub id: String,
    pub url: String,
    pub thumb: String,
    pub width: u32,
    pub height: u32,
    /// Older servers and static images have only the still fields.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub video: Option<String>,
    #[serde(default, rename = "durationMs", skip_serializing_if = "Option::is_none")]
    pub duration_ms: Option<u32>,
    #[serde(default)]
    pub caption: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Banner {
    pub url: String,
    pub width: u32,
    pub height: u32,
}

impl Pictured for Banner {
    fn is_shown(&self) -> bool {
        is_picture(&self.url)
    }
}

/// A version as lists and pages show it.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct VersionShort {
    pub id: String,
    #[serde(deserialize_with = "line")]
    pub version: String,
    pub channel: String,
    #[serde(deserialize_with = "date_or_none")]
    pub published: Option<String>,
    #[serde(deserialize_with = "required")]
    pub api: Option<String>,
    pub builds: Vec<String>,
    pub side: String,
    pub compat: Compat,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Licence {
    #[serde(deserialize_with = "required")]
    pub spdx: Option<String>,
    #[serde(deserialize_with = "line")]
    pub name: String,
    #[serde(deserialize_with = "link")]
    pub url: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Member {
    pub user: Person,
    pub role: String,
    #[serde(default)]
    pub credit: Option<String>,
}

/// The links of a project's page Kiln knows.
const LINKS: [&str; 6] = ["source", "issues", "wiki", "discord", "donate", "homepage"];

/// A project's page.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Page {
    #[serde(flatten)]
    pub card: Card,
    /// Markdown.
    pub body: String,
    #[serde(default, deserialize_with = "pictured")]
    pub banner: Option<Banner>,
    pub images: Vec<Picture>,
    pub links: BTreeMap<String, Option<String>>,
    pub licence: Licence,
    pub members: Vec<Member>,
    #[serde(deserialize_with = "required")]
    pub latest_release: Option<VersionShort>,
    #[serde(deserialize_with = "required")]
    pub latest_beta: Option<VersionShort>,
    #[serde(deserialize_with = "date")]
    pub created: String,
    #[serde(default, deserialize_with = "all_beside")]
    pub addons: Vec<Addon>,
    /// Its page for the browser.
    #[serde(default, skip_deserializing)]
    pub page: String,
}

/// One line of a project's versions.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct VersionLine {
    #[serde(flatten)]
    pub about: VersionShort,
    pub downloads: u64,
    pub size: u64,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct VersionPage {
    pub versions: Vec<VersionLine>,
    pub next: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Ref {
    pub id: String,
    pub slug: String,
    #[serde(deserialize_with = "line")]
    pub title: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct External {
    #[serde(deserialize_with = "line")]
    pub name: String,
    pub url: String,
}

impl Pictured for External {
    fn is_shown(&self) -> bool {
        is_link(&self.url)
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Need {
    /// `required`, `optional` or `incompatible`.
    #[serde(rename = "type")]
    pub kind_of: String,
    pub kind: String,
    #[serde(rename = "mod")]
    pub mod_id: String,
    pub range: String,
    #[serde(deserialize_with = "line")]
    pub name: String,
    #[serde(deserialize_with = "required")]
    pub project: Option<Ref>,
    #[serde(default, deserialize_with = "pictured")]
    pub external: Option<External>,
    #[serde(default)]
    pub note: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct FileLine {
    pub role: String,
    #[serde(deserialize_with = "line")]
    pub name: String,
    pub size: u64,
    /// Of an optional file, as its record has them.
    #[serde(default, deserialize_with = "super::record::title")]
    pub title: Option<String>,
    #[serde(default, deserialize_with = "super::record::about")]
    pub about: Option<String>,
    /// Kiln can install the optional file: the site names its mods.
    #[serde(default, rename(deserialize = "mods"), deserialize_with = "names_mods")]
    pub installs: bool,
}

fn names_mods<'de, D: Deserializer<'de>>(d: D) -> std::result::Result<bool, D::Error> {
    Ok(serde_json::Value::deserialize(d)?.as_array().is_some_and(|mods| !mods.is_empty()))
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Review {
    pub state: String,
    #[serde(default)]
    pub scanned_at: Option<String>,
    #[serde(default)]
    pub reviewed_at: Option<String>,
    pub facts: Vec<super::answers::Fact>,
}

/// One version's page.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct VersionView {
    #[serde(flatten)]
    pub about: VersionShort,
    pub project: Ref,
    pub state: String,
    /// Markdown.
    pub changelog: String,
    pub files: Vec<FileLine>,
    pub parts: Vec<super::answers::ShownPart>,
    pub deps: Vec<Need>,
    pub downloads: u64,
    pub checks: super::answers::Checks,
    pub review: Review,
}

/// What one version changed. `changelog`: Markdown; None: it could not be read now.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct Changes {
    pub id: String,
    pub version: String,
    pub channel: String,
    pub published: Option<String>,
    pub changelog: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct ChangesPage {
    pub entries: Vec<Changes>,
    pub next: Option<String>,
}

/// One modpack.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct PackCard {
    pub id: String,
    pub slug: String,
    #[serde(deserialize_with = "line")]
    pub title: String,
    #[serde(deserialize_with = "line")]
    pub summary: String,
    #[serde(deserialize_with = "picture")]
    pub icon: Option<String>,
    pub tags: Vec<String>,
    #[serde(deserialize_with = "required")]
    pub owner: Option<Person>,
    pub upvotes: u64,
    pub comments: u64,
    pub installs: u64,
    pub mods: u64,
    pub builds: Vec<u64>,
    pub server_pack: bool,
    /// The newest version's id.
    #[serde(deserialize_with = "required")]
    pub latest: Option<String>,
    #[serde(deserialize_with = "date")]
    pub created: String,
    #[serde(deserialize_with = "date")]
    pub updated: String,
    #[serde(default, skip_deserializing)]
    pub page: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct PackPage {
    pub packs: Vec<PackCard>,
    pub next: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct PackVersion {
    pub id: String,
    pub number: u64,
    #[serde(deserialize_with = "line")]
    pub version: String,
    #[serde(default)]
    pub changes: Option<String>,
    pub size: u64,
    pub installs: u64,
    #[serde(default)]
    pub kiln: Option<String>,
    #[serde(default)]
    pub api: Option<String>,
    #[serde(deserialize_with = "date_or_none")]
    pub published: Option<String>,
    pub status: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct Pack {
    #[serde(flatten)]
    pub card: PackCard,
    /// Markdown.
    pub body: String,
    pub newest: Option<PackVersion>,
}

// ---------------------------------------------------------------------------------------------- questions

/// The list's filters. An empty one is no filter.
#[derive(Debug, Clone, Default, PartialEq, Eq, Deserialize)]
#[serde(rename_all = "camelCase", default)]
pub struct Query {
    pub q: String,
    pub kind: Vec<String>,
    pub side: Option<String>,
    pub category: Vec<String>,
    pub build: Option<String>,
    /// "Works with my Kiln".
    pub works: bool,
    /// Also mods whose latest version failed a later check.
    pub stale: bool,
    pub hide_adult: bool,
    pub sort: Option<String>,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Deserialize)]
#[serde(default)]
pub struct PackQuery {
    pub q: String,
    pub tags: Vec<String>,
    pub side: Option<String>,
    pub server: bool,
    /// `lt10`, `10-30` or `30+` mods.
    pub size: Option<String>,
    pub sort: Option<String>,
}

/// One question to the site; its address tells it from every other.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Question {
    path: String,
    works: Option<Works>,
}

impl Question {
    /// The same for the same question.
    pub fn key(&self) -> &str {
        &self.path
    }

    /// The Kiln its answer is said to be for.
    pub fn kiln(&self) -> Option<&str> {
        self.works.as_ref().map(|w| w.kiln.as_str())
    }
}

/// Text as part of an address's query.
fn escaped(text: &str) -> String {
    text.bytes().map(|b| if b.is_ascii_alphanumeric() || b"-_.~".contains(&b) { (b as char).to_string() } else { format!("%{b:02X}") }).collect()
}

struct Address(String);

impl Address {
    fn add(&mut self, name: &str, value: &str) {
        let mark = if self.0.contains('?') { '&' } else { '?' };
        self.0 += &format!("{mark}{name}={}", escaped(value));
    }

    /// Words of the site's own, none of which may be anything else.
    fn words(&mut self, name: &str, words: &[String]) -> Result<()> {
        let is_word = |w: &String| (1..=32).contains(&w.len()) && !w.starts_with('-') && w.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-');
        if words.len() > 8 || !words.iter().all(is_word) {
            return Err(Error::invalid(format!("That is not a filter: {name}")));
        }
        if !words.is_empty() {
            let mut words = words.to_vec();
            words.sort();
            words.dedup();
            self.add(name, &words.join(","));
        }
        Ok(())
    }

    fn word(&mut self, name: &str, word: &Option<String>, known: &[&str]) -> Result<()> {
        match word {
            Some(w) if !known.contains(&w.as_str()) => Err(Error::invalid(format!("That is not a filter: {name}"))),
            Some(w) => {
                self.add(name, w);
                Ok(())
            }
            None => Ok(()),
        }
    }

    fn text(&mut self, q: &str) {
        let q: String = q.split_whitespace().collect::<Vec<_>>().join(" ").chars().take(200).collect();
        if !q.trim().is_empty() {
            self.add("q", q.trim());
        }
    }
}

const SIDES: [&str; 2] = ["client", "server"];
const SORTS: [&str; 8] = ["relevance", "downloads", "updated", "new", "name", "trending", "popular", "upvotes"];
const PACK_SORTS: [&str; 4] = ["top", "new", "updated", "installs"];

impl Query {
    fn address(&self, to: &str, works: &Option<Works>) -> Result<Address> {
        let mut at = Address(to.to_string());
        at.text(&self.q);
        at.words("kind", &self.kind)?;
        at.words("category", &self.category)?;
        at.word("side", &self.side, &SIDES)?;
        if let Some(build) = &self.build {
            at.words("build", std::slice::from_ref(build))?;
        }
        if let Some(works) = works {
            at.add("api", &works.api);
        }
        if self.stale {
            at.add("compat", "all");
        }
        if self.hide_adult {
            at.add("adult", "hide");
        }
        Ok(at)
    }

    /// A page of the list. `kiln`: the target's, where it can be told. A later page is asked for with the Kiln of the
    /// first: a cursor holds for its own question alone.
    pub fn page(&self, kiln: Option<Works>, cursor: Option<&str>) -> Result<Question> {
        let (works, cursor) = match cursor {
            Some(c) => {
                let (works, cursor) = opened(c).ok_or_else(|| Error::invalid("That is not a page of the list."))?;
                (works.filter(|_| self.works), Some(cursor))
            }
            None => (kiln.filter(|k| self.works && SemVersion::try_parse(&k.api).is_some()), None),
        };
        let mut at = self.address("/mods", &works)?;
        at.word("sort", &self.sort, &SORTS)?;
        at.add("limit", &CARDS.to_string());
        if let Some(c) = cursor {
            at.add("cursor", c);
        }
        Ok(Question { path: at.0, works })
    }

    /// The counts of the same filters.
    pub fn counts(&self, kiln: Option<Works>) -> Result<Question> {
        let works = kiln.filter(|k| self.works && SemVersion::try_parse(&k.api).is_some());
        Ok(Question { path: self.address("/mods/facets", &works)?.0, works })
    }
}

/// A cursor as the page holds it: the Kiln its list was asked with, and the site's own.
fn wrapped(works: &Option<Works>, cursor: String) -> String {
    let (kiln, api) = works.as_ref().map_or(("", ""), |w| (w.kiln.as_str(), w.api.as_str()));
    format!("{kiln}|{api}|{cursor}")
}

fn opened(cursor: &str) -> Option<(Option<Works>, &str)> {
    let mut parts = cursor.splitn(3, '|');
    let (kiln, api, cursor) = (parts.next()?, parts.next()?, parts.next()?);
    let works = (!api.is_empty()).then(|| Works { kiln: kiln.into(), api: api.into() });
    let fine = works.as_ref().is_none_or(|w| SemVersion::try_parse(&w.api).is_some());
    (fine && !cursor.is_empty() && cursor.len() <= MAX_CURSOR).then_some((works, cursor))
}

impl PackQuery {
    pub fn page(&self, cursor: Option<&str>) -> Result<Question> {
        let mut at = Address("/search".to_string());
        at.text(&self.q);
        at.words("tags", &self.tags)?;
        at.word("side", &self.side, &SIDES)?;
        if self.server {
            at.add("server", "1");
        }
        at.word("mods", &self.size, &["lt10", "10-30", "30+"])?;
        at.word("sort", &self.sort, &PACK_SORTS)?;
        if let Some(c) = cursor {
            let page = c.parse::<u32>().ok().filter(|p| (2..=PACK_PAGES).contains(p)).ok_or_else(|| Error::invalid("That is not a page of the list."))?;
            at.add("page", &page.to_string());
        }
        Ok(Question { path: at.0, works: None })
    }
}

/// A modpack by its id or its page's name.
fn pack_address(id_or_slug: &str) -> std::result::Result<String, Trouble> {
    if super::envelope::is_id(id_or_slug, "pck_") {
        return Ok(id_or_slug.to_string());
    }
    let slug = id_or_slug.to_ascii_lowercase();
    if is_slug(&slug) { Ok(slug) } else { Err(Trouble::from(Failure::NotFound)) }
}

// ---------------------------------------------------------------------------------------------- the reads

#[derive(Deserialize)]
struct CardsAnswer {
    mods: Vec<Card>,
    #[serde(deserialize_with = "required")]
    next: Option<String>,
}

#[derive(Deserialize)]
struct LinesAnswer {
    versions: Vec<VersionLine>,
    #[serde(deserialize_with = "required")]
    next: Option<String>,
}

#[derive(Deserialize)]
struct PacksAnswer {
    packs: Vec<PackCard>,
    page: u32,
    more: bool,
}

#[derive(Deserialize)]
struct PackBody {
    #[serde(flatten)]
    card: PackCard,
    body: String,
}

#[derive(Deserialize)]
struct PackAnswer {
    pack: PackBody,
    #[serde(deserialize_with = "required")]
    latest: Option<PackVersion>,
}

#[derive(Deserialize)]
struct PackVersionsAnswer {
    versions: Vec<PackVersion>,
}

fn is_pack(p: &PackCard) -> bool {
    super::envelope::is_id(&p.id, "pck_") && is_slug(&p.slug) && p.latest.as_deref().is_none_or(is_pack_version)
}

fn is_pack_version(id: &str) -> bool {
    super::envelope::is_id(id, "pv_")
}

fn with_page(p: PackCard) -> PackCard {
    PackCard { page: format!("https://kiln.nexus/packs/{}", p.slug), ..p }
}

/// Whether a cursor of the site's can be given back to it.
fn is_cursor(next: &Option<String>) -> bool {
    next.as_ref().is_none_or(|c| !c.is_empty() && c.len() <= MAX_CURSOR)
}

impl Client<'_> {
    /// An answer of the last `fresh` seconds, else the site's now, else the last one with its age. `fits` rejects one
    /// that is not about what was asked for.
    fn read<T: DeserializeOwned>(&self, path: &str, fresh: i64, fits: impl Fn(&T) -> bool) -> Read<T> {
        let name = format!("browse/{}.json", &crate::hash::sha256_hex(path.as_bytes())[..32]);
        let now = self.now();
        let mut kept: Option<(Kept, T)> = self.cache.read_json::<Kept>(&name, 2 * MAX_ANSWER).filter(|k| k.path == path)
            .and_then(|k| T::deserialize(&k.body).ok().filter(&fits).map(|v| (k, v)));
        if let Some((_, v)) = kept.take_if(|(k, _)| (0..fresh * 1000).contains(&now.saturating_sub(k.checked))) {
            return Ok(Got::new(v));
        }
        let tag = kept.as_ref().and_then(|(k, _)| Some((k.base.as_str(), k.etag.as_deref()?)));
        let failure = match self.api_ask(path, tag, |status| matches!(status, 200 | 304 | 400)) {
            Ok((base, resp)) => match (resp.status, kept.take()) {
                (200, old) => match serde_json::from_slice::<Value>(&resp.body).ok().and_then(|body| Some((T::deserialize(&body).ok().filter(&fits)?, body))) {
                    Some((v, body)) => {
                        let etag = resp.header("etag").filter(|t| super::feed::is_etag(t)).map(str::to_string);
                        self.keep_answer(&name, &Kept { path: path.to_string(), base, etag, checked: now, body });
                        return Ok(Got::new(v));
                    }
                    None => {
                        kept = old;
                        Failure::BAD_ANSWER
                    }
                },
                (304, Some((k, v))) => {
                    self.keep_answer(&name, &Kept { checked: now, ..k });
                    return Ok(Got::new(v));
                }
                (400, old) if serde_json::from_slice::<Value>(&resp.body).is_ok_and(|b| b["error"] == "bad-cursor") => {
                    drop(old);
                    self.cache.remove(&name);
                    return Err(Trouble::bad_cursor());
                }
                (_, old) => {
                    kept = old;
                    Failure::BAD_ANSWER
                }
            },
            Err(f) => f,
        };
        match (failure, kept) {
            // the site's own word on it: nothing older is shown
            (f @ (Failure::NotFound | Failure::Gone), _) => {
                self.cache.remove(&name);
                Err(f.into())
            }
            (f @ Failure::UpdateKiln { .. }, _) | (f, None) => Err(f.into()),
            (f, Some((k, v))) => Ok(Got { data: v, as_of: Some(rfc3339(k.checked / 1000)), trouble: Some(f.into()) }),
        }
    }

    /// Only to be quicker, and to have something without a connection: a disk that refuses is no failure.
    fn keep_answer(&self, name: &str, kept: &Kept) {
        let _ = self.cache.write_json(name, kept);
        self.cache.trim("browse", &BROWSE);
    }

    /// Whether the catalog is there, and whether it has modpacks.
    pub fn browse_open(&self) -> std::result::Result<bool, Trouble> {
        self.index_with("mods")?;
        Ok(self.index_with("packs").is_ok())
    }

    pub fn browse_lists(&self) -> Read<Lists> {
        #[derive(Deserialize)]
        struct Kinds {
            kinds: Vec<KindLabel>,
        }
        #[derive(Deserialize)]
        struct Categories {
            categories: Vec<Category>,
        }
        #[derive(Deserialize)]
        struct Builds {
            builds: Vec<GameBuild>,
        }
        let kinds = self.read("/kinds", 60 * MINUTE, |_: &Kinds| true)?;
        let categories = self.read("/categories", 60 * MINUTE, |_: &Categories| true)?;
        let builds = self.read("/game-builds", 60 * MINUTE, |_: &Builds| true)?;
        // the oldest of the three is what the whole is as old as
        let as_of = [&kinds.as_of, &categories.as_of, &builds.as_of].into_iter().flatten().min().cloned();
        let trouble = kinds.trouble.or(categories.trouble).or(builds.trouble);
        Ok(Got { data: Lists { kinds: kinds.data.kinds, categories: categories.data.categories, builds: builds.data.builds }, as_of, trouble })
    }

    /// A page of the list ([`Query::page`]).
    pub fn browse(&self, asked: &Question) -> Read<CardPage> {
        let fits = |a: &CardsAnswer| a.mods.len() <= CARDS && a.mods.iter().all(Card::is_whole) && is_cursor(&a.next);
        let got = self.read(&asked.path, MINUTE, fits)?;
        Ok(got.map(|a| CardPage { mods: a.mods, next: a.next.map(|c| wrapped(&asked.works, c)), works: asked.works.clone() }))
    }

    /// [`Query::counts`].
    pub fn browse_counts(&self, asked: &Question) -> Read<Facets> {
        Ok(self.read(&asked.path, 5 * MINUTE, |_: &Facets| true)?.map(|f| Facets { works: asked.works.clone(), ..f }))
    }

    /// A project's page, by its id or slug.
    pub fn browse_project(&self, id_or_slug: &str) -> Read<Page> {
        let asked = project_address(id_or_slug)?;
        let got = self.read(&format!("/projects/{asked}"), MINUTE, |p: &Page| {
            p.card.is_whole() && (p.card.id == asked || p.card.slug == asked)
                && p.latest_release.iter().chain(&p.latest_beta).all(|v| is_version_id(&v.id))
        })?;
        Ok(got.map(|mut p| {
            p.page = format!("https://kiln.nexus/mods/{}", p.card.slug);
            p.images.retain(|i| is_picture(&i.url) && is_picture(&i.thumb));
            for image in &mut p.images {
                let valid = image.video.as_deref().and_then(|v| v.strip_prefix(super::PICTURES))
                    .is_some_and(crate::release_binding::is_sha256_hex);
                if !valid || !matches!(image.duration_ms, Some(100..=15_000)) {
                    image.video = None;
                    image.duration_ms = None;
                }
            }
            p.links.retain(|name, url| LINKS.contains(&name.as_str()) && url.as_deref().is_some_and(is_link));
            p
        }))
    }

    /// A project's versions, the newest first.
    pub fn browse_versions(&self, project: &str, cursor: Option<&str>) -> Read<VersionPage> {
        self.lines(project, VERSIONS, cursor)
    }

    fn lines(&self, project: &str, limit: usize, cursor: Option<&str>) -> Read<VersionPage> {
        let mut at = Address(format!("/projects/{}/versions", project_address(project)?));
        at.add("limit", &limit.to_string());
        if let Some(c) = cursor {
            if c.is_empty() || c.len() > MAX_CURSOR {
                return Err(Trouble::bad_cursor());
            }
            at.add("cursor", c);
        }
        let fits = |a: &LinesAnswer| a.versions.len() <= limit && a.versions.iter().all(|v| is_version_id(&v.about.id)) && is_cursor(&a.next);
        Ok(self.read(&at.0, MINUTE, fits)?.map(|a| VersionPage { versions: a.versions, next: a.next }))
    }

    /// One version's page.
    pub fn browse_version(&self, mv: &str) -> Read<VersionView> {
        if !is_version_id(mv) {
            return Err(Failure::NotFound.into());
        }
        self.read(&format!("/mod-versions/{mv}"), 5 * MINUTE, |v: &VersionView| v.about.id == mv && is_project_id(&v.project.id))
    }

    /// What the versions changed, a few at a time: the site has each text on its version's own page.
    pub fn browse_changes(&self, project: &str, cursor: Option<&str>) -> Read<ChangesPage> {
        let got = self.lines(project, CHANGES, cursor)?;
        let texts: Vec<Option<String>> = std::thread::scope(|s| {
            let asked: Vec<_> = got.data.versions.iter().map(|v| s.spawn(|| self.browse_version(&v.about.id).ok().map(|v| v.data.changelog))).collect();
            asked.into_iter().map(|t| t.join().ok().flatten()).collect()
        });
        Ok(got.map(|page| ChangesPage {
            entries: page.versions.into_iter().zip(texts).map(|(v, changelog)| Changes {
                id: v.about.id, version: v.about.version, channel: v.about.channel, published: v.about.published, changelog,
            }).collect(),
            next: page.next,
        }))
    }

    /// A page of the modpacks ([`PackQuery::page`]).
    pub fn browse_packs(&self, asked: &Question) -> Read<PackPage> {
        self.index_with("packs")?;
        let got = self.read(&asked.path, MINUTE, |a: &PacksAnswer| a.packs.iter().all(is_pack))?;
        Ok(got.map(|a| PackPage {
            next: (a.more && a.page < PACK_PAGES).then(|| (a.page + 1).to_string()),
            packs: a.packs.into_iter().map(with_page).collect(),
        }))
    }

    pub fn browse_pack(&self, id_or_slug: &str) -> Read<Pack> {
        let asked = pack_address(id_or_slug)?;
        self.index_with("packs")?;
        // (a pack's earlier name leads to it too, so the answer may have another)
        let got = self.read(&format!("/packs/{asked}"), MINUTE, |a: &PackAnswer| {
            is_pack(&a.pack.card) && (a.pack.card.id == asked || !asked.starts_with("pck_")) && a.latest.as_ref().is_none_or(|v| is_pack_version(&v.id))
        })?;
        Ok(got.map(|a| Pack { card: with_page(a.pack.card), body: a.pack.body, newest: a.latest }))
    }

    pub fn browse_pack_versions(&self, id_or_slug: &str) -> Read<Vec<PackVersion>> {
        let asked = pack_address(id_or_slug)?;
        self.index_with("packs")?;
        let got = self.read(&format!("/packs/{asked}/versions"), MINUTE, |a: &PackVersionsAnswer| a.versions.iter().all(|v| is_pack_version(&v.id)))?;
        Ok(got.map(|a| a.versions))
    }
}
