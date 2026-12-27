//! The API's answers (the contract's section 2), as far as the launcher shows them: never to install from. A field its
//! table marks "never" absent must be there; what is not listed here is ignored; words the client does not know (states,
//! channels, sides) are kept as strings. Every text is the author's: shown as text, never as markup.

use super::envelope::required;
use serde::{Deserialize, Serialize};

/// `GET /`: what a host offers and where its signed files are.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub(super) struct Index {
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

/// A person or a team.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Maker {
    pub name: String,
}

/// `GET /projects/:idOrSlug`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Project {
    pub id: String,
    pub slug: String,
    pub title: String,
    pub summary: String,
    /// For [`super::Client::picture`].
    #[serde(deserialize_with = "required")]
    pub icon: Option<String>,
    /// Exactly one of `owner` and `team` is set: see [`Project::maker`].
    #[serde(deserialize_with = "required")]
    pub owner: Option<Maker>,
    #[serde(deserialize_with = "required")]
    pub team: Option<Maker>,
    pub adult: bool,
}

impl Project {
    /// The name of the person or team it belongs to.
    pub fn maker(&self) -> Option<&str> {
        self.team.as_ref().or(self.owner.as_ref()).map(|m| m.name.as_str())
    }

    /// Its page, for the player's browser.
    pub fn page(&self) -> String {
        format!("https://kiln.nexus/mods/{}", self.slug)
    }
}

/// One of a project's versions, in its list.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct VersionItem {
    pub id: String,
    pub version: String,
    /// `release`, `beta` or `alpha`.
    pub channel: String,
    /// `published`, or a word for a version that is not offered.
    pub state: String,
    #[serde(deserialize_with = "required")]
    pub published: Option<String>,
}

/// `GET /projects/:idOrSlug/versions`, newest first.
#[derive(Deserialize)]
pub(super) struct VersionsPage {
    pub versions: Vec<VersionItem>,
}

/// The project a version or a needed mod belongs to.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ProjectRef {
    pub id: String,
    pub slug: String,
    pub title: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Dep {
    /// `required`, `optional` or `incompatible`.
    #[serde(rename = "type")]
    pub kind_of: String,
    pub kind: String,
    #[serde(rename = "mod")]
    pub mod_id: String,
    pub name: String,
    #[serde(deserialize_with = "required")]
    pub project: Option<ProjectRef>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub struct CheckSummary {
    pub passed: u64,
    pub failed: u64,
    pub unknown: u64,
}

/// What Kiln's own check of the file found.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Checks {
    pub ok: bool,
    pub complete: bool,
    pub summary: CheckSummary,
    pub no_code: bool,
}

/// Whether it works with Kiln: a fact, never a verdict on safety.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Compat {
    pub state: String,
    #[serde(default)]
    pub reason: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Fact {
    pub id: String,
    pub label: String,
    #[serde(default)]
    pub names: Vec<String>,
}

/// What the scan and the code review found, as facts.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Review {
    pub state: String,
    pub facts: Vec<Fact>,
}

/// One mod of a file that holds several.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ShownPart {
    pub kind: String,
    #[serde(rename = "mod")]
    pub mod_id: String,
    pub name: String,
    /// May be empty: its files name none.
    pub version: String,
    pub side: String,
}

/// `GET /mod-versions/:id`. Sizes, files and needed mods to install come from the record ([`super::Record`]).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ModVersion {
    pub id: String,
    pub project: ProjectRef,
    pub version: String,
    pub channel: String,
    pub state: String,
    pub state_at: String,
    #[serde(deserialize_with = "required")]
    pub published: Option<String>,
    /// Markdown as the author wrote it.
    pub changelog: String,
    /// Every mod in the file, the main one first; empty for a file with one mod.
    pub parts: Vec<ShownPart>,
    pub deps: Vec<Dep>,
    pub checks: Checks,
    pub compat: Compat,
    pub review: Review,
}
