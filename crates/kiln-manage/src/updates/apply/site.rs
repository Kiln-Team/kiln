//! What an update from a site that publishes mods needs from the site's client (feature `catalog`). [`super::plan`],
//! [`super::fetch`] and the switch call it for the statuses of that provider; everything else of an update is the same
//! as from any other source.

use super::{Ctx, Plan, Ready, Source, Wanted, Why};
use crate::library::LibraryRef;
use crate::manifest::ModKind;
use crate::profile::Profile;
use crate::task::Progress;
use crate::updates::github_select::Declared;
use crate::updates::status::ModUpdateStatus;
use crate::Result;

/// Why the site's client has no answer for a mod: the sentence is the player's.
pub type Refused = (Why, String);

/// What is known of a new version without asking the site.
#[derive(Debug, Clone, Default)]
pub struct SiteLocal {
    /// What it declares it needs, as far as known.
    pub declared: Option<Declared>,
}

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

/// The site's client, as an update uses it.
pub trait SiteSteps {
    /// The other mods of the profile that came in the same download as one of `wanted` and have to go with it, as
    /// statuses of their own.
    fn siblings(&self, ctx: &Ctx, profile: &Profile, wanted: &[Wanted]) -> Vec<Wanted>;
    fn local(&self, ctx: &Ctx, s: &ModUpdateStatus) -> std::result::Result<SiteLocal, Refused>;
    fn release(&self, ctx: &Ctx, s: &ModUpdateStatus, from: &LibraryRef) -> std::result::Result<SiteRelease, Refused>;
    /// What else comes or goes with the plan's mods (new parts of a download, parts that are gone, needed mods). A
    /// group with a mod that cannot go is blocked as a whole.
    fn complete(&self, ctx: &Ctx, profile: &Profile, plan: &mut Plan) -> Result<()>;
    /// The download of `source`, checked and in the Library. -> the entries it brought.
    fn fetch(&self, ctx: &Ctx, kind: ModKind, id: &str, name: &str, source: &Source, progress: &mut dyn Progress) -> Result<Vec<LibraryRef>>;
    /// Asked right before a group goes in: an error keeps it out (a version pulled since it was downloaded).
    fn check_again(&self, ctx: &Ctx, ready: &Ready) -> Result<()>;
    /// The group is in the profile now.
    fn switched(&self, ctx: &Ctx, ready: &Ready);
}
