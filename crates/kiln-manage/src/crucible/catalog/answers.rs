//! The API's answers the launcher reads (the contract's section 2): for showing, never to install from. A field its
//! table marks "never" absent must be there; fields the client does not know are ignored; words it does not know
//! (states, channels, sides) are kept as strings.

use super::envelope::required;
use serde::{Deserialize, Serialize};

/// `GET /`: what a host offers and where its signed files are.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Index {
    pub api: u64,
    pub min_client: String,
    pub features: Vec<String>,
    pub cdn: String,
    pub feed: String,
    pub shard: String,
    pub record: String,
    pub file: String,
}

impl Index {
    pub fn has(&self, feature: &str) -> bool {
        self.features.iter().any(|f| f == feature)
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ProjectRef {
    pub id: String,
    pub slug: String,
    pub title: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct User {
    pub id: String,
    pub name: String,
    #[serde(deserialize_with = "required")]
    pub avatar_url: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct TeamRef {
    pub slug: String,
    pub name: String,
    #[serde(deserialize_with = "required")]
    pub icon: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct KindInfo {
    pub id: String,
    pub label: String,
    #[serde(default)]
    pub needs: Option<String>,
    #[serde(default)]
    pub kiln_min: Option<String>,
    #[serde(default)]
    pub icon: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Cover {
    pub thumb: String,
    pub width: u32,
    pub height: u32,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Image {
    pub id: String,
    pub url: String,
    pub thumb: String,
    pub width: u32,
    pub height: u32,
    #[serde(deserialize_with = "required")]
    pub caption: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Banner {
    pub url: String,
    pub width: u32,
    pub height: u32,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Links {
    #[serde(deserialize_with = "required")]
    pub source: Option<String>,
    #[serde(deserialize_with = "required")]
    pub issues: Option<String>,
    #[serde(deserialize_with = "required")]
    pub wiki: Option<String>,
    #[serde(deserialize_with = "required")]
    pub discord: Option<String>,
    #[serde(deserialize_with = "required")]
    pub donate: Option<String>,
    #[serde(deserialize_with = "required")]
    pub homepage: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Licence {
    #[serde(deserialize_with = "required")]
    pub spdx: Option<String>,
    pub name: String,
    #[serde(deserialize_with = "required")]
    pub url: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Member {
    pub user: User,
    pub role: String,
    #[serde(deserialize_with = "required")]
    pub credit: Option<String>,
}

/// What Kiln's checks say about a version: facts, never a verdict.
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
    pub version: String,
    pub channel: String,
    #[serde(deserialize_with = "required")]
    pub api: Option<String>,
    pub builds: Vec<String>,
    pub compat: Compat,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct VersionSummary {
    pub id: String,
    pub version: String,
    pub channel: String,
    pub published: String,
    #[serde(deserialize_with = "required")]
    pub api: Option<String>,
    pub builds: Vec<String>,
    pub side: String,
    pub compat: Compat,
}

/// `GET /projects/:idOrSlug`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Project {
    pub id: String,
    pub slug: String,
    pub url: String,
    pub title: String,
    pub summary: String,
    #[serde(deserialize_with = "required")]
    pub icon: Option<String>,
    #[serde(deserialize_with = "required")]
    pub cover: Option<Cover>,
    #[serde(deserialize_with = "required")]
    pub owner: Option<User>,
    #[serde(deserialize_with = "required")]
    pub team: Option<TeamRef>,
    pub kinds: Vec<KindInfo>,
    pub sides: Vec<String>,
    pub categories: Vec<String>,
    pub adult: bool,
    pub downloads: u64,
    #[serde(deserialize_with = "required")]
    pub published: Option<String>,
    pub updated: String,
    #[serde(deserialize_with = "required")]
    pub latest: Option<Latest>,
    pub upvotes: u64,
    pub comments: u64,
    pub lang: String,
    pub body: String,
    pub images: Vec<Image>,
    #[serde(deserialize_with = "required")]
    pub banner: Option<Banner>,
    pub links: Links,
    pub licence: Licence,
    pub members: Vec<Member>,
    #[serde(deserialize_with = "required")]
    pub latest_release: Option<VersionSummary>,
    #[serde(deserialize_with = "required")]
    pub latest_beta: Option<VersionSummary>,
    pub created: String,
    #[serde(default)]
    pub visibility: Option<String>,
    #[serde(default)]
    pub mod_state: Option<String>,
    #[serde(default)]
    pub role: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct VersionItem {
    pub id: String,
    pub version: String,
    pub channel: String,
    pub state: String,
    #[serde(deserialize_with = "required")]
    pub published: Option<String>,
    #[serde(deserialize_with = "required")]
    pub api: Option<String>,
    pub builds: Vec<String>,
    pub side: String,
    pub compat: Compat,
    pub downloads: u64,
    pub size: u64,
}

/// `GET /projects/:idOrSlug/versions`, newest first.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct VersionsPage {
    pub versions: Vec<VersionItem>,
    #[serde(deserialize_with = "required")]
    pub next: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct FileInfo {
    pub role: String,
    pub name: String,
    pub sha256: String,
    pub size: u64,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct External {
    pub name: String,
    pub url: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Dep {
    #[serde(rename = "type")]
    pub kind_of: String,
    pub kind: String,
    #[serde(rename = "mod")]
    pub mod_id: String,
    pub range: String,
    pub name: String,
    #[serde(deserialize_with = "required")]
    pub project: Option<ProjectRef>,
    #[serde(deserialize_with = "required")]
    pub external: Option<External>,
    #[serde(deserialize_with = "required")]
    pub note: Option<String>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub struct CheckSummary {
    pub passed: u64,
    pub failed: u64,
    pub unknown: u64,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Checks {
    pub ok: bool,
    pub complete: bool,
    pub summary: CheckSummary,
    pub no_code: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Fact {
    pub id: String,
    pub label: String,
    #[serde(default)]
    pub names: Vec<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Review {
    pub state: String,
    #[serde(deserialize_with = "required")]
    pub scanned_at: Option<String>,
    #[serde(deserialize_with = "required")]
    pub reviewed_at: Option<String>,
    pub facts: Vec<Fact>,
}

/// One mod of a file that holds several (the parts contract).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ShownPart {
    pub kind: String,
    #[serde(rename = "mod")]
    pub mod_id: String,
    pub name: String,
    pub version: String,
    pub side: String,
}

/// `GET /mod-versions/:id`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ModVersion {
    pub id: String,
    pub project: ProjectRef,
    pub version: String,
    pub channel: String,
    pub state: String,
    pub state_at: String,
    #[serde(default)]
    pub state_reason: Option<String>,
    #[serde(deserialize_with = "required")]
    pub published: Option<String>,
    #[serde(deserialize_with = "required")]
    pub api: Option<String>,
    pub builds: Vec<String>,
    pub side: String,
    pub changelog: String,
    pub files: Vec<FileInfo>,
    pub deps: Vec<Dep>,
    pub downloads: u64,
    pub checks: Checks,
    pub compat: Compat,
    pub review: Review,
    #[serde(deserialize_with = "required")]
    pub record: Option<String>,
    /// Empty for a file with one mod, and from a server that does not send it yet.
    #[serde(default)]
    pub parts: Vec<ShownPart>,
}
