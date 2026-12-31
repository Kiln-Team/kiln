//! Updating installed mods: plan, fetch, switch, and the queue while the game runs.
//!
//! - [`plan`] writes nothing. It takes the statuses of a check, finds each new version at its source, judges the fit
//!   against the Kiln in the games of that profile, and puts mods that need each other into one [`Group`].
//! - [`fetch`] downloads into `<data>/updates/download`, checks size and SHA-256, and imports into the Library as new
//!   entries. No profile and no game changes. A group is ready as a whole, or fails as a whole.
//! - [`switch`] changes the profile with one save, then writes the game's profile. While a game of the profile runs,
//!   the group waits in `<data>/updates/queued.json` and [`apply_queued`] does it later, without the network.
//! - [`recover`] finishes or takes back what a crash left.
//!
//! A check that failed, is stale or cannot tell never starts an install, and nothing is ever downgraded.

mod download;
#[cfg(feature = "catalog")]
pub(crate) use download::{alone, drop_old, fixed, pinned_file};
pub(crate) use download::satisfies;
mod env;
mod planning;
#[cfg(feature = "catalog")]
pub(crate) use planning::needed_newer;
#[cfg(feature = "catalog")]
mod site;
/// The same for a server's mods.
pub mod server;
mod switching;

#[cfg(feature = "catalog")]
pub use site::{Refused, SiteRelease, SiteSteps};
#[cfg(feature = "catalog")]
pub(crate) use env::{asks_newer_kiln, asks_older_kiln, is_for_older_kiln};
#[cfg(feature = "catalog")]
pub(crate) use env::{Runtime, change_notes, games, installed_kiln, needs_kiln, shown, version_of};
pub(crate) use env::{authors, in_library, is, name_of, needs, newer, shared_with_server};
#[doc(hidden)]
pub use switching::{stop_for_tests, Step};

use super::status::{Compatibility, ModUpdateStatus};
use crate::crucible::Crucible;
use crate::game::GameInstall;
use crate::library::LibraryRef;
use crate::manifest::{ModKind, Side};
use crate::net::Transport;
use crate::nexus::catalog::Catalog;
use crate::paths::DataDirs;
use crate::task::Progress;
use crate::{Error, ErrorCode, Result};
use serde::{Deserialize, Serialize};

/// What a caller has that this module cannot find out by itself.
pub struct Ctx<'a> {
    pub dirs: &'a DataDirs,
    /// The game the launcher has selected, if any. A profile is judged against the Kiln in this game and in every
    /// game it is loaded on.
    pub game: Option<&'a GameInstall>,
    /// The connection GitHub downloads use (anonymous). A fake one in tests.
    pub github: &'a dyn Transport,
    /// None: Nexus Mods is off in this build.
    pub nexus: Option<&'a Catalog>,
    /// None: Crucible is off in this build.
    pub crucible: Option<&'a Crucible<'a>>,
    /// Does this game run now? The launcher asks the process list. A game that is being started counts: its mods are read
    /// before its process can be seen.
    pub running: &'a dyn Fn(&GameInstall) -> Result<bool>,
    /// The client of the site that publishes mods. None: off in this build.
    #[cfg(feature = "catalog")]
    pub site: Option<&'a dyn SiteSteps>,
}

// ------------------------------------------------------------------------------------------------ plan

/// One installed mod the player (or the automatic update) wants newer: the check's status for it.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Wanted {
    pub status: ModUpdateStatus,
    /// The player answered yes to what the window asked about this mod (another author, a pack not installed, an
    /// unknown fit).
    #[serde(default)]
    pub confirmed: bool,
}

/// Where a new version comes from, with what identifies exactly those bytes.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", rename_all_fields = "camelCase", tag = "provider")]
pub enum Source {
    Github { repository: String, release_id: String, tag: String, asset_id: String, asset: String, size: u64, sha256: String },
    /// `file_id`: the game-scoped id of the new file version; `chain_id`: the file it is a version of.
    Nexus { mod_id: String, file_id: String, chain_id: String },
    Crucible { pack_id: String, pack_name: String, version_id: String, sha256: String, size: u64 },
    /// The Library already has the newest version (another profile was updated): nothing to download.
    Library { hash: String },
    /// A version of a project on the site that publishes mods; its signed record names the file.
    #[cfg(feature = "catalog")]
    Catalog {
        project: String,
        version_id: String,
        /// The mod's own version in that download: what the profile will have.
        version: String,
        sha256: String,
        size: u64,
        /// The project's beta, offered because it has no release.
        beta: bool,
        /// Kiln saw the copy the profile has come from this project. None: it was only matched by its name.
        same_source: Option<bool>,
        /// The mark of whose the project is, as the plan saw it: a download of somebody else's by then is refused. None:
        /// the site gives none.
        owner: Option<String>,
        /// The project has another owner than when the copy was installed. None: not known.
        owner_changed: Option<bool>,
        /// The player's link named this very version: its author withdrawing it does not stop it within the site's days.
        #[serde(default)]
        named: bool,
    },
}

impl Source {
    /// What only the player's yes lets in: a project that changed hands, or a copy that did not come from it.
    #[cfg(feature = "catalog")]
    pub(crate) fn needs_yes(&self) -> Option<&'static str> {
        match self {
            Source::Catalog { owner_changed: Some(true), .. } => Some("new-owner"),
            Source::Catalog { same_source: Some(false), .. } => Some("new-source"),
            _ => None,
        }
    }

    /// The file's SHA-256, when the source names it before the download.
    pub(crate) fn sha256(&self) -> Option<&str> {
        match self {
            Source::Github { sha256, .. } | Source::Crucible { sha256, .. } => Some(sha256),
            #[cfg(feature = "catalog")]
            Source::Catalog { sha256, .. } => Some(sha256),
            Source::Nexus { .. } | Source::Library { .. } => None,
        }
    }

    /// The file's size, when the source says it before the download.
    pub(crate) fn size(&self) -> Option<u64> {
        match self {
            Source::Github { size, .. } | Source::Crucible { size, .. } => Some(*size),
            #[cfg(feature = "catalog")]
            Source::Catalog { size, .. } => Some(*size),
            Source::Nexus { .. } | Source::Library { .. } => None,
        }
    }
}

/// A mod that comes along with an update and is not in the profile: a new part of the download, or one the new version
/// needs.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Addition {
    pub kind: ModKind,
    pub id: String,
    pub name: String,
    pub version: String,
    pub source: Source,
    /// The name of the mod that needs it; None: it is a new part of the download.
    pub needed_by: Option<String>,
    /// It is in an optional file the player picked.
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub chosen: bool,
}

/// A mod that leaves the profile with an update: a part its new version no longer has, or an optional file's the player
/// wants no more. It stays in the Library.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct LeavingMod {
    pub kind: ModKind,
    pub id: String,
    pub name: String,
    pub from: LibraryRef,
    /// Whether it was switched on: Undo puts it back that way.
    #[serde(default)]
    pub enabled: bool,
    /// The player took its optional file off.
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub chosen: bool,
}

/// The names of what a group is about: the mods it changes and brings, or, when it only takes mods out, those.
pub(crate) fn names_of(mods: &[ReadyMod], leaving: &[LeavingMod]) -> Vec<String> {
    if mods.is_empty() { leaving.iter().map(|l| l.name.clone()).collect() } else { mods.iter().map(|m| m.name.clone()).collect() }
}

/// The keys of the same mods.
pub(crate) fn keys_of(mods: &[ReadyMod], leaving: &[LeavingMod]) -> Vec<String> {
    if mods.is_empty() { leaving.iter().map(|l| super::choice::key(l.kind, &l.id)).collect() } else { mods.iter().map(|m| super::choice::key(m.kind, &m.id)).collect() }
}

impl Group {
    /// It did not get as far as a download.
    pub(crate) fn failed(&self, error: Error) -> Failed {
        let mods = if self.mods.is_empty() { self.leaves.iter().map(|l| (l.kind, &l.id)).collect::<Vec<_>>() } else { self.mods.iter().map(|m| (m.kind, &m.id)).collect() };
        Failed { group: self.id.clone(), names: self.names(), mods: mods.into_iter().map(|(kind, id)| super::choice::key(kind, id)).collect(), error, api: None }
    }

    /// The names of the mods it changes, or, when it only takes mods out, those.
    pub(crate) fn names(&self) -> Vec<String> {
        if self.mods.is_empty() { self.leaves.iter().map(|l| l.name.clone()).collect() } else { self.mods.iter().map(|m| m.name.clone()).collect() }
    }
}

/// A version of a project on the site that a group installs: asked about again before it goes in.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct SiteVersion {
    pub project: String,
    pub version_id: String,
    /// Whose the project was when the update was planned.
    #[serde(default)]
    pub owner: Option<String>,
    /// The player's link named it, see the site's [`Source`].
    #[serde(default)]
    pub named: bool,
    /// Apply the player's choice only after this exact download goes into the profile.
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub stay: bool,
}

/// One mod of a group.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct PlanMod {
    pub kind: ModKind,
    pub id: String,
    pub name: String,
    /// What the profile has now.
    pub from: LibraryRef,
    /// The new version as its source names it.
    pub version: String,
    pub source: Source,
    /// Against the Kiln in the profile's games. Unknown when a game's Kiln or the release's needs are not known.
    pub fit: Compatibility,
    pub side: Option<Side>,
    /// A server and its players need this mod in the same version.
    pub shared_with_server: bool,
    /// Since when the source has offered this file (RFC 3339), when it says.
    pub published: Option<String>,
    /// What its author wrote about it, as plain text (never markup), when the source says.
    #[serde(default)]
    pub notes: Option<String>,
    /// Bytes to download, when known before asking for them.
    pub size: Option<u64>,
    /// Its own data is over [`super::before::DATA_COPY_LIMIT`]: there will be no copy of it.
    pub data_too_big: bool,
    /// The player said yes to what the window asked about it ([`Wanted::confirmed`]).
    #[serde(default)]
    pub confirmed: bool,
    pub page_url: Option<String>,
    /// The name of the mod whose new version cannot use the version the profile has.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub needed_by: Option<String>,
}

/// Mods that go in together, or not at all.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Group {
    /// Stable within one plan: `<kind>/<id>` of its first mod.
    pub id: String,
    pub mods: Vec<PlanMod>,
    /// What comes along that the profile does not have.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub brings: Vec<Addition>,
    /// What leaves the profile with the update.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub leaves: Vec<LeavingMod>,
}

/// Why a mod has no Update button.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum Why {
    /// The check did not succeed, is over a day old, or its source answers otherwise now: checking again helps.
    NotChecked,
    /// Nothing newer is offered.
    NotNewer,
    /// The source gives no checksum: only its page.
    NoChecksum,
    /// The new version needs a newer Kiln than the profile's game has ([`Blocked::api`]).
    NeedsNewerKiln,
    /// Nexus Mods downloads need Premium: only the mod's page.
    NotPremium,
    /// A modpack brings the mod and the player has not taken it over.
    Pinned,
    /// The player chose to stay on the version the profile has ([`super::choice::Choice::Stay`]).
    Stays,
    /// The player went back from this version.
    Undone,
    /// The source cannot be asked in this build, or offers nothing Kiln can use: checking again does not help.
    Unavailable,
    /// A server's mod that can only change while the server is stopped ([`server`]).
    NeedsStop,
    /// A server's copy somebody put there by hand: replacing it is asked for on the server's Mods page ([`server`]).
    ByHand,
    /// A server's mod that changes characters when players join: it goes in only on the player's yes ([`server`]).
    AsksFirst,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Blocked {
    pub kind: ModKind,
    pub id: String,
    pub name: String,
    pub version: Option<String>,
    pub why: Why,
    /// One sentence a player can act on.
    pub message: String,
    /// The mod API version the new version needs ([`Why::NeedsNewerKiln`]).
    pub api: Option<String>,
    /// The `kiln` range of the new version's `dependencies`, when it asks for a newer Kiln than the game has
    /// ([`Why::NeedsNewerKiln`]; of a version the Library has, or whose source says it before the download).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub needs_kiln: Option<String>,
    pub page_url: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Plan {
    pub profile: String,
    pub groups: Vec<Group>,
    pub blocked: Vec<Blocked>,
    /// A game of the profile runs: the download happens now, the switch waits.
    pub running: Option<String>,
    /// The profile is bound to a server.
    pub server_bound: bool,
    /// Settings keeps no earlier version: there is no Go back.
    pub keeps_none: bool,
    /// Bytes to download, as far as known.
    pub download_bytes: u64,
}

/// What would happen if these mods were updated in the profile `profile`. Nothing is written; the sources are asked for
/// what a status does not carry. A status that is not from a check that succeeded within a day gives a [`Blocked`],
/// never a group.
///
/// A check speaks of the Library's newest version of a mod. So also pass the `current` statuses: one whose version is
/// newer than the profile's gives a group with [`Source::Library`].
pub fn plan(ctx: &Ctx, profile: &str, wanted: &[Wanted], progress: &mut dyn Progress) -> Result<Plan> {
    planning::plan(ctx, profile, wanted, progress)
}

// ------------------------------------------------------------------------------------------------ offers

/// A mod whose row may offer an update: every check of [`plan`] that needs no network passed.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Offer {
    pub kind: ModKind,
    pub id: String,
    pub name: String,
    /// What the profile has now.
    pub from: LibraryRef,
    /// The new version as its source names it.
    pub version: String,
    pub page_url: Option<String>,
}

#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Offers {
    pub offered: Vec<Offer>,
    pub blocked: Vec<Blocked>,
}

/// What the rows of `profile` can say about updates, from a check's statuses alone: no source is asked, so the list can
/// be read as often as it is drawn. [`plan`] asks each source and may still block a mod that is offered here.
pub fn offers(ctx: &Ctx, profile: &str, statuses: &[ModUpdateStatus]) -> Result<Offers> {
    planning::offers(ctx, profile, statuses)
}

/// The statuses of `keys` (`<kind>/<id>`) and of the mods that depend on one of them or are needed by one: what a
/// [`plan`] for those mods takes, so it asks no other source.
pub fn together(ctx: &Ctx, statuses: &[ModUpdateStatus], keys: &[String]) -> Vec<ModUpdateStatus> {
    planning::together(ctx, statuses, keys)
}

// ------------------------------------------------------------------------------------------------ fetch

/// A mod of a group that is in the Library and waits for the switch.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ReadyMod {
    pub kind: ModKind,
    pub id: String,
    pub name: String,
    /// None: the profile did not have it; it comes along.
    pub from: Option<LibraryRef>,
    pub to: LibraryRef,
    /// The profile has it switched off and another mod of the group needs it: it is switched on.
    #[serde(default)]
    pub switch_on: bool,
}

/// A group whose every mod is downloaded, checked and in the Library.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Ready {
    pub profile: String,
    /// When that profile was made: another one may get its id once it is deleted.
    #[serde(default)]
    pub created: String,
    pub group: String,
    pub mods: Vec<ReadyMod>,
    /// One sentence each, for the player.
    #[serde(default)]
    pub notes: Vec<String>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub leaving: Vec<LeavingMod>,
    /// What of this comes from the site: asked about again before it goes in.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub from_site: Vec<SiteVersion>,
}

/// A group that did not go in. Its mods are as they were.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Failed {
    pub group: String,
    pub names: Vec<String>,
    /// `<kind>/<id>` of its mods: what "Try again" plans. Groups that need each other fail as one.
    #[serde(default)]
    pub mods: Vec<String>,
    /// The error: `conflict` with a `detail.reason` asks for [`Wanted::confirmed`] of the mod `detail.mod`
    /// (`detail.name`), and only of that one; `unsupported` with `detail.needsKiln`: the `kiln` range that asks for a
    /// newer Kiln than the game has; `canceled`, `network` and the rest as usual. `message` is a sentence a player can
    /// act on.
    pub error: Error,
    /// The mod API it needs, when that is why.
    pub api: Option<String>,
}

/// Why a downloaded version does not go in: it asks for a newer Kiln, by mod API or by its `kiln` range (the API is
/// named where both are too high; the window gets both for its "Update Kiln").
fn needs_newer_kiln(m: &ReadyMod, api: Option<&str>, range: Option<&str>, server: bool) -> Error {
    newer_kiln(&m.name, &m.to.version, api, range, server)
}

pub(crate) fn newer_kiln(name: &str, version: &str, api: Option<&str>, range: Option<&str>, server: bool) -> Error {
    let (on, there) = if server { (" on this server", " there") } else { ("", "") };
    let what = match (api, range) {
        (Some(api), _) => format!(" (mod API {api})"),
        (None, Some(range)) => format!(" (Kiln {range})"),
        (None, None) => String::new(),
    };
    let e = Error::new(ErrorCode::Unsupported, format!("{name} {version} needs a newer Kiln{on}{what}. Update Kiln{there} first."));
    match range {
        Some(range) => e.with_detail(serde_json::json!({ "needsKiln": range })),
        None => e,
    }
}

/// Why a version stays out that updating Kiln is no help to. `asks`: what it names ([`env::older_kiln`]).
fn for_an_older_kiln(name: &str, version: &str, asks: &str, server: bool) -> String {
    let here = if server { "this server" } else { "this one" };
    format!("{name} {version} is made for an older Kiln ({asks}) and doesn't load on {here}. It stays as it is.")
}

impl Failed {
    /// A ready group that did not go in.
    pub fn of(ready: &Ready, error: Error, api: Option<String>) -> Failed {
        Failed {
            group: ready.group.clone(),
            names: names_of(&ready.mods, &ready.leaving),
            mods: keys_of(&ready.mods, &ready.leaving),
            error,
            api,
        }
    }
}

#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Fetched {
    pub ready: Vec<Ready>,
    pub failed: Vec<Failed>,
}

/// Downloads, checks and imports the groups `groups` of the plan (None: all of them). One failed group leaves the
/// others and the profile as they are. An `Err` is a failure of the whole call (canceled, the data folder).
pub fn fetch(ctx: &Ctx, plan: &Plan, groups: Option<&[String]>, progress: &mut dyn Progress) -> Result<Fetched> {
    download::fetch(ctx, plan, groups, progress)
}

// ------------------------------------------------------------------------------------------------ switch

/// A group that is in the profile now.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Switched {
    pub profile: String,
    pub group: String,
    pub mods: Vec<ReadyMod>,
    /// What it took out.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub leaving: Vec<LeavingMod>,
    pub notes: Vec<String>,
    /// The games the profile was written into.
    pub activated: Vec<crate::profile::Activation>,
    /// Games it could not be written into now, with why: the next Play writes it.
    pub not_activated: Vec<String>,
    /// Its entry in [`super::history`]; 0: the profile already had it.
    pub history: u64,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", tag = "state")]
pub enum Outcome {
    Updated(Switched),
    /// A game of the profile runs: it waits, and goes in when the game is closed.
    Waiting(Ready),
    Failed(Failed),
}

/// Puts a ready group into its profile: copies what Undo needs ([`super::before::take`]), saves the profile once, then
/// writes the game's profile. With a game of the profile running the group is queued instead. `Err` only for a failure
/// that says nothing about the group (the data folder).
pub fn switch(ctx: &Ctx, ready: &Ready) -> Result<Outcome> {
    switching::switch(ctx, ready, true)
}

/// [`switch`] for an update nobody pressed a button for: [`Outcome::Waiting`] says that a game runs, and nothing waits.
pub(super) fn switch_or_leave(ctx: &Ctx, ready: &Ready) -> Result<Outcome> {
    switching::switch(ctx, ready, false)
}

/// [`switch`] of one group after another. What already went in is never lost to a later group's error: that group comes
/// back `Failed`, and so does every group left when the player cancels.
pub fn switch_each(ctx: &Ctx, ready: &[Ready], progress: &mut dyn Progress) -> Vec<Outcome> {
    switching::switch_each(ctx, ready, progress)
}

/// "Update" and "Update all": [`fetch`], then [`switch_each`].
pub fn update(ctx: &Ctx, plan: &Plan, groups: Option<&[String]>, progress: &mut dyn Progress) -> Result<Vec<Outcome>> {
    switching::update(ctx, plan, groups, progress)
}

// ------------------------------------------------------------------------------------------------ queue and recovery

/// The groups that wait for a game to close.
pub fn queued(dirs: &DataDirs) -> Result<Vec<Ready>> {
    switching::queued(dirs)
}

/// Forgets a waiting group (Cancel). Its Library entries stay. -> false: it was not waiting.
pub fn cancel(dirs: &DataDirs, profile: &str, group: &str) -> Result<bool> {
    switching::cancel(dirs, profile, group)
}

/// Switches what waits (for `profile`, or for every profile), if its games are closed. Uses no network, but for one
/// question about what came from a site that publishes mods: call it when a game closes and first thing at Play. A group that can never go in any more stops waiting and comes back `Failed`.
pub fn apply_queued(ctx: &Ctx, profile: Option<&str>) -> Result<Vec<Outcome>> {
    switching::apply_queued(ctx, profile)
}

/// The Library entries that waiting updates bring and that Undo puts back, with who needs them: Clean up leaves them.
pub(crate) fn needed(dirs: &DataDirs) -> Result<Vec<(String, LibraryRef)>> {
    switching::needed(dirs)
}

/// What a crash left of a switch: finished when the profile was saved, taken back when it was not. Call it at the
/// launcher's start; [`switch`] and [`apply_queued`] call it too. An `Err` stops further updates, never Play.
/// -> sentences for the player.
pub fn recover(ctx: &Ctx) -> Result<Vec<String>> {
    switching::recover(ctx)
}
