//! Installing one mod from its link ([`ModLink`]): what the site says of it ([`look`]), what that means for a profile
//! ([`view`]), and the install ([`install`]). The install is the update engine's: the plan `view` made is downloaded,
//! imported, switched and undone as an update is, one group with one save. Nothing is written before [`install`].
//!
//! The version's optional files ([`super::optional`]) are part of the same view and the same group: the window's ticks
//! say which of them the profile will have. With the main mod there already, a view with other ticks changes only them.

use super::updates::ledger::Ledger;
use super::optional::{OptionalFile, Picks};
use super::updates::{Place, Site, entry, file_title, lists, mods_in, mods_of, of_record};
use super::answers::Fact;
use super::{Check, Failure, ModLink, ModVersion, Project, Record, RevokedWhy, Want};
use crate::library::LibraryRef;
use crate::manifest::{ModKind, Side};
use crate::modpack::pack::Pins;
use crate::paths::DataDirs;
use crate::profile::{Profile, ProfileMod};
use crate::task::Progress;
use crate::updates::apply::{
    self, Addition, Ctx, Group, LeavingMod, Outcome, Plan, PlanMod, Runtime, Source, Why, asks_newer_kiln, asks_older_kiln, change_notes, games, is_for_older_kiln,
    name_of, needs_kiln, newer, shared_with_server, shown,
};
use crate::updates::github_select::{self, Declared};
use crate::updates::receipt::{ReceiptFile, ReceiptProvider};
use crate::updates::status::{Compatibility, Provider};
use crate::{Error, ErrorCode, Result};
use serde::Serialize;
use std::collections::BTreeSet;

/// Why a version is offered no longer.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "kebab-case")]
pub enum Pulled {
    OnHold,
    TakenDown,
    Withdrawn,
}

/// What the site says of a link.
#[derive(Debug, Clone)]
pub enum Looked {
    Found(Box<Found>),
    /// The version the link means is offered no longer. `other`: the project offers one that is fine.
    Pulled { why: Pulled, title: Option<String>, page: String, other: bool },
    /// No such mod or version.
    NotFound { page: String },
    /// Nothing was learned ([`Failure::reason`]), so nothing may be installed.
    Unchecked { reason: &'static str, page: String },
}

/// A version that can be shown and, where it fits, installed.
#[derive(Debug, Clone)]
pub struct Found {
    pub project: Project,
    /// The signed record: all an install goes by.
    pub record: Record,
    /// The version's page, for showing only; None: it could not be read.
    pub shown: Option<ModVersion>,
    /// The project offers another version that is fine.
    pub other: bool,
    /// The link named this version.
    named: bool,
    /// The version the project offers now.
    newest: Option<String>,
    owner: Option<String>,
    beta: bool,
}

fn why_of(why: RevokedWhy) -> Pulled {
    match why {
        RevokedWhy::Harmful | RevokedWhy::Removed => Pulled::TakenDown,
        RevokedWhy::Withdrawn => Pulled::Withdrawn,
        RevokedWhy::Hidden => Pulled::OnHold,
    }
}

/// Asks the site about the link. Reads only.
pub fn look(site: &Site, link: &ModLink) -> Looked {
    let client = site.client();
    let page = format!("https://kiln.nexus/mods/{}", link.slug);
    let unchecked = |f: Failure, page: String| Looked::Unchecked { reason: f.reason(), page };
    let mut project = match client.project(&link.slug) {
        Ok(p) if p.slug == link.slug => p,
        Ok(_) | Err(Failure::NotFound) => return Looked::NotFound { page },
        Err(Failure::Gone) => return Looked::Pulled { why: Pulled::TakenDown, title: None, page, other: false },
        Err(f) => return unchecked(f, page),
    };
    let title = Some(shown(&project.title));
    let feed = match site.checked() {
        Ok(f) => f,
        Err(f) => return unchecked(f, page),
    };
    let listed = match feed.project(&project.id) {
        Ok(l) => l,
        Err(f) => return unchecked(f, page),
    };
    let newest = feed.newest(&project.id).ok().flatten();
    let mv = match (&link.version, newest) {
        (Some(v), _) => v.clone(),
        (None, Some(e)) => e.mv.clone(),
        // nothing is offered: why, as far as the list says
        (None, None) => {
            return match feed.revoked_of(&project.id) {
                Some(why) => Looked::Pulled { why: why_of(why), title, page, other: false },
                None if listed.is_some() => Looked::Pulled { why: Pulled::OnHold, title, page, other: false },
                None => unchecked(Failure::NOT_CHECKED, page),
            };
        }
    };
    // the list leaves out a project with nothing public left, but says why each of its versions went. One it does not
    // have yet: nothing says whose it is, so nothing is installed
    let Some(listed) = listed else {
        return match feed.revoked(&project.id, &mv) {
            Ok(Some(r)) => Looked::Pulled { why: why_of(r.why()), title, page, other: false },
            _ => unchecked(Failure::NOT_CHECKED, page),
        };
    };
    // The project page and the signed list can have been cached at different times.
    project.adult |= listed.adult;
    let other = newest.is_some_and(|e| e.mv != mv);
    let want = Want { id: &mv, project: Some(&project.id), exact: link.version.is_some() };
    let record = match client.record_shown(&want, &feed) {
        Ok(r) if r.slug == project.slug => r,
        Ok(_) => return Looked::NotFound { page },
        Err(f) => {
            let why = feed.revoked(&project.id, &mv).ok().flatten().map(|r| why_of(r.why()));
            return match f {
                // the link pairs one project's address with another's version
                Failure::Untrusted(Check::OtherProject | Check::OtherId) => Looked::NotFound { page },
                Failure::Untrusted(Check::Revoked) | Failure::Gone => {
                    Looked::Pulled { why: why.unwrap_or(Pulled::TakenDown), title, page, other }
                }
                Failure::NotFound => match client.version(&mv) {
                    Ok(v) if v.project.id == project.id && v.state == "held" => Looked::Pulled { why: Pulled::OnHold, title, page, other },
                    _ => Looked::NotFound { page },
                },
                f => unchecked(f, page),
            };
        }
    };
    let shown = client.version(&mv).ok().filter(|v| v.project.id == project.id);
    let beta = record.channel != "release" || listed.release.as_ref().is_none_or(|e| e.mv != mv);
    Looked::Found(Box::new(Found {
        named: link.version.is_some(),
        newest: newest.map(|e| e.mv.clone()),
        owner: listed.o.clone(),
        beta,
        other,
        shown,
        record,
        project,
    }))
}

/// What the window says of the mod itself, wherever it goes. Every text is the site's, cut to a line it can show.
#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct About {
    pub mods: Vec<String>,
    pub title: String,
    pub maker: Option<String>,
    pub summary: String,
    pub version: String,
    pub beta: bool,
    pub size: u64,
    pub adult: bool,
    pub page: String,
    pub picture: bool,
    /// What the site's checks found, as facts.
    pub facts: Vec<Fact>,
    /// None: the version's page could not be read, so nothing is said of the checks.
    pub checks: Option<Checked>,
    pub changes: Option<String>,
    pub withdrawn: bool,
    /// The project offers another version that is fine.
    pub other: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Checked {
    pub ok: bool,
    pub complete: bool,
    pub no_code: bool,
}

/// How many facts, and names of one fact, the window takes.
const FACTS: usize = 20;

/// The mod's picture as a `data:` address; None: it has none, or it cannot be had from the site's own file host.
pub fn picture(site: &Site, found: &Found) -> Option<String> {
    use base64::Engine as _;
    let bytes = site.client().picture(found.project.icon.as_deref()?).ok()?;
    Some(format!("data:image/png;base64,{}", base64::engine::general_purpose::STANDARD.encode(bytes)))
}

impl Found {
    /// The project's title; one with nothing to read is its address.
    pub(super) fn title(&self) -> String {
        let title = shown(&self.project.title);
        if title.chars().any(|c| !matches!(c, '\u{200c}' | '\u{200d}')) { title } else { self.project.slug.clone() }
    }

    pub fn about(&self) -> About {
        let page = self.shown.as_ref();
        About {
            mods: self.mods().iter().map(|(kind, id)| key(*kind, id)).collect(),
            title: self.title(),
            maker: self.project.maker().map(shown),
            summary: shown(&self.project.summary),
            version: shown(&self.record.version),
            beta: self.record.channel != "release",
            size: self.record.primary().size,
            adult: self.project.adult,
            page: self.project.page(),
            picture: self.project.icon.is_some(),
            facts: page.map(|v| v.review.facts.iter().take(FACTS).map(|f| Fact {
                id: shown(&f.id), label: shown(&f.label), names: f.names.iter().take(FACTS).map(|n| shown(n)).collect(),
            }).collect()).unwrap_or_default(),
            checks: page.map(|v| Checked { ok: v.checks.ok, complete: v.checks.complete, no_code: v.checks.no_code }),
            changes: page.and_then(|v| change_notes(&v.changelog)),
            withdrawn: self.record.withdrawn,
            other: self.other,
        }
    }

    /// The mods of its main file, the main one first.
    pub fn mods(&self) -> Vec<(ModKind, String)> {
        mods_of(&self.record)
    }

    pub(super) fn owner(&self) -> Option<&str> {
        self.owner.as_deref()
    }

    /// The mod's name as its file says it, else the project's or its optional file's.
    pub(super) fn name(&self, kind: ModKind, id: &str) -> String {
        let part = self.shown.as_ref().and_then(|v| {
            v.parts.iter().find(|p| super::mod_kind(&p.kind) == Some(kind) && p.mod_id.eq_ignore_ascii_case(id))
        });
        match part {
            Some(p) => shown(&p.name),
            None if self.record.parts.is_none() && mods_of(&self.record).iter().any(|(k, m)| *k == kind && m.eq_ignore_ascii_case(id)) => self.title(),
            None => match of_record(&self.record, kind, id) {
                // (as the window lists it)
                Some(of) if of.file > 0 && mods_in(&self.record, of.file).len() == 1 => file_title(&self.record, of.file),
                _ => shown(id),
            },
        }
    }

    /// The mods of a file that holds several. `have`: the version of the copy one takes the place of.
    pub(super) fn parts(&self, have: impl Fn(ModKind, &str) -> Option<String>) -> Vec<FilePart> {
        self.record.parts.iter().flatten().filter_map(|p| Some((super::mod_kind(&p.kind)?, p))).map(|(kind, p)| FilePart {
            name: self.name(kind, &p.mod_id),
            version: shown(if p.version.is_empty() { &self.record.version } else { &p.version }),
            side: p.side.clone(),
            have: have(kind, &p.mod_id),
        }).collect()
    }

    pub(super) fn newest(&self) -> Option<&str> {
        self.newest.as_deref()
    }

    /// The file `n` of the version (0: the main one), for a mod that is `version` in it.
    pub(super) fn source(&self, n: usize, version: String, same_source: Option<bool>, owner_changed: Option<bool>) -> Source {
        let file = &self.record.files[n];
        Source::Catalog {
            project: self.project.id.clone(),
            version_id: self.record.id.clone(),
            version,
            sha256: file.sha256.clone(),
            size: file.size,
            beta: self.beta,
            same_source,
            owner: self.owner.clone(),
            owner_changed,
            named: self.named,
        }
    }
}

/// Where a copy that is not this project's came from.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "kebab-case")]
pub enum From {
    Github,
    Nexus,
    File,
}

/// Which row of the window it is, for one profile.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "kebab-case", rename_all_fields = "camelCase", tag = "row")]
pub enum Row {
    New,
    /// In the Library, not in this profile: nothing to download.
    InLibrary,
    /// `key`: the mod in the profile (`<kind>/<id>`). `from`: when set, the copy has the same bytes from another place;
    /// taking it over switches its updates to kiln.nexus without a download.
    Same {
        key: String,
        #[serde(skip_serializing_if = "Option::is_none")]
        from: Option<From>,
    },
    Older { have: String },
    Newer { have: String },
    /// `newer`: the player's copy has the higher version.
    Elsewhere { have: String, from: From, newer: bool },
    /// `keys`: the mods of the download that `pack` brings.
    Pack { pack: String, keys: Vec<String> },
    /// `api`: the mod API the version needs; `needs_kiln`: the versions of Kiln the mod itself asks for (one of them, or
    /// both); `has`: the Kiln in a game of the profile.
    NeedsKiln {
        #[serde(skip_serializing_if = "Option::is_none")]
        api: Option<String>,
        #[serde(skip_serializing_if = "Option::is_none")]
        needs_kiln: Option<String>,
        has: String,
    },
    /// It names older Kilns alone, by mod API or by its `kiln` range: updating Kiln is no help. `has`: a Kiln that does not
    /// load it, the one in a game of the profile or the newer one this launcher would bring.
    OlderKiln { has: String },
    NoKiln,
}

/// A mod that comes along, or changes along.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Also {
    pub name: String,
    pub version: String,
    pub needed_by: String,
    /// The version that is there, which `needed_by` does not work with. None: the mod is not there.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub have: Option<String>,
    /// Nothing needs it: it is in the same download as `needed_by`.
    #[serde(skip_serializing_if = "std::ops::Not::not")]
    pub part: bool,
}

impl Also {
    /// What `group` changes and brings beside its first `mods` and `brings`, which are the link's own.
    fn of(group: &Group, mods: usize, brings: usize) -> Vec<Also> {
        let version = |s: &Source| if let Source::Catalog { version_id, .. } = s { Some(version_id.clone()) } else { None };
        // the needed mod whose download a part is in
        let main = |source: &Source| group.mods.iter().find(|m| m.needed_by.is_some() && version(&m.source).is_some() && version(&m.source) == version(source))
            .map(|m| m.name.clone()).unwrap_or_default();
        let changes = group.mods.iter().skip(mods).map(|m| Also {
            name: m.name.clone(), version: m.version.clone(), have: Some(shown(&m.from.version)), part: m.needed_by.is_none(),
            needed_by: m.needed_by.clone().unwrap_or_else(|| main(&m.source)),
        });
        changes.chain(group.brings.iter().skip(brings).map(|a| Also {
            name: a.name.clone(), version: a.version.clone(), have: None, part: a.needed_by.is_none(),
            needed_by: a.needed_by.clone().unwrap_or_else(|| main(&a.source)),
        })).collect()
    }
}

/// One mod of a file that holds several.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct FilePart {
    pub name: String,
    pub version: String,
    /// `server`, `client` or `both`.
    pub side: String,
    /// The version of the copy it takes the place of.
    pub have: Option<String>,
}

/// Why it cannot go into this profile, and the page to get what is missing.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Stopped {
    pub message: String,
    pub page_url: Option<String>,
    /// It could not be found out just now: asking again helps.
    pub again: bool,
}

impl Stopped {
    pub(super) fn of((why, message, page_url): super::updates::Stopped) -> Self {
        Self { message, page_url, again: why == Why::NotChecked }
    }
}

/// What the window says about one profile.
#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct View {
    #[serde(skip)]
    created: String,
    #[serde(flatten)]
    pub row: Row,
    pub also: Vec<Also>,
    pub parts: Vec<FilePart>,
    /// Mods the profile has that the new version no longer holds.
    pub leaves: Vec<String>,
    pub stopped: Option<Stopped>,
    /// The project changed hands since the copy in the profile came in.
    pub new_owner: bool,
    /// Its author withdrew this version: it is had only because the link names it, for a while yet.
    pub withdrawn: bool,
    pub download_bytes: u64,
    /// Kiln can't tell whether it fits the Kiln in the game.
    pub unknown_fit: bool,
    /// A game of the profile runs: it goes in once that closes.
    pub running: bool,
    pub server_bound: bool,
    pub keeps_none: bool,
    /// The version's optional files that Kiln can install.
    pub optional: Vec<OptionalFile>,
    /// It has files that are downloads by hand, on its page.
    pub by_hand: bool,
    /// What the site says of its optional files could not be had just now ([`Record::main_only`]).
    pub unknown_files: bool,
    /// The button would change nothing: the version is there, and so are the ticked files alone.
    pub nothing: bool,
    /// The ticks this was made for.
    #[serde(skip)]
    ticks: Option<Vec<String>>,
}

impl View {
    /// Only the player's yes lets it in.
    fn asks(&self) -> bool {
        self.new_owner || self.withdrawn || matches!(self.row, Row::Newer { .. } | Row::Elsewhere { .. } | Row::Same { from: Some(_), .. })
    }
}

#[derive(Clone)]
pub(super) struct Have {
    pub kind: ModKind,
    pub r: LibraryRef,
    pub enabled: bool,
}

pub(super) fn have(profile: &Profile, kind: ModKind, id: &str) -> Option<Have> {
    entry(profile, kind, id).map(|m: &ProfileMod| Have {
        kind,
        r: LibraryRef { kind, id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone() },
        enabled: m.enabled,
    })
}

/// The copies a profile or a server has, as they stand to one version of one project.
pub(super) struct Copies<'a> {
    pub ledger: &'a Ledger,
    pub receipts: &'a ReceiptFile,
    pub project: &'a str,
    pub record: &'a Record,
}

impl Copies<'_> {
    /// Its bytes are those of the version's file that has this mod.
    fn same_file(&self, r: &LibraryRef) -> bool {
        let n = of_record(self.record, r.kind, &r.id).map_or(0, |of| of.file);
        self.receipts.receipt(r).and_then(|x| x.artifact_sha256.as_deref()) == Some(self.record.files[n].sha256.as_str())
    }

    /// Exactly the version asked about, already this project's.
    pub fn is_this(&self, site: &Site, r: &LibraryRef) -> bool {
        (self.ledger.of(r).is_some_and(|c| c.project == self.project && c.is(&self.record.id))
            || self.ledger.of(r).is_none() && self.ledger.linked(r).is_some_and(|a| a.project == self.project) && self.same_file(r))
            && !site.elsewhere(r, self.project)
    }

    /// Same file as this version, from another place (not mapped by hand and not another project of the site): can
    /// become this project's without a download or change of files.
    pub fn take_over(&self, site: &Site, r: &LibraryRef) -> bool {
        self.same_file(r)
            && self.elsewhere(site, r)
            && self.receipts.manual(r.kind, &r.id).is_none()
            && self.ledger.of(r).is_none()
    }

    /// Exactly the version asked about, or the same bytes from another place.
    pub fn is_version(&self, r: &LibraryRef) -> bool {
        self.ledger.of(r).is_some_and(|c| c.project == self.project && c.is(&self.record.id)) || self.same_file(r)
    }

    /// This project's: it came from there, or it is one of this version's files.
    pub fn is_own(&self, r: &LibraryRef) -> bool {
        self.ledger.of(r).is_some_and(|c| c.project == self.project) || self.is_version(r)
    }

    /// Not this project's, as far as Kiln knows: only the player's yes puts this version in its place. (A mod the player
    /// linked to the project is its own, unless it has another source.)
    pub fn elsewhere(&self, site: &Site, r: &LibraryRef) -> bool {
        let known = self.ledger.of(r).is_some() || self.ledger.linked(r).is_some_and(|a| a.project == self.project);
        !known || site.elsewhere(r, self.project)
    }

    /// The version a copy has: the download's number where Kiln knows it, else the mod's own.
    pub fn version(&self, r: &LibraryRef) -> String {
        shown(self.ledger.of(r).map_or(&r.version, |c| &c.version))
    }

    /// Whether the version asked about is an older one than the copy `r`. (The same number may be published again.)
    pub fn is_older(&self, r: &LibraryRef, newest: Option<&str>) -> bool {
        let Some(copy) = self.ledger.of(r).filter(|c| c.project == self.project) else {
            // one the player linked is known by its own number alone
            return of_record(self.record, r.kind, &r.id).is_some_and(|of| newer(&r.version, &of.version));
        };
        newer(&copy.version, &self.record.version) || newest.is_some_and(|mv| mv != self.record.id && copy.is(mv))
    }

    pub fn came_from(&self, r: &LibraryRef) -> From {
        came_from(self.receipts, r)
    }
}

/// Where a copy that is not a project's own came from.
pub(super) fn came_from(receipts: &ReceiptFile, r: &LibraryRef) -> From {
    let provider = receipts.receipt(r).map(|x| x.provider);
    match (provider, receipts.source(r.kind, &r.id).map(|s| s.identity.provider)) {
        (Some(ReceiptProvider::Github), _) | (_, Some(Provider::Github)) => From::Github,
        (Some(ReceiptProvider::Nexus), _) | (_, Some(Provider::Nexus)) => From::Nexus,
        _ => From::File,
    }
}

pub(super) fn key(kind: ModKind, id: &str) -> String {
    format!("{}/{id}", kind.as_str())
}

/// Whether a download will be on where these copies of it are: new mods are, and a copy that is off stays off.
pub(super) fn stays_on(present: &[Have]) -> bool {
    present.is_empty() || present.iter().any(|h| h.enabled)
}

/// What a download changes among the mods of a profile, or of a server read as one.
pub(super) struct Changes {
    pub group: Group,
    pub also: Vec<Also>,
    pub stopped: Option<Stopped>,
    pub new_owner: bool,
}

impl Changes {
    fn none(id: String) -> Changes {
        Changes { group: Group { id, mods: Vec::new(), brings: Vec::new(), leaves: Vec::new() }, also: Vec::new(), stopped: None, new_owner: false }
    }
}

/// What the download meets there.
pub(super) struct At<'a> {
    pub profile: &'a Profile,
    pub games: &'a [Runtime],
    pub copies: &'a Copies<'a>,
    /// The copies of the download's mods that are there.
    pub present: &'a [Have],
    /// The copies of the project's earlier versions that the new one no longer holds, and those of the optional files that
    /// are not ticked.
    pub dropped: &'a [Have],
    pub picks: &'a Picks,
}

/// The files of `record` that `group` takes mods from.
pub(super) fn files_of(record: &Record, group: &Group) -> BTreeSet<usize> {
    let mods = group.mods.iter().map(|m| (m.kind, &m.id)).chain(group.brings.iter().map(|a| (a.kind, &a.id)));
    mods.filter_map(|(kind, id)| of_record(record, kind, id)).map(|of| of.file).collect()
}

/// The copies it replaces, the parts it brings and takes away, and the mods it needs. `mods`: the download's mods that
/// go there; `all`: every mod the download holds.
pub(super) fn changes(ctx: &Ctx, site: &Site, found: &Found, at: &At, mods: &[(ModKind, String)], all: &[(ModKind, String)])
                      -> Result<Changes> {
    let dirs = ctx.dirs;
    let record = &found.record;
    let project = found.project.id.as_str();
    let At { profile, games, copies, present, dropped, picks } = *at;
    let ledger = copies.ledger;
    let first = mods.first().cloned().or_else(|| dropped.first().map(|h| (h.kind, h.r.id.clone())));
    let Some((main_kind, main_id)) = first else { return Ok(Changes::none(String::new())) };
    let mut group = Group { id: key(main_kind, &main_id), mods: Vec::new(), brings: Vec::new(), leaves: Vec::new() };
    let mut also = Vec::new();
    let mut stopped = None;
    let mut new_owner = false;
    // the parts that came with the copies that are there: one of them that is not was taken out on purpose
    let before: Vec<(ModKind, String)> = present.iter().chain(dropped)
        .filter_map(|h| ledger.of(&h.r).filter(|c| c.project == project))
        .flat_map(|c| c.mods.iter().cloned())
        .collect();
    let notes = found.shown.as_ref().and_then(|v| change_notes(&v.changelog));
    let paths: Vec<_> = games.iter().map(|g| g.game.path.clone()).collect();
    for (kind, id) in mods {
        let Some(of) = of_record(record, *kind, id) else { continue };
        let name = found.name(*kind, id);
        match present.iter().find(|h| h.kind == *kind && h.r.id.eq_ignore_ascii_case(id)) {
            Some(h) if copies.is_this(site, &h.r) || copies.take_over(site, &h.r) || of.file > 0 && copies.is_version(&h.r) => {}
            // (one the player put in the place of an optional file's stays; only a tick of theirs changes it)
            Some(h) if picks.have.contains(&of.file) && copies.elsewhere(site, &h.r) => {}
            Some(h) => {
                // (what the window calls somebody else's, the engine takes only with a yes)
                let same_source = if copies.elsewhere(site, &h.r) { Some(false) } else { site.same_source(&h.r, project) };
                let owner_changed = ledger.owner_of(&h.r, project).zip(found.owner.as_deref()).map(|(had, now)| had != now);
                new_owner |= owner_changed == Some(true);
                group.mods.push(PlanMod {
                    kind: *kind,
                    id: h.r.id.clone(),
                    name,
                    from: h.r.clone(),
                    version: of.version.clone(),
                    source: found.source(of.file, of.version.clone(), same_source, owner_changed),
                    fit: fit(games, found, *kind, &of.api, of.side),
                    side: Some(of.side),
                    shared_with_server: shared_with_server(dirs, &h.r),
                    published: Some(crate::util::rfc3339(record.published / 1000)),
                    notes: notes.clone(),
                    size: Some(record.files[of.file].size),
                    data_too_big: crate::updates::before::data_too_big(dirs, profile, &paths, &h.r.id),
                    // (the tick is the yes: the window says whose copy its file takes the place of)
                    confirmed: of.file > 0 && same_source == Some(false),
                    page_url: Some(found.project.page()),
                    needed_by: None,
                });
            }
            // (a file that is ticked now comes whole)
            None if lists(&before, *kind, id) && (of.file == 0 || picks.have.contains(&of.file)) => {}
            // (also when the Library has it: the download is left out then, but not the last look at whether it was pulled)
            None => {
                let source = found.source(of.file, of.version.clone(), None, None);
                group.brings.push(Addition { kind: *kind, id: id.clone(), name, version: of.version, source, needed_by: None, chosen: of.file > 0 });
            }
        }
    }
    for h in dropped {
        group.leaves.push(LeavingMod { kind: h.kind, id: h.r.id.clone(), name: name_of(dirs, &h.r), from: h.r.clone(), enabled: h.enabled,
            chosen: of_record(record, h.kind, &h.r.id).is_some_and(|of| of.file > 0) });
    }
    let planned: Vec<(ModKind, String)> = all.iter().cloned().chain(dropped.iter().map(|h| (h.kind, h.r.id.clone()))).collect();
    let (own_mods, own_brings) = (group.mods.len(), group.brings.len());
    let place = Place { ctx, profile, games, others: &[] };
    // (a file that stays as it is needs nothing new)
    let files = files_of(record, &group);
    let needs = site.needed(&place, record, &files, &found.title(), stays_on(present), &planned).and_then(|needed| {
        group.brings.extend(needed.brings);
        group.mods.extend(needed.mods);
        // (the link's own version is put together above)
        site.arrange(&place, &mut group, BTreeSet::from([(project.to_string(), record.id.clone())]))
    });
    match needs {
        Ok(_) => also = Also::of(&group, own_mods, own_brings),
        Err(why) => stopped = Some(Stopped::of(why)),
    }
    Ok(Changes { group, also, stopped, new_owner })
}

/// What the window says about `profile`, and the plan its button carries out. Reads only. The optional files that are
/// there stay, and none is added.
pub fn view(ctx: &Ctx, site: &Site, found: &Found, profile: &str) -> Result<(View, Plan)> {
    view_with(ctx, site, found, profile, None)
}

/// [`view`] with the optional files the player ticked ([`OptionalFile::id`]), those that are there already too. None: as
/// they are now.
pub fn view_with(ctx: &Ctx, site: &Site, found: &Found, profile: &str, ticks: Option<&[String]>) -> Result<(View, Plan)> {
    let dirs = ctx.dirs;
    let record = &found.record;
    let project = found.project.id.as_str();
    let profile = crate::profile::get(dirs, profile)?;
    let games = games(ctx, &profile.id)?;
    let pins = Pins::of(dirs, &profile.id)?;
    let ledger = site.ledger();
    let receipts = site.receipts()?;
    let own = mods_of(record);
    let Some((main_kind, main_id)) = own.first().cloned() else {
        return Err(Error::new(ErrorCode::Unsupported, "This is a kind of mod this Kiln doesn't know. Update Kiln first."));
    };
    let copies = Copies { ledger: &ledger, receipts: &receipts, project, record };
    let there: Vec<Have> = ModKind::ALL.iter().flat_map(|kind| profile.mods.list(*kind).iter().filter_map(|m| have(&profile, *kind, &m.id))).collect();
    let anywhere = |_: Side| true;
    let picks = Picks::of(&copies, &there, &anywhere, ticks);
    let mods: Vec<(ModKind, String)> = own.iter().cloned().chain(picks.mods(record, &anywhere)).collect();

    let present: Vec<Have> = mods.iter().filter_map(|(k, id)| have(&profile, *k, id)).collect();
    // copies of this project's earlier versions that the new one no longer holds, and of optional files without a tick
    let dropped: Vec<Have> = there.iter().filter(|h| !lists(&mods, h.kind, &h.r.id) && leaves(&copies, h)).cloned().collect();
    let here = site.held(record, 0);
    let held = here.is_some();

    // the main mod first; the row is about the main file, and the list about the others
    let of_main = |h: &&Have| if ledger.is_optional(&h.r) { lists(&own, h.kind, &h.r.id) } else { !is_beside(record, h) };
    let is_main = |h: &&Have| h.kind == main_kind && h.r.id.eq_ignore_ascii_case(&main_id);
    let main_first = |list: Vec<&'_ Have>| -> Option<Have> { list.iter().copied().find(is_main).or(list.first().copied()).cloned() };
    // (an optional file's copy with the same bytes stays, wherever it came from)
    let need_change = |h: &Have| !copies.is_this(site, &h.r) && (!copies.take_over(site, &h.r) || pins.by(h.kind, &h.r.id).is_some())
        && !(is_beside(record, h) && copies.is_version(&h.r));
    let changing: Vec<&Have> = present.iter().filter(|h| need_change(h)).chain(&dropped).collect();
    let own_changing: Vec<&Have> = changing.iter().copied().filter(of_main).collect();
    let pack = changing.iter().find_map(|h| pins.by(h.kind, &h.r.id));
    let other = own_changing.iter().find(|h| copies.elsewhere(site, &h.r));
    let mut row = if let Some(pack) = pack {
        let keys = present.iter().chain(&dropped).filter(|h| pins.by(h.kind, &h.r.id).is_some()).map(|h| key(h.kind, &h.r.id)).collect();
        Row::Pack { pack: shown(pack), keys }
    } else if let Some(other) = other {
        let to = of_record(record, other.kind, &other.r.id).map_or_else(|| record.version.clone(), |of| of.version);
        Row::Elsewhere { have: shown(&other.r.version), from: copies.came_from(&other.r), newer: newer(&other.r.version, &to) }
    } else if let Some(old) = main_first(own_changing) {
        let have = copies.version(&old.r);
        if copies.is_older(&old.r, found.newest.as_deref()) { Row::Newer { have } } else { Row::Older { have } }
    } else if let Some(first) = main_first(present.iter().filter(of_main).collect()) {
        let from = main_first(present.iter().filter(of_main).filter(|h| copies.take_over(site, &h.r)).collect()).map(|h| copies.came_from(&h.r));
        Row::Same { key: key(first.kind, &first.r.id), from }
    } else if held {
        Row::InLibrary
    } else {
        Row::New
    };

    if !matches!(row, Row::Same { .. } | Row::Pack { .. })
        && let Some(no) = kiln_stops(dirs, &games, found, &own, here.as_deref())
    {
        row = no;
    }
    let cannot = |n: usize| wrong_kiln(dirs, &games, found, &mods_in(record, n), Some(n), site.held(record, n).as_deref());
    let optional = picks.list(site, &copies, &there, cannot);
    let mut settled = matches!(row, Row::Pack { .. } | Row::NeedsKiln { .. } | Row::OlderKiln { .. } | Row::NoKiln);

    let Changes { group, also, mut stopped, new_owner } = if settled {
        Changes::none(key(main_kind, &main_id))
    } else {
        let at = At { profile: &profile, games: &games, copies: &copies, present: &present, dropped: &dropped, picks: &picks };
        changes(ctx, site, found, &at, &mods, &mods)?
    };
    let nothing = group.mods.is_empty() && group.brings.is_empty() && group.leaves.is_empty();
    // (the main mod is there and its optional files are as ticked: whatever it needs, nothing is asked)
    if nothing && matches!(row, Row::Same { .. }) {
        (settled, stopped) = (true, None);
    } else if !settled {
        stopped = stops(found, &picks, &optional, there.iter().any(|h| waits(&copies, h))).or(stopped);
    }

    let mut files: Vec<(String, String, u64)> = group.mods.iter().filter_map(|m| downloads(&m.source))
        .chain(group.brings.iter().filter_map(|a| downloads(&a.source))).collect();
    files.sort();
    files.dedup();
    files.retain(|(version, sha256, _)| !site.holds(version, sha256));
    let download_bytes = files.iter().map(|(_, _, size)| size).sum();

    let running = crate::modpack::pack::running_game(dirs, &profile.id, &mut |g| (ctx.running)(g))?;
    let parts = found.parts(|kind, id| {
        present.iter().find(|h| h.kind == kind && h.r.id.eq_ignore_ascii_case(id) && need_change(h)).map(|h| copies.version(&h.r))
    });
    let goes_in = |kind: ModKind, id: &str| group.mods.iter().any(|m| m.kind == kind && m.id.eq_ignore_ascii_case(id))
        || group.brings.iter().any(|a| a.kind == kind && a.id.eq_ignore_ascii_case(id));
    let unknown_fit = !settled && mods.iter().filter(|(kind, id)| goes_in(*kind, id)).filter_map(|(kind, id)| Some((*kind, of_record(record, *kind, id)?)))
        .any(|(kind, of)| fit(&games, found, kind, &of.api, of.side) == Compatibility::Unknown);
    let keeps_none = crate::kept::keep_count(dirs) == 0;
    let view = View {
        created: profile.created.clone(),
        row,
        also,
        parts,
        // (what the player took a tick from, the list says)
        leaves: group.leaves.iter().filter(|l| !l.chosen).map(|l| l.name.clone()).collect(),
        stopped,
        new_owner,
        withdrawn: record.withdrawn,
        download_bytes,
        unknown_fit,
        running: running.is_some(),
        server_bound: profile.server.is_some(),
        keeps_none,
        optional,
        by_hand: record.has_by_hand(),
        unknown_files: record.main_only,
        nothing,
        ticks: ticks.map(<[String]>::to_vec),
    };
    let plan = Plan {
        groups: if settled || nothing || view.stopped.is_some() { Vec::new() } else { vec![group] },
        blocked: Vec::new(),
        running: running.map(|g| g.id),
        server_bound: view.server_bound,
        keeps_none,
        download_bytes,
        profile: profile.id,
    };
    Ok((view, plan))
}

/// The version, the file and the size of what is downloaded for a mod.
pub(super) fn downloads(s: &Source) -> Option<(String, String, u64)> {
    if let Source::Catalog { version_id, sha256, size, .. } = s { Some((version_id.clone(), sha256.clone(), *size)) } else { None }
}

/// Whether the copy is a mod of one of the version's optional files.
pub(super) fn is_beside(record: &Record, h: &Have) -> bool {
    of_record(record, h.kind, &h.r.id).is_some_and(|of| of.file > 0)
}

/// Whether a copy that none of the files that go in holds is taken out: the project's own.
pub(super) fn leaves(copies: &Copies, h: &Have) -> bool {
    copies.is_own(&h.r) && !unknown(copies, h)
}

/// The main file does not hold it, and what the site says of the optional ones could not be had: it may be in one of them.
fn unknown(copies: &Copies, h: &Have) -> bool {
    copies.record.main_only && copies.is_own(&h.r) && of_record(copies.record, h.kind, &h.r.id).is_none()
}

/// Nobody knows what became of the copy in this version. (One of this very version stays as it is.)
pub(super) fn waits(copies: &Copies, h: &Have) -> bool {
    unknown(copies, h) && !copies.is_version(&h.r)
}

/// What the ticks themselves stop: a file for another Kiln, or (`waits`) files nobody can say anything of just now.
pub(super) fn stops(found: &Found, picks: &Picks, optional: &[OptionalFile], waits: bool) -> Option<Stopped> {
    if waits {
        let message = format!("Couldn't check the optional files of {} on kiln.nexus. Try again in a moment.", found.title());
        return Some(Stopped { message, page_url: None, again: true });
    }
    let (n, file) = picks.offered.iter().zip(optional).find(|(_, f)| f.ticked && f.cannot.is_some())?;
    let title = file_title(&found.record, *n);
    let message = if matches!(file.cannot, Some(Row::OlderKiln { .. })) {
        format!("{title} is made for an older Kiln. Take its tick off to go on without it.")
    } else {
        format!("{title} needs a newer Kiln. Update Kiln first, or take its tick off to go on without it.")
    };
    Some(Stopped { message, page_url: None, again: false })
}

pub(super) fn has_core(folder: &std::path::Path) -> bool {
    folder.join("kiln").join("kiln-core.dll").is_file()
}

pub(super) fn fit(games: &[Runtime], found: &Found, kind: ModKind, api: &Option<String>, side: Side) -> Compatibility {
    let declared = api.clone().or_else(|| found.record.api.clone()).map(|api_version| Declared { side, api_version });
    let mut all = !games.is_empty();
    for g in games {
        let verdict = g.kiln.as_ref().map_or(Compatibility::Unknown, |(_, has)| {
            github_select::compatibility_for_kind(declared.as_ref(), has, None, kind)
        });
        match verdict {
            Compatibility::Incompatible => return Compatibility::Incompatible,
            Compatibility::Compatible => {}
            Compatibility::Unknown => all = false,
        }
    }
    if all { Compatibility::Compatible } else { Compatibility::Unknown }
}

/// Without Kiln in any game of the profile nothing goes in; a version that needs a newer mod API than one of them has
/// waits for a Kiln update. A Kiln that cannot be named (one of another build) rules nothing out.
fn kiln_stops(dirs: &DataDirs, games: &[Runtime], found: &Found, mods: &[(ModKind, String)], here: Option<&[LibraryRef]>) -> Option<Row> {
    if !games.iter().any(|g| g.kiln.is_some() || has_core(&g.game.path)) {
        return Some(Row::NoKiln);
    }
    wrong_kiln(dirs, games, found, mods, None, here)
}

/// What stops `mods` in one of `games`: a Kiln that is too new for one of them, or else one that is too old. By the mod API
/// the site's record names, or by the `kiln` range the mod itself names: its own file's, of a copy the Library holds
/// (`here`), else the one the record has. `beside`: the optional file they are in. Too new comes first: updating another game's Kiln would not help then.
pub(super) fn wrong_kiln(dirs: &DataDirs, games: &[Runtime], found: &Found, mods: &[(ModKind, String)], beside: Option<usize>, here: Option<&[LibraryRef]>)
                         -> Option<Row> {
    let mut too_old = None;
    for (kind, id) in mods {
        let copy = here.into_iter().flatten().find(|r| r.kind == *kind && r.id.eq_ignore_ascii_case(id));
        let declared = of_record(&found.record, *kind, id)
            .and_then(|of| Some(Declared { side: of.side, api_version: of.api.or_else(|| found.record.api.clone())? }));
        for g in games {
            let Some((version, has)) = &g.kiln else { continue };
            let on = std::slice::from_ref(g);
            if declared.as_ref().is_some_and(|d| github_select::asks_older_kiln(d, has, *kind))
                || copy.is_some_and(|r| is_for_older_kiln(dirs, r, on))
                || found.record.kiln_ranges(beside).any(|range| asks_older_kiln(range, on))
            {
                let has = if newer(crate::version(), version) { crate::version() } else { version.as_str() };
                return Some(Row::OlderKiln { has: has.to_string() });
            }
            let api = declared.as_ref().filter(|d| github_select::asks_newer_kiln(d, has, *kind)).map(|d| d.api_version.clone());
            let range = copy.and_then(|r| needs_kiln(dirs, r, on))
                .or_else(|| found.record.kiln_ranges(beside).find(|range| asks_newer_kiln(range, on)).map(str::to_string));
            if too_old.is_none() && (api.is_some() || range.is_some()) {
                too_old = Some(Row::NeedsKiln { api, needs_kiln: range, has: version.clone() });
            }
        }
    }
    too_old
}

/// `plan` with the player's yes to what the window asked about the copies it replaces (a copy from elsewhere, an older
/// version, a new owner, other authors).
pub fn confirmed(plan: &Plan) -> Plan {
    let mut plan = plan.clone();
    for m in plan.groups.iter_mut().flat_map(|g| &mut g.mods) {
        m.confirmed = true;
    }
    plan
}

/// What the window said is not what would happen now.
pub(super) fn changed() -> Error {
    Error::new(ErrorCode::Conflict, "Something changed while this window was open, so nothing was installed.")
        .with_detail(serde_json::json!({ "reason": "changed" }))
}

/// Right after the button: what it does now, if that is what the window `said`. `yes`: the button answers what the window
/// asked. Err with the reason `changed`: the window has to show it anew first (the mod came in meanwhile, a needed one is
/// another, the profile is a server's now).
pub fn as_shown(ctx: &Ctx, site: &Site, found: &Found, profile: &str, said: &View, yes: bool) -> Result<Plan> {
    let (now, plan) = view_with(ctx, site, found, profile, said.ticks.as_deref())?;
    // (a game that started or closed changes when it goes in, which the outcome says)
    let same = View { running: said.running, download_bytes: said.download_bytes, ..now.clone() } == *said;
    if !same || plan.groups.is_empty() || (now.asks() && !yes) {
        return Err(changed());
    }
    Ok(if yes { confirmed(&plan) } else { plan })
}

/// Carries out the plan of a [`view`]. `yes`: the button the player pressed answers what the window asked.
pub fn install(ctx: &Ctx, plan: &Plan, yes: bool, progress: &mut dyn Progress) -> Result<Vec<Outcome>> {
    let plan = if yes { confirmed(plan) } else { plan.clone() };
    apply::update(ctx, &plan, None, progress)
}

/// Other mods of the version in the Library that came out of the exact same files, its optional ones too.
pub(super) fn add_archive_siblings(dirs: &DataDirs, site: &Site, found: &Found, copies: &Copies, refs: &mut Vec<LibraryRef>) {
    for receipt in &copies.receipts.receipts {
        let r = &receipt.library_ref;
        if !refs.contains(r)
            && of_record(&found.record, r.kind, &r.id).is_some()
            && copies.take_over(site, r)
            && apply::in_library(dirs, r)
        {
            refs.push(r.clone());
        }
    }
}

fn take_over_now(dirs: &DataDirs, site: &Site, found: &Found, profile: &str) -> Result<usize> {
    let profile = crate::profile::get(dirs, profile)?;
    let pins = Pins::of(dirs, &profile.id)?;
    let ledger = site.ledger();
    let receipts = site.receipts()?;
    let copies = Copies { ledger: &ledger, receipts: &receipts, project: &found.project.id, record: &found.record };
    let present: Vec<Have> = found.mods().iter().filter_map(|(k, id)| have(&profile, *k, id)).collect();
    if present.iter().any(|h| pins.by(h.kind, &h.r.id).is_some() && !copies.is_this(site, &h.r)) {
        return Ok(0);
    }
    let mut refs: Vec<LibraryRef> = present.iter().filter(|h| copies.take_over(site, &h.r)).map(|h| h.r.clone()).collect();
    if refs.is_empty() {
        return Ok(0);
    }
    add_archive_siblings(dirs, site, found, &copies, &mut refs);
    super::updates::record_take_over(dirs, &refs, &found.record, found.owner())?;
    site.read_again();
    Ok(refs.len())
}

/// Links the profile's copies that are byte for byte `found`'s file to this project (`How::Hash`), without downloading
/// or changing any file. Returns how many copies were linked (0 if nothing could be taken over now).
pub fn take_over(ctx: &Ctx, site: &Site, found: &Found, profile: &str) -> Result<usize> {
    let (view, _) = view(ctx, site, found, profile)?;
    if !matches!(view.row, Row::Same { from: Some(_), .. }) {
        return Ok(0);
    }
    take_over_now(ctx.dirs, site, found, profile)
}

/// Right after the install window's button for a same-file copy from elsewhere: links it if the profile still matches
/// what the window `said`. Err with reason `changed` if anything changed meanwhile.
pub fn take_over_as_shown(ctx: &Ctx, site: &Site, found: &Found, profile: &str, said: &View, yes: bool) -> Result<usize> {
    let (now, _) = view(ctx, site, found, profile)?;
    let same = View { running: said.running, download_bytes: said.download_bytes, ..now.clone() } == *said;
    if !same || !matches!(now.row, Row::Same { from: Some(_), .. }) || !yes {
        return Err(changed());
    }
    let n = take_over_now(ctx.dirs, site, found, profile)?;
    if n == 0 {
        return Err(changed());
    }
    Ok(n)
}
