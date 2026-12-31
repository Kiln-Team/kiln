//! What an update from a site that publishes mods needs from the site's client (feature `catalog`). [`super::plan`],
//! [`super::fetch`] and the switch call it for the statuses of that provider; everything else of an update is the same
//! as from any other source.

use super::env::Runtime;
use super::{Ctx, Plan, Ready, SiteVersion, Source, Wanted, Why};
use crate::library::LibraryRef;
use crate::profile::Profile;
use crate::task::Progress;
use crate::updates::github_select::Declared;
use crate::updates::status::ModUpdateStatus;
use crate::Result;

/// Why the site's client has no answer for a mod: the sentence is the player's.
pub type Refused = (Why, String);

/// The new version of an installed mod, as its signed record names it.
#[derive(Debug, Clone)]
pub struct SiteRelease {
    /// A [`Source::Catalog`].
    pub source: Source,
    pub published: Option<String>,
    pub notes: Option<String>,
    pub size: Option<u64>,
    pub declared: Option<Declared>,
}

/// The site's client, as an update uses it. `s` is always a status of the site's.
pub trait SiteSteps {
    /// `wanted`, and the other mods of the profile that go with one of them because they are of one download. Such a
    /// mod's own status stays when it says the same.
    fn with_siblings(&self, ctx: &Ctx, profile: &Profile, wanted: &[Wanted]) -> Vec<Wanted>;
    /// The version `s` offers, when it is a newer one than the copy `have`. No request.
    fn newer_than(&self, s: &ModUpdateStatus, have: &LibraryRef) -> Option<String>;
    /// Whether the version `s` offers is the one that brought these copies together. No request.
    fn brought(&self, s: &ModUpdateStatus, copies: &[&LibraryRef]) -> bool;
    /// The site took this copy's version back. No request.
    fn taken_back(&self, r: &LibraryRef) -> bool;
    /// The site no longer has this version to give, by the last list that passed a check. No request.
    fn gone(&self, v: &SiteVersion) -> bool;
    /// What the version `s` offers declares it needs, as far as known. No request.
    fn local(&self, s: &ModUpdateStatus) -> std::result::Result<Option<Declared>, Refused>;
    /// The Library's copy of the version `s` offers, when it has one: its own file has the last word on the `kiln` range.
    /// No request.
    fn copy_here(&self, s: &ModUpdateStatus) -> Option<LibraryRef>;
    /// The versions of Kiln the version `s` offers asks for, as far as known. No request.
    fn kiln_ranges(&self, s: &ModUpdateStatus) -> Vec<String>;
    /// The version `s` offers is marked as working with these builds of the game, or with any. No request.
    fn marked_for(&self, s: &ModUpdateStatus, builds: &[&str]) -> bool;
    /// `from`: the copy the profile has.
    fn release(&self, s: &ModUpdateStatus, from: &LibraryRef) -> std::result::Result<SiteRelease, Refused>;
    /// What else comes, changes or goes with the plan's mods (new parts of a download, parts that are gone, needed mods
    /// that are missing or too old). A group with a mod that cannot go is blocked as a whole. `games`: those of `profile`.
    fn complete(&self, ctx: &Ctx, profile: &Profile, games: &[Runtime], plan: &mut Plan);
    /// The download of `source`, checked and in the Library. -> the entries it brought.
    fn fetch(&self, ctx: &Ctx, name: &str, source: &Source, progress: &mut dyn Progress) -> Result<Vec<LibraryRef>>;
    /// Asked right before a group goes in: an error keeps it out (a version pulled since it was downloaded).
    fn check_again(&self, ready: &Ready) -> Result<()>;
    /// The group is in the profile now.
    fn switched(&self, ready: &Ready);
}
