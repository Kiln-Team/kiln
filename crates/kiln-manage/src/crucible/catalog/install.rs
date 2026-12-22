//! Installing one mod from its link ([`ModLink`]): what the site says of it ([`look`]), what that means for a profile
//! ([`view`]), and the install ([`install`]). The install is the update engine's: the plan `view` made is downloaded,
//! imported, switched and undone as an update is, one group with one save. Nothing is written before [`install`].

use super::updates::ledger::Ledger;
use super::updates::{Site, entry, lists, mods_of, of_record};
use super::answers::Fact;
use super::{Check, Failure, ModLink, ModVersion, Project, Record, RevokedWhy, Want};
use crate::library::LibraryRef;
use crate::manifest::{ModKind, Side};
use crate::modpack::pack::Pins;
use crate::paths::DataDirs;
use crate::profile::{Profile, ProfileMod};
use crate::task::Progress;
use crate::updates::apply::{
    self, Addition, Ctx, Group, LeavingMod, Outcome, Plan, PlanMod, Runtime, Source, change_notes, games, in_library, name_of, newer,
    shared_with_server, shown,
};
use crate::updates::github_select::{self, Declared};
use crate::updates::receipt::{ReceiptFile, ReceiptProvider};
use crate::updates::status::Compatibility;
use crate::{Error, ErrorCode, Result};
use serde::Serialize;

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
    owner: Option<String>,
    beta: bool,
    /// When the site signed its list (Unix seconds).
    signed: i64,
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
    let project = match client.project(&link.slug) {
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
    // (a project the list does not have yet: nothing says whose it is, so nothing is installed)
    let Some(listed) = listed else { return unchecked(Failure::NOT_CHECKED, page) };
    let other = newest.is_some_and(|e| e.mv != mv);
    let want = Want { id: &mv, project: Some(&project.id), exact: link.version.is_some() };
    let record = match client.record_by(&want, &feed) {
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
        owner: listed.o.clone(),
        beta,
        signed: feed.generated() / 1000,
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
    let kind = if bytes.starts_with(b"\x89PNG") { "png" } else { "jpeg" };
    Some(format!("data:image/{kind};base64,{}", base64::engine::general_purpose::STANDARD.encode(bytes)))
}

impl Found {
    pub fn about(&self) -> About {
        let page = self.shown.as_ref();
        About {
            title: shown(&self.project.title),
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

    pub(super) fn owner(&self) -> Option<&str> {
        self.owner.as_deref()
    }

    /// The mod's name as its file says it, else the project's.
    pub(super) fn name(&self, kind: ModKind, id: &str) -> String {
        let part = self.shown.as_ref().and_then(|v| {
            v.parts.iter().find(|p| super::mod_kind(&p.kind) == Some(kind) && p.mod_id.eq_ignore_ascii_case(id))
        });
        match part {
            Some(p) => shown(&p.name),
            None if self.record.parts.is_none() => shown(&self.project.title),
            None => shown(id),
        }
    }

    pub(super) fn source(&self, version: String, same_source: Option<bool>, owner_changed: Option<bool>) -> Source {
        Source::Catalog {
            project: self.project.id.clone(),
            version_id: self.record.id.clone(),
            version,
            sha256: self.record.primary().sha256.clone(),
            size: self.record.primary().size,
            beta: self.beta,
            signed: self.signed,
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
    /// `key`: the mod in the profile (`<kind>/<id>`).
    Same { key: String },
    Older { have: String },
    Newer { have: String },
    Elsewhere { have: String, from: From },
    /// `keys`: the mods of the download that `pack` brings.
    Pack { pack: String, keys: Vec<String> },
    /// `api`: the mod API the version needs; `has`: the Kiln in a game of the profile.
    NeedsKiln { api: String, has: String },
    NoKiln,
}

/// A mod that comes along.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Also {
    pub name: String,
    pub version: String,
    pub needed_by: String,
}

/// One mod of a file that holds several.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct FilePart {
    pub name: String,
    pub version: String,
    /// `server`, `client` or `both`.
    pub side: String,
}

/// Why it cannot go into this profile, and the page to get what is missing.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Stopped {
    pub message: String,
    pub page_url: Option<String>,
}

/// What the window says about one profile.
#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct View {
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
    /// A game of the profile runs: it goes in once that closes.
    pub running: bool,
    pub server_bound: bool,
    pub keeps_none: bool,
}

struct Have {
    kind: ModKind,
    r: LibraryRef,
    enabled: bool,
}

fn have(profile: &Profile, kind: ModKind, id: &str) -> Option<Have> {
    entry(profile, kind, id).map(|m: &ProfileMod| Have {
        kind,
        r: LibraryRef { kind, id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone() },
        enabled: m.enabled,
    })
}

/// The copies a profile or a server has, as they stand to one version of one project.
pub(super) struct Copies<'a> {
    pub dirs: &'a DataDirs,
    pub ledger: &'a Ledger,
    pub receipts: &'a ReceiptFile,
    pub project: &'a str,
    pub record: &'a Record,
}

impl Copies<'_> {
    fn same_file(&self, r: &LibraryRef) -> bool {
        self.receipts.receipt(r).and_then(|x| x.artifact_sha256.as_deref()) == Some(self.record.primary().sha256.as_str())
    }

    /// Exactly the version asked about.
    pub fn is_this(&self, r: &LibraryRef) -> bool {
        self.ledger.of(r).is_some_and(|c| c.project == self.project && c.is(&self.record.id)) || self.same_file(r)
    }

    pub fn of_this_project(&self, r: &LibraryRef) -> bool {
        match self.ledger.of(r) {
            Some(c) => c.project == self.project,
            None => self.ledger.linked(r).is_some_and(|a| a.project == self.project) || self.same_file(r),
        }
    }

    pub fn came_from(&self, r: &LibraryRef) -> From {
        let provider = self.receipts.receipt(r).map(|x| x.provider);
        let source = self.receipts.source(r.kind, &r.id).and_then(|s| s.spec.as_ref());
        match (provider, source) {
            (Some(ReceiptProvider::Github), _) => From::Github,
            (Some(ReceiptProvider::Nexus), _) => From::Nexus,
            (_, Some(crate::manifest::UpdatesSpec::Github { .. })) => From::Github,
            (_, Some(crate::manifest::UpdatesSpec::Nexus { .. })) => From::Nexus,
            _ => From::File,
        }
    }

    /// What the Library holds of exactly this version.
    pub fn held(&self, kind: ModKind, id: &str) -> Option<LibraryRef> {
        self.ledger.entries.iter().find(|c| c.project == self.project && c.is(&self.record.id) && c.library_ref.kind == kind
            && c.library_ref.id.eq_ignore_ascii_case(id) && in_library(self.dirs, &c.library_ref)).map(|c| c.library_ref.clone())
    }
}

pub(super) fn key(kind: ModKind, id: &str) -> String {
    format!("{}/{id}", kind.as_str())
}

/// What the window says about `profile`, and the plan its button carries out. Reads only.
pub fn view(ctx: &Ctx, site: &Site, found: &Found, profile: &str) -> Result<(View, Plan)> {
    let dirs = ctx.dirs;
    let record = &found.record;
    let project = found.project.id.as_str();
    let profile = crate::profile::get(dirs, profile)?;
    let games = games(ctx, &profile.id)?;
    let pins = Pins::of(dirs, &profile.id)?;
    let ledger = site.ledger();
    let receipts = site.receipts()?;
    let mods = mods_of(record);
    let Some((main_kind, main_id)) = mods.first().cloned() else {
        return Err(Error::new(ErrorCode::Unsupported, "This is a kind of mod this Kiln doesn't know. Update Kiln first."));
    };

    let present: Vec<Have> = mods.iter().filter_map(|(k, id)| have(&profile, *k, id)).collect();
    // copies of this project's earlier versions that the new one no longer holds
    let mut dropped: Vec<Have> = Vec::new();
    for kind in ModKind::ALL {
        dropped.extend(profile.mods.list(kind).iter().filter_map(|m| have(&profile, kind, &m.id))
            .filter(|h| !lists(&mods, h.kind, &h.r.id) && ledger.of(&h.r).is_some_and(|c| c.project == project)));
    }
    let copies = Copies { dirs, ledger: &ledger, receipts: &receipts, project, record };

    let main = present.iter().find(|h| h.kind == main_kind && h.r.id.eq_ignore_ascii_case(&main_id));
    let pack = present.iter().filter(|h| !copies.is_this(&h.r)).find_map(|h| pins.by(h.kind, &h.r.id));
    let mut row = if let Some(first) = main.or_else(|| present.first()) {
        if present.iter().all(|h| copies.is_this(&h.r)) && dropped.is_empty() {
            Row::Same { key: key(first.kind, &first.r.id) }
        } else if let Some(pack) = pack {
            let keys = present.iter().filter(|h| pins.by(h.kind, &h.r.id).is_some()).map(|h| key(h.kind, &h.r.id)).collect();
            Row::Pack { pack: shown(pack), keys }
        } else if let Some(other) = present.iter().find(|h| !copies.of_this_project(&h.r)) {
            Row::Elsewhere { have: other.r.version.clone(), from: copies.came_from(&other.r) }
        } else {
            let have = ledger.of(&first.r).map_or_else(|| first.r.version.clone(), |c| c.version.clone());
            if newer(&have, &record.version) { Row::Newer { have } } else { Row::Older { have } }
        }
    } else if let Some(old) = dropped.first() {
        Row::Older { have: ledger.of(&old.r).map_or_else(|| old.r.version.clone(), |c| c.version.clone()) }
    } else if mods.iter().all(|(k, id)| copies.held(*k, id).is_some()) {
        Row::InLibrary
    } else {
        Row::New
    };

    if !matches!(row, Row::Same { .. } | Row::Pack { .. })
        && let Some(no) = kiln_stops(&games, found, &mods)
    {
        row = no;
    }
    let settled = matches!(row, Row::Same { .. } | Row::Pack { .. } | Row::NeedsKiln { .. } | Row::NoKiln);

    let mut group = Group { id: key(main_kind, &main_id), mods: Vec::new(), brings: Vec::new(), leaves: Vec::new() };
    let mut also = Vec::new();
    let mut stopped = None;
    let mut new_owner = false;
    if !settled {
        // the parts that came with the copies the profile has: one of them that is not there was taken out on purpose
        let before: Vec<(ModKind, String)> = present.iter().chain(&dropped)
            .filter_map(|h| ledger.of(&h.r).filter(|c| c.project == project))
            .flat_map(|c| c.mods.iter().cloned())
            .collect();
        let notes = found.shown.as_ref().and_then(|v| change_notes(&v.changelog));
        let paths: Vec<_> = games.iter().map(|g| g.game.path.clone()).collect();
        for (kind, id) in &mods {
            let Some(of) = of_record(record, *kind, id) else { continue };
            let name = found.name(*kind, id);
            let library = (row == Row::InLibrary).then(|| copies.held(*kind, id)).flatten();
            match present.iter().find(|h| h.kind == *kind && h.r.id.eq_ignore_ascii_case(id)) {
                Some(h) if copies.is_this(&h.r) => {}
                Some(h) => {
                    let same_source = ledger.of(&h.r).map(|c| c.project == project)
                        .or_else(|| site.same_source(&h.r, project))
                        .or_else(|| site.elsewhere(&h.r, project).then_some(false));
                    let owner_changed = ledger.owner_of(&h.r, project).zip(found.owner.as_deref()).map(|(had, now)| had != now);
                    new_owner |= owner_changed == Some(true);
                    group.mods.push(PlanMod {
                        kind: *kind,
                        id: h.r.id.clone(),
                        name,
                        from: h.r.clone(),
                        version: of.version.clone(),
                        source: found.source(of.version.clone(), same_source, owner_changed),
                        fit: fit(&games, found, *kind, &of.api, of.side),
                        side: Some(of.side),
                        shared_with_server: shared_with_server(dirs, &h.r),
                        published: Some(crate::util::rfc3339(record.published / 1000)),
                        notes: notes.clone(),
                        size: Some(record.primary().size),
                        data_too_big: crate::updates::before::data_too_big(dirs, &profile, &paths, &h.r.id),
                        confirmed: false,
                        page_url: Some(found.project.page()),
                    });
                }
                None if lists(&before, *kind, id) => {}
                None => {
                    let (version, source) = match library {
                        Some(r) => (r.version.clone(), Source::Library { hash: r.hash }),
                        None => (of.version.clone(), found.source(of.version.clone(), None, None)),
                    };
                    group.brings.push(Addition { kind: *kind, id: id.clone(), name, version, source, needed_by: None });
                }
            }
        }
        for h in &dropped {
            group.leaves.push(LeavingMod { kind: h.kind, id: h.r.id.clone(), name: name_of(dirs, &h.r), from: h.r.clone(), enabled: h.enabled });
        }
        let planned: Vec<(ModKind, String)> = mods.iter().cloned().chain(dropped.iter().map(|h| (h.kind, h.r.id.clone()))).collect();
        match site.needed(&profile, record, &shown(&found.project.title), &planned) {
            Ok(needed) => {
                also = needed.iter().map(|a| Also { name: a.name.clone(), version: a.version.clone(), needed_by: a.needed_by.clone().unwrap_or_default() })
                    .collect();
                group.brings.extend(needed);
            }
            Err((_, message, page_url)) => stopped = Some(Stopped { message, page_url }),
        }
    }

    let downloads = |s: &Source| if let Source::Catalog { version_id, size, .. } = s { Some((version_id.clone(), *size)) } else { None };
    let mut files: Vec<(String, u64)> = group.mods.iter().filter_map(|m| downloads(&m.source))
        .chain(group.brings.iter().filter_map(|a| downloads(&a.source))).collect();
    files.sort();
    files.dedup();
    let download_bytes = files.iter().map(|(_, size)| size).sum();

    let running = crate::modpack::pack::running_game(dirs, &profile.id, &mut |g| (ctx.running)(g))?;
    let parts = match &record.parts {
        Some(parts) => parts.iter().filter_map(|p| Some((super::mod_kind(&p.kind)?, p))).map(|(kind, p)| FilePart {
            name: found.name(kind, &p.mod_id),
            version: shown(if p.version.is_empty() { &record.version } else { &p.version }),
            side: p.side.clone(),
        }).collect(),
        None => Vec::new(),
    };
    let keeps_none = crate::kept::keep_count(dirs) == 0;
    let view = View {
        row,
        also,
        parts,
        leaves: group.leaves.iter().map(|l| l.name.clone()).collect(),
        stopped,
        new_owner,
        withdrawn: record.withdrawn,
        download_bytes,
        running: running.is_some(),
        server_bound: profile.server.is_some(),
        keeps_none,
    };
    let empty = group.mods.is_empty() && group.brings.is_empty() && group.leaves.is_empty();
    let plan = Plan {
        groups: if settled || empty || view.stopped.is_some() { Vec::new() } else { vec![group] },
        blocked: Vec::new(),
        running: running.map(|g| g.id),
        server_bound: view.server_bound,
        keeps_none,
        download_bytes,
        profile: profile.id,
    };
    Ok((view, plan))
}

fn fit(games: &[Runtime], found: &Found, kind: ModKind, api: &Option<String>, side: Side) -> Compatibility {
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
/// waits for a Kiln update.
fn kiln_stops(games: &[Runtime], found: &Found, mods: &[(ModKind, String)]) -> Option<Row> {
    if games.iter().all(|g| g.kiln.is_none()) {
        return Some(Row::NoKiln);
    }
    for (kind, id) in mods {
        let Some(of) = of_record(&found.record, *kind, id) else { continue };
        let Some(api) = of.api.clone().or_else(|| found.record.api.clone()) else { continue };
        let declared = Declared { side: of.side, api_version: api.clone() };
        for (version, has) in games.iter().filter_map(|g| g.kiln.as_ref()) {
            if github_select::compatibility_for_kind(Some(&declared), has, None, *kind) == Compatibility::Incompatible {
                return Some(Row::NeedsKiln { api, has: version.clone() });
            }
        }
    }
    None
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

/// Carries out the plan of a [`view`]. `yes`: the button the player pressed answers what the window asked.
pub fn install(ctx: &Ctx, plan: &Plan, yes: bool, progress: &mut dyn Progress) -> Result<Vec<Outcome>> {
    let plan = if yes { confirmed(plan) } else { plan.clone() };
    apply::update(ctx, &plan, None, progress)
}
