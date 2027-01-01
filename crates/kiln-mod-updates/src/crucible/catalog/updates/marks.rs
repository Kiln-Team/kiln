//! What a profile or a server has of the projects on a page of the catalog, for the buttons of its cards. From what is on
//! this PC and the site's last list alone: the site is asked nothing.

use super::Site;
use super::ledger::{Installed, Ledger};
use super::notes::Pulled;
use crate::crucible::catalog::browse::{VersionShort, Works};
use crate::crucible::catalog::install::{From, came_from};
use crate::crucible::catalog::server::{kiln_on, mods_on};
use crate::crucible::catalog::{Feed, FeedEntry, FeedProject, mod_kind};
use crate::history;
use crate::library::LibraryRef;
use crate::manifest::{ModKind, Side};
use crate::modpack::pack::{self, Pins};
use crate::profile::Profile;
use crate::paths::DataDirs;
use crate::updates::apply::server::{Entry, Host, Reach, State, entries};
use crate::updates::apply::{self, Ctx, Ready, Runtime, games, in_library, shown, version_of};
use crate::updates::choice::{self, Choice, Choices};
use crate::updates::github_select::{self, Declared};
use crate::updates::receipt::ReceiptFile;
use crate::updates::status::Compatibility;
use crate::Result;
use serde::Serialize;
use std::collections::BTreeMap;

/// Where the player installs to.
pub enum At<'a> {
    Profile(&'a str),
    Server(&'a dyn Host),
}

#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize)]
#[serde(rename_all = "kebab-case")]
pub enum Has {
    #[default]
    None,
    Library,
    Installed,
    /// The target has this mod from another place.
    Elsewhere,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Offer {
    pub version: String,
    pub version_id: String,
    pub beta: bool,
}

/// The mod API an offer asks for, and where a Kiln with it can be had (the launcher's word).
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct NeedsKiln {
    pub needs: String,
    pub from: Option<&'static str>,
}

/// What a target has of one project.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Mark {
    pub have: Has,
    pub version: Option<String>,
    pub version_id: Option<String>,
    /// False: all of it is switched off.
    pub on: bool,
    /// `<kind>/<id>` of its mods there.
    pub keys: Vec<String>,
    pub from: Option<From>,
    /// What the site offers, by its last list; None: nothing, or nobody knows ([`Mark::checked`]).
    pub offer: Option<Offer>,
    /// The offer is newer than what is there, and nothing the player chose keeps it back.
    pub update: bool,
    pub fit: Compatibility,
    pub kiln: Option<NeedsKiln>,
    pub stays: bool,
    pub pack: Option<String>,
    /// Downloaded; it goes in when the game closes.
    pub waiting: bool,
    pub pulled: Option<Pulled>,
    /// A list of the last day says what is offered.
    pub checked: bool,
}

impl Mark {
    /// Nothing is known: this program asks no site.
    pub fn unknown() -> Mark {
        Mark {
            have: Has::None, version: None, version_id: None, on: true, keys: Vec::new(), from: None, offer: None, update: false,
            fit: Compatibility::Unknown, kiln: None, stays: false, pack: None, waiting: false, pulled: None, checked: false,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Marks {
    /// The target's Kiln, where it can be told.
    pub kiln: Option<Works>,
    /// When the site's list was last checked (RFC 3339).
    pub checked_at: Option<String>,
    /// Why the target could not be read.
    pub silent: Option<String>,
    pub marks: BTreeMap<String, Mark>,
}

/// Where a mod of the target has its page.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ModPage {
    pub project: String,
    pub slug: Option<String>,
    pub version_id: Option<String>,
}

/// A profile that holds a modpack.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct PackMark {
    pub profile: String,
    pub name: String,
    pub version: String,
    pub version_id: Option<String>,
}

/// One mod of the target.
struct There {
    r: LibraryRef,
    enabled: bool,
    /// Nobody knows which copy it is: somebody put it on the server.
    by_hand: bool,
}

/// The target as it is now, read once for a whole page of cards.
#[derive(Default)]
struct Target {
    mods: Vec<There>,
    games: Vec<Runtime>,
    pins: Pins,
    queued: Vec<Ready>,
    /// What the player went back from, on a profile or on a server.
    profile: Option<Profile>,
    history: Vec<history::Entry>,
    updates: Vec<Entry>,
}

fn target(ctx: &Ctx, at: &At) -> Result<Target> {
    match at {
        At::Profile(id) => {
            let profile = crate::profile::get(ctx.dirs, id)?;
            let mods = ModKind::ALL.iter().flat_map(|k| profile.mods.list(*k).iter().map(move |m| There {
                r: LibraryRef { kind: *k, id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone() },
                enabled: m.enabled,
                by_hand: false,
            })).collect();
            // (a list that cannot be read costs its own part of the marks)
            let queued = apply::queued(ctx.dirs).unwrap_or_default().into_iter().filter(|r| r.profile == profile.id && r.created == profile.created).collect();
            Ok(Target {
                mods, queued,
                games: games(ctx, &profile.id)?,
                pins: Pins::of(ctx.dirs, &profile.id).unwrap_or_default(),
                history: history::list(ctx.dirs).unwrap_or_default(),
                profile: Some(profile),
                updates: Vec::new(),
            })
        }
        At::Server(host) => {
            let mods = mods_on(ctx, *host)?.into_iter()
                .map(|m| There { enabled: m.enabled, by_hand: m.source.is_none() && host.instance().local_dir().is_ok(), r: m.copy().r }).collect();
            Ok(Target {
                mods,
                games: kiln_on(ctx, *host)?.unwrap_or_default(),
                updates: entries(ctx.dirs, host.instance()).unwrap_or_default(),
                ..Target::default()
            })
        }
    }
}

/// The Kiln a page is asked for with ("Works with my Kiln"): the oldest of the target's games. None: one of them cannot
/// be told, or there is none.
pub fn kiln_of(ctx: &Ctx, at: &At) -> Option<Works> {
    kiln_in(&games_of(ctx, at).ok()?)
}

fn games_of(ctx: &Ctx, at: &At) -> Result<Vec<Runtime>> {
    match at {
        At::Profile(id) => games(ctx, id),
        At::Server(host) => Ok(kiln_on(ctx, *host)?.unwrap_or_default()),
    }
}

fn kiln_in(games: &[Runtime]) -> Option<Works> {
    let mut kilns: Vec<_> = games.iter().map(|g| {
        let (kiln, api) = g.kiln.as_ref()?;
        Some((version_of(api)?, Works { kiln: kiln.clone(), api: api.clone() }))
    }).collect::<Option<_>>()?;
    kilns.sort_by(|a, b| a.0.compare(&b.0));
    kilns.into_iter().next().map(|(_, works)| works)
}

/// Whether what asks for the mod API `api` loads in every one of `games`.
fn fit(games: &[Runtime], kind: ModKind, api: Option<&str>) -> Compatibility {
    let declared = api.map(|api| Declared { side: Side::Both, api_version: api.to_string() });
    let mut fits = games.iter().map(|g| match &g.kiln {
        Some((_, has)) => github_select::compatibility_for_kind(declared.as_ref(), has, None, kind),
        None => Compatibility::Unknown,
    }).collect::<Vec<_>>();
    fits.sort_by_key(|f| match f {
        Compatibility::Incompatible => 0,
        Compatibility::Unknown => 1,
        Compatibility::Compatible => 2,
    });
    fits.first().copied().unwrap_or(Compatibility::Unknown)
}

/// The kind of a project's main mod, as far as the list says.
fn kind_of(listed: Option<&FeedProject>) -> ModKind {
    listed.and_then(|p| p.ids.first()).and_then(|(word, _)| mod_kind(word)).unwrap_or(ModKind::Kiln)
}

/// Everything the marks of one page are read from.
struct Known<'a> {
    site: &'a Site<'a>,
    target: Target,
    feed: Option<&'a Feed>,
    /// The feed counts as a check.
    good: bool,
    ledger: &'a Ledger,
    receipts: &'a ReceiptFile,
    choices: Choices,
    from: &'a dyn Fn(&str) -> Option<&'static str>,
}

impl Known<'_> {
    fn mark(&self, project: &str) -> Mark {
        // (a part of a split list that is not here says nothing)
        let listed = self.feed.and_then(|f| f.project(project).ok());
        let checked = self.good && listed.is_some();
        let listed = listed.flatten();
        let newest = self.feed.filter(|_| checked).and_then(|f| f.newest(project).ok().flatten());
        let kind = kind_of(listed);
        // (the optional files' mods are the project's too, but they are no install of it: the main file is)
        let mine: Vec<&Installed> = self.ledger.entries.iter().filter(|e| e.project == project).collect();
        let named = |r: &LibraryRef| !self.ledger.is_optional(r) && (listed.is_some_and(|p| p.holds(r.kind.as_str(), &r.id))
            || mine.iter().any(|e| super::lists(&e.mods, r.kind, &r.id)));
        let known = |r: &LibraryRef| self.ledger.of(r).is_some_and(|c| c.project == project)
            || self.ledger.of(r).is_none() && self.ledger.linked(r).is_some_and(|a| a.project == project);
        let (own, others): (Vec<&There>, Vec<&There>) = self.target.mods.iter().filter(|m| known(&m.r) || named(&m.r))
            .partition(|m| !m.by_hand && known(&m.r) && !self.site.elsewhere(&m.r, project));
        let (beside, own): (Vec<&There>, Vec<&There>) = own.into_iter().partition(|m| self.ledger.is_optional(&m.r));

        let api = newest.and_then(|e| e.api.as_deref());
        let asks_newer = api.filter(|api| {
            let declared = Declared { side: Side::Both, api_version: api.to_string() };
            self.target.games.iter().filter_map(|g| g.kiln.as_ref()).any(|(_, has)| github_select::asks_newer_kiln(&declared, has, kind))
        });
        let mut mark = Mark {
            offer: newest.map(|e| Offer {
                version: shown(&e.v),
                version_id: e.mv.clone(),
                beta: listed.and_then(|p| p.release.as_ref()).is_none_or(|r| r.mv != e.mv),
            }),
            fit: if newest.is_some() { fit(&self.target.games, kind, api) } else { Compatibility::Unknown },
            kiln: asks_newer.map(|api| NeedsKiln { needs: api.to_string(), from: (self.from)(api) }),
            waiting: self.waits(project),
            checked,
            ..Mark::unknown()
        };
        let there = if own.is_empty() { &others } else { &own };
        if there.is_empty() {
            self.in_library(&mut mark, &mine, newest);
            return mark;
        }
        mark.on = there.iter().any(|m| m.enabled);
        mark.keys = there.iter().chain(&beside).map(|m| choice::key(m.r.kind, &m.r.id)).collect();
        mark.stays = there.iter().any(|m| self.choices.of(m.r.kind, &m.r.id) == Choice::Stay);
        mark.pack = there.iter().find_map(|m| self.target.pins.by(m.r.kind, &m.r.id)).map(shown);
        if own.is_empty() {
            mark.have = Has::Elsewhere;
            mark.version = Some(shown(&others[0].r.version));
            mark.from = Some(came_from(self.receipts, &others[0].r));
            return mark;
        }
        mark.have = Has::Installed;
        // the main mod speaks for the download
        let main = own.iter().find(|m| self.ledger.of(&m.r).and_then(|c| c.mods.first()).is_some_and(|(k, id)| *k == m.r.kind && id.eq_ignore_ascii_case(&m.r.id)))
            .unwrap_or(&own[0]);
        let copy = self.ledger.of(&main.r);
        mark.version = Some(shown(copy.map_or(&main.r.version, |c| &c.version)));
        // (a copy may be in several versions: the offered one, when it is in that)
        mark.version_id = copy.map(|c| newest.map(|e| &e.mv).filter(|mv| c.is(mv)).unwrap_or(&c.version_id).clone());
        mark.pulled = self.feed.and_then(|f| own.iter().find_map(|m| self.site.pulled(f, &m.r)));
        mark.update = !mark.stays && mark.pack.is_none()
            && newest.is_some_and(|e| own.iter().chain(&beside).any(|m| {
                listed.is_some_and(|p| p.has(m.r.kind.as_str(), &m.r.id)) && self.site.is_newer(project, &e.mv, &e.v, &m.r)
                    && !self.went_back(project, e, &m.r)
            }));
        mark
    }

    /// A project the target has nothing of may be in the Library.
    fn in_library(&self, mark: &mut Mark, mine: &[&Installed], newest: Option<&FeedEntry>) {
        let held: Vec<&&Installed> = mine.iter().filter(|e| in_library(self.site.client().dirs, &e.library_ref)).collect();
        let Some(best) = held.iter().find(|e| newest.is_some_and(|n| e.is(&n.mv)))
            .or_else(|| held.iter().max_by(|a, b| crate::bundle::compare_versions(&a.version, &b.version))) else { return };
        mark.have = Has::Library;
        mark.version = Some(shown(&best.version));
        mark.version_id = Some(newest.map(|n| &n.mv).filter(|mv| best.is(mv)).unwrap_or(&best.version_id).clone());
    }

    /// A downloaded version of the project waits for the game to close, or for the server's next start.
    fn waits(&self, project: &str) -> bool {
        self.target.queued.iter().any(|r| r.from_site.iter().any(|v| v.project == project))
            || self.target.updates.iter().filter(|e| e.state == State::Waiting && e.how == Reach::Staged)
                .any(|e| e.mods.iter().any(|m| !m.removed && self.ledger.of(&m.to).is_some_and(|c| c.project == project)))
    }

    /// The player went back from this version there.
    fn went_back(&self, project: &str, offer: &FeedEntry, r: &LibraryRef) -> bool {
        let brought = |copies: Vec<&LibraryRef>| self.site.brought_by(project, &offer.mv, offer.sha.first().map(String::as_str), &copies);
        let left = |e: &history::Entry| self.target.profile.as_ref()
            .is_some_and(|p| history::left_behind(std::slice::from_ref(e), p).any(|c| c.kind == r.kind && c.id == r.id));
        self.target.history.iter().filter(|e| left(e)).any(|e| brought(e.changes.iter().map(|c| &c.to).chain(&e.added).collect()))
            || self.target.updates.iter().filter(|e| e.state == State::WentBack && e.mods.iter().any(|m| m.kind == r.kind && m.id == r.id))
                .any(|e| brought(e.mods.iter().filter(|m| !m.removed).map(|m| &m.to).collect()))
    }
}

/// What the target has of `projects`. `from`: where a Kiln with this mod API can be had. A target that cannot be read (a
/// server that does not answer) is `silent`, and nothing is known of any project then.
pub fn marks(ctx: &Ctx, site: &Site, at: &At, projects: &[String], from: &dyn Fn(&str) -> Option<&'static str>) -> Result<Marks> {
    let (target, silent) = match target(ctx, at) {
        Ok(t) => (t, None),
        Err(e) if matches!(at, At::Server(_)) => (Target::default(), Some(e.message)),
        Err(e) => return Err(e),
    };
    let feed = site.kept();
    let good = silent.is_none() && feed.as_ref().is_some_and(|f| site.client.is_good(f));
    let (ledger, receipts) = (site.ledger(), site.receipts()?);
    let kiln = kiln_in(&target.games);
    let known = Known {
        site, target, good, from,
        feed: feed.as_deref(), ledger: &ledger, receipts: &receipts,
        choices: choice::load(ctx.dirs).choices,
    };
    Ok(Marks {
        kiln,
        checked_at: feed.as_ref().map(|f| crate::util::rfc3339(f.checked / 1000)),
        silent,
        marks: projects.iter().map(|p| (p.clone(), known.mark(p))).collect(),
    })
}

/// Whether each of `versions` of a project fits the target's Kiln.
pub fn fits(ctx: &Ctx, site: &Site, at: Option<&At>, project: &str, versions: &[&VersionShort]) -> Vec<Compatibility> {
    let games = at.and_then(|at| games_of(ctx, at).ok()).unwrap_or_default();
    let feed = site.kept();
    let kind = kind_of(feed.as_ref().and_then(|f| f.project(project).ok().flatten()));
    versions.iter().map(|v| fit(&games, kind, v.api.as_deref())).collect()
}

/// The target's mods that are known to be the site's, by `<kind>/<id>`.
pub fn pages(ctx: &Ctx, site: &Site, at: &At) -> Result<BTreeMap<String, ModPage>> {
    let ledger = site.ledger();
    let mods: Vec<LibraryRef> = match at {
        At::Profile(id) => super::notes::mods_of(&crate::profile::get(ctx.dirs, id)?),
        At::Server(host) => mods_on(ctx, *host)?.into_iter().filter_map(|m| m.source).collect(),
    };
    Ok(mods.into_iter().filter_map(|r| {
        let copy = ledger.of(&r);
        let project = copy.map(|c| &c.project).or_else(|| ledger.linked(&r).map(|a| &a.project))?;
        if site.elsewhere(&r, project) {
            return None;
        }
        let slug = copy.and_then(|c| c.slug.clone())
            .or_else(|| ledger.all().rev().filter(|e| &e.project == project).find_map(|e| e.slug.clone()));
        Some((choice::key(r.kind, &r.id), ModPage { project: project.clone(), slug, version_id: copy.map(|c| c.version_id.clone()) }))
    }).collect())
}

/// The profiles that hold a modpack of the site, by the pack's id.
pub fn pack_marks(dirs: &DataDirs) -> Result<BTreeMap<String, Vec<PackMark>>> {
    let mut out: BTreeMap<String, Vec<PackMark>> = BTreeMap::new();
    for (profile, instance) in pack::instances(dirs)? {
        let Some(from) = instance.crucible else { continue };
        let Some(id) = from.pack else { continue };
        let name = crate::profile::get(dirs, &profile).map(|p| p.name).unwrap_or_else(|_| instance.name.clone());
        out.entry(id).or_default().push(PackMark { profile, name, version: shown(&instance.version), version_id: from.version });
    }
    Ok(out)
}
