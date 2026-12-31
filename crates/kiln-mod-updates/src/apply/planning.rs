//! What an update would do: each new version found at its source and judged against the games of the profile, and
//! the mods that need each other put together. Nothing is written.

use super::env::{self, newer, version_of, Runtime};
use super::{for_an_older_kiln, Blocked, Ctx, Group, Offer, Offers, Plan, PlanMod, Source, Wanted, Why};
use crate::library::LibraryRef;
use crate::manifest::{ModKind, Side, UpdatesSpec};
use crate::modpack::pack::Pins;
use crate::net::{Client, Request};
use crate::nexus::catalog::Catalog;
use crate::profile::{Profile, ProfileMod};
use crate::task::Progress;
use crate::updates::choice::{self, Choice, Choices};
use crate::updates::github_select::{self, Declared, Release};
use crate::updates::status::{Compatibility, ModUpdateStatus, UnknownReason, UpdateState};
use crate::updates::{before, cache, github, history, receipt, Provider, STALE_AFTER_SECS};
use crate::{Error, ErrorCode, Result};

const MAX_RELEASE_BYTES: u64 = 2 * 1024 * 1024;

/// What is read once for the whole plan.
struct Read {
    history: Vec<history::Entry>,
    receipts: receipt::ReceiptFile,
    choices: Choices,
    cache: cache::CacheFile,
    now: i64,
    /// Whether the Nexus Mods account may download (asked once).
    premium: Option<std::result::Result<bool, String>>,
    /// What a modpack brings to the profile, or why that cannot be read.
    pins: std::result::Result<Pins, String>,
}

pub(super) fn canceled(progress: &mut dyn Progress) -> Result<()> {
    if progress.canceled() {
        return Err(Error::new(ErrorCode::Canceled, "The update was canceled."));
    }
    Ok(())
}

/// Whether two spellings name the same version.
fn same_version(a: &str, b: &str) -> bool {
    match (version_of(a), version_of(b)) {
        (Some(x), Some(y)) => x.compare(&y) == std::cmp::Ordering::Equal,
        _ => a == b,
    }
}

/// The check's answer with a name that can be shown.
fn named(s: &ModUpdateStatus) -> ModUpdateStatus {
    let name = Some(env::shown(&s.name)).filter(|n| !n.is_empty()).unwrap_or_else(|| s.library_ref.id.clone());
    ModUpdateStatus { name, ..s.clone() }
}

impl Read {
    fn new(ctx: &Ctx, profile: &Profile) -> Result<Read> {
        Ok(Read {
            history: history::list(ctx.dirs)?,
            receipts: receipt::load(ctx.dirs)?,
            choices: choice::load(ctx.dirs).choices,
            cache: cache::load(ctx.dirs),
            now: crate::util::now_unix(),
            premium: None,
            pins: Pins::of(ctx.dirs, &profile.id).map_err(|e| e.message),
        })
    }
}

pub(super) fn plan(ctx: &Ctx, profile: &str, wanted: &[Wanted], progress: &mut dyn Progress) -> Result<Plan> {
    let profile = crate::profile::get(ctx.dirs, profile)?;
    let games = env::games(ctx, &profile.id)?;
    plan_of(ctx, &profile, &games, wanted, progress)
}

/// [`plan`] for mods that are no saved profile: a server's ([`super::server`]), over the runtime given.
pub(super) fn plan_of(ctx: &Ctx, profile: &Profile, games: &[Runtime], wanted: &[Wanted], progress: &mut dyn Progress) -> Result<Plan> {
    let mut read = Read::new(ctx, profile)?;
    // the other mods of a download go with the ones asked for
    #[cfg(feature = "catalog")]
    let with_siblings: Vec<Wanted>;
    #[cfg(feature = "catalog")]
    let wanted = match ctx.site {
        Some(site) => {
            with_siblings = site.with_siblings(ctx, profile, wanted);
            &with_siblings[..]
        }
        None => wanted,
    };
    let mut found: Vec<(PlanMod, Vec<String>)> = Vec::new();
    let mut blocked: Vec<Blocked> = Vec::new();
    for (i, w) in wanted.iter().enumerate() {
        canceled(progress)?;
        let status = named(&w.status);
        progress.report(Some(i as f32 / wanted.len() as f32), &format!("looking up {}", status.name));
        let r = &status.library_ref;
        if found.iter().any(|(m, _)| m.kind == r.kind && m.id == r.id) || blocked.iter().any(|b| b.kind == r.kind && b.id == r.id) {
            continue;
        }
        match one(ctx, profile, games, &mut read, &status)? {
            Ok((mut m, needs)) => {
                m.confirmed = w.confirmed;
                // whose the mod is now is only known here: that yes is given to the plan, which names it
                #[cfg(feature = "catalog")]
                if m.source.needs_yes().is_some() {
                    m.confirmed = false;
                }
                found.push((m, needs));
            }
            Err(b) => blocked.push(b),
        }
    }
    let groups = grouped(found);
    #[allow(unused_mut)] // without the site's client nothing adds to it
    let mut plan = Plan {
        running: env::running(ctx, &profile.id)?.map(|g| g.id),
        server_bound: profile.server.is_some(),
        keeps_none: crate::kept::keep_count(ctx.dirs) == 0,
        profile: profile.id.clone(),
        groups,
        blocked,
        download_bytes: 0,
    };
    #[cfg(feature = "catalog")]
    if let Some(site) = ctx.site {
        site.complete(ctx, profile, games, &mut plan);
    }
    plan.download_bytes = download_bytes(&read, &plan.groups);
    Ok(plan)
}

/// What has to be downloaded, as far as known: a file that several mods come in is counted once.
fn download_bytes(read: &Read, groups: &[Group]) -> u64 {
    let held = |kind, id: &str, source: &Source| super::download::held(&read.receipts, kind, id, source).is_some();
    let of_mods = groups.iter().flat_map(|g| &g.mods).map(|m| (&m.source, held(m.kind, &m.id, &m.source), m.size));
    let brought = groups.iter().flat_map(|g| &g.brings).map(|a| (&a.source, held(a.kind, &a.id, &a.source), a.source.size()));
    let mut files = std::collections::BTreeSet::new();
    of_mods.chain(brought)
        .filter(|(source, held, _)| !held && source.sha256().is_none_or(|sha| files.insert(sha.to_string())))
        .filter_map(|(_, _, size)| size)
        .sum()
}

/// Mods whose installed versions depend on each other make one group, so a mod and the libraries it needs go together.
fn grouped(found: Vec<(PlanMod, Vec<String>)>) -> Vec<Group> {
    let mut of: Vec<usize> = (0..found.len()).collect();
    for i in 0..found.len() {
        for j in 0..found.len() {
            if i != j && found[i].0.kind == found[j].0.kind && found[i].1.contains(&found[j].0.id) {
                let (from, to) = (of[i].max(of[j]), of[i].min(of[j]));
                of.iter_mut().filter(|g| **g == from).for_each(|g| *g = to);
            }
        }
    }
    let mut groups: Vec<(usize, Group)> = Vec::new();
    for (i, (m, _)) in found.into_iter().enumerate() {
        match groups.iter_mut().find(|(g, _)| *g == of[i]) {
            Some((_, group)) => group.mods.push(m),
            None => groups.push((of[i], Group { id: format!("{}/{}", m.kind.as_str(), m.id), mods: vec![m], brings: Vec::new(), leaves: Vec::new() })),
        }
    }
    groups.into_iter().map(|(_, g)| g).collect()
}

struct Refusal {
    why: Why,
    message: String,
}

fn refusal(why: Why, message: impl Into<String>) -> Refusal {
    Refusal { why, message: message.into() }
}

/// What the source says about the new version.
struct FromSource {
    source: Source,
    published: Option<String>,
    notes: Option<String>,
    size: Option<u64>,
    declared: Option<Declared>,
}

/// What is known about a new version without asking its source.
struct Known {
    version: String,
    /// The Library already has it (another profile was updated).
    in_library: bool,
    have: ProfileMod,
}

fn blocked(s: &ModUpdateStatus, why: Why, message: String, api: Option<String>) -> Blocked {
    Blocked {
        kind: s.library_ref.kind,
        id: s.library_ref.id.clone(),
        name: s.name.clone(),
        version: s.candidate_version.clone(),
        why,
        message,
        api,
        needs_kiln: None,
        page_url: s.page_url.clone(),
    }
}

/// What the site that publishes mods offers for the profile's own copy: its version ids say what is newer, not the mods'
/// own version texts. None: the status is another source's. Some(None): nothing newer.
fn from_site_for(ctx: &Ctx, s: &ModUpdateStatus, have: &LibraryRef) -> Option<Option<String>> {
    #[cfg(feature = "catalog")]
    if s.source.as_ref().is_some_and(|x| x.provider == Provider::Catalog) {
        return Some(ctx.site.and_then(|site| site.newer_than(s, have)));
    }
    let _ = (ctx, s, have);
    None
}

/// The checks that need no network: the profile, the check's answer, what the player chose, and a pack.
fn known(ctx: &Ctx, profile: &Profile, read: &Read, s: &ModUpdateStatus) -> std::result::Result<Known, Blocked> {
    let r = &s.library_ref;
    let name = &s.name;
    let no = |why: Why, message: String| Err(blocked(s, why, message, None));
    let again = format!("Couldn't check {name}. Check for updates again.");

    let Some(have) = profile.mods.list(r.kind).iter().find(|m| m.id == r.id) else {
        return no(Why::Unavailable, format!("{name} is not in this profile."));
    };
    let of_site = from_site_for(ctx, s, &LibraryRef { kind: r.kind, id: have.id.clone(), version: have.version.clone(), hash: have.hash.clone() });
    // the check speaks of the Library's newest version: this profile may still have an older one. The site's own version
    // is planned as its download also when the Library holds it: what comes and goes with it is the site's to say, and
    // whether it still offers it
    let in_library = of_site.is_none() && s.state == UpdateState::Current
        && newer(&r.version, &have.version)
        && s.candidate_version.as_deref().is_none_or(|c| same_version(c, &r.version) || same_version(c, &s.installed_version));
    match s.state {
        UpdateState::Available | UpdateState::NewUpload if of_site != Some(None) || s.stale => {}
        UpdateState::Current if in_library || matches!(of_site, Some(Some(_))) => {}
        UpdateState::Available | UpdateState::NewUpload | UpdateState::Current => return no(Why::NotNewer, format!("{name} has no newer version.")),
        // the site offers nothing of the project any more: the mod's warning says so, and nothing failed to be asked
        UpdateState::Unknown if of_site.is_some() && s.reason == Some(UnknownReason::ReleaseRemoved) && !s.stale => {
            return no(Why::NotNewer, format!("{name} is not offered any more. What you have stays."));
        }
        UpdateState::Unknown if s.reason == Some(UnknownReason::SourceConflict) => {
            return no(Why::NotChecked, format!("{name} now names another place to update from. Confirm it in the mod's menu, then check for updates again."));
        }
        _ => return no(Why::NotChecked, again),
    }
    let fresh = s.checked_at.as_deref().and_then(crate::util::parse_rfc3339)
        .is_some_and(|t| read.now - t <= STALE_AFTER_SECS && t - read.now <= 300);
    if s.stale || !fresh {
        return no(Why::NotChecked, again);
    }
    let by_site = of_site.is_some();
    let version = of_site.flatten().or_else(|| if in_library { Some(r.version.clone()) } else { s.candidate_version.clone() });
    let Some(version) = version else { return no(Why::NotChecked, again) };
    // a new upload of a file may keep its version number; nothing is ever downgraded
    if !by_site && (newer(&have.version, &version) || (s.state == UpdateState::Available && same_version(&version, &have.version))) {
        return no(Why::NotNewer, format!("{name} {version} is not newer than the {} you have.", have.version));
    }
    if read.choices.of(r.kind, &r.id) == Choice::Stay {
        return no(Why::Stays, format!("{name} stays on {}, as you chose. Change that in the mod's menu to update it.", have.version));
    }
    if went_back(ctx, read, profile, s, &version) {
        return no(Why::Undone, format!("You went back from {name} {version}, so it isn't offered again. You can still pick it in the mod's menu."));
    }
    match read.pins.as_ref().map(|pins| pins.by(r.kind, &r.id)) {
        Ok(None) => {}
        Ok(Some(pack)) => {
            return no(Why::Pinned, format!("{name} comes from {pack} and updates with it. Choose \"Manage it myself\" to update it on its own."));
        }
        Err(e) => return no(Why::Unavailable, format!("Kiln can't read this profile's modpack, so {name} stays: {e}")),
    }
    if s.source.is_none() {
        return no(Why::Unavailable, format!("{name} has no place to update from."));
    }
    Ok(Known { version, in_library, have: have.clone() })
}

/// The Library's copy of the version `s` offers: its own manifest is here to read (of any other version the download says
/// it).
fn copy_here(ctx: &Ctx, s: &ModUpdateStatus, in_library: bool) -> Option<LibraryRef> {
    if in_library {
        return Some(s.library_ref.clone());
    }
    #[cfg(feature = "catalog")]
    if s.source.as_ref().is_some_and(|x| x.provider == Provider::Catalog) {
        return ctx.site?.copy_here(s);
    }
    let _ = ctx;
    None
}

/// Whether the new version loads in the profile's games, by what it declares. Err: it does not.
fn verdict(ctx: &Ctx, games: &[Runtime], s: &ModUpdateStatus, version: &str, in_library: bool, declared: Option<&Declared>)
           -> std::result::Result<(Compatibility, Option<Side>), Blocked> {
    let r = &s.library_ref;
    let name = &s.name;
    let side = env::manifest(ctx.dirs, r).map(|m| m.side);
    let judge = |installed_side: Option<Side>| env::fit(games, |_, api| match declared {
        Some(d) => github_select::compatibility_for_kind(Some(d), api, installed_side, r.kind),
        None => Compatibility::Unknown,
    });
    let fit = judge(side);
    let copy = copy_here(ctx, s, in_library);
    let needs_kiln = copy.as_ref().and_then(|copy| env::needs_kiln(ctx.dirs, copy, games));
    let older = declared.and_then(|d| env::older_api(d, r.kind, games))
        .or_else(|| copy.as_ref().and_then(|copy| env::older_kiln(&env::manifest(ctx.dirs, copy)?, copy.kind, games)));
    #[cfg(feature = "catalog")]
    let (needs_kiln, older) = {
        let site = ctx.site.filter(|_| !in_library && s.source.as_ref().is_some_and(|x| x.provider == Provider::Catalog));
        let ranges = site.map(|site| site.kiln_ranges(s)).unwrap_or_default();
        let one = |says: fn(&str, &[Runtime]) -> bool| ranges.iter().find(|range| says(range, games));
        (needs_kiln.or_else(|| one(env::asks_newer_kiln).cloned()), older.or_else(|| one(env::asks_older_kiln).map(|range| format!("Kiln {range}"))))
    };
    if let Some(asks) = older {
        return Err(blocked(s, Why::Unavailable, for_an_older_kiln(name, version, &asks, false), None));
    }
    if fit == Compatibility::Incompatible {
        if judge(None) == Compatibility::Incompatible {
            let api = declared.map(|d| d.api_version.clone());
            let needs = declared.map(|d| format!(" ({})", env::asked(d, r.kind))).unwrap_or_default();
            let message = format!("{name} {version} needs a newer Kiln{needs}. Update Kiln first.");
            return Err(Blocked { needs_kiln, ..blocked(s, Why::NeedsNewerKiln, message, api) });
        }
        return Err(blocked(s, Why::Unavailable, format!("{name} {version} no longer loads where the one you have does."), None));
    }
    if let Some(range) = &needs_kiln {
        let message = format!("{name} {version} needs a newer Kiln (Kiln {range}). Update Kiln first.");
        return Err(Blocked { needs_kiln, ..blocked(s, Why::NeedsNewerKiln, message, None) });
    }
    Ok((fit, side))
}

fn one(ctx: &Ctx, profile: &Profile, games: &[Runtime], read: &mut Read, s: &ModUpdateStatus)
       -> Result<std::result::Result<(PlanMod, Vec<String>), Blocked>> {
    let r = &s.library_ref;
    let name = &s.name;
    let Known { version, in_library, have } = match known(ctx, profile, read, s) {
        Ok(k) => k,
        Err(b) => return Ok(Err(b)),
    };
    let Some(source) = &s.source else { return Ok(Err(blocked(s, Why::Unavailable, format!("{name} has no place to update from."), None))) };
    let got = match source.provider {
        _ if in_library => from_library(ctx, r),
        Provider::Github => from_github(ctx, read, s, &version),
        Provider::Nexus => from_nexus(ctx, read, s),
        Provider::Crucible => from_crucible(ctx, s),
        #[cfg(not(feature = "catalog"))]
        Provider::Catalog => return Ok(Err(blocked(s, Why::Unavailable, format!("{name} has no place to update from."), None))),
        #[cfg(feature = "catalog")]
        Provider::Catalog => from_site(ctx, s, &LibraryRef { kind: r.kind, id: have.id.clone(), version: have.version.clone(), hash: have.hash.clone() }),
    };
    let got = match got {
        Ok(x) => x,
        Err(e) => return Ok(Err(blocked(s, e.why, e.message, None))),
    };
    let needs = env::needs(ctx.dirs, r).into_iter().map(|(id, _)| id).collect();
    Ok(planned(ctx, profile, games, s, Known { version, in_library, have }, got).map(|m| (m, needs)))
}

/// The mod as the plan has it, once its source said what the new version is.
fn planned(ctx: &Ctx, profile: &Profile, games: &[Runtime], s: &ModUpdateStatus, known: Known, got: FromSource) -> std::result::Result<PlanMod, Blocked> {
    let r = &s.library_ref;
    let Known { version, in_library, have } = known;
    // the mod's own version in the site's download, which may hold several
    #[cfg(feature = "catalog")]
    let version = match &got.source {
        Source::Catalog { version, .. } => version.clone(),
        _ => version,
    };
    let (fit, side) = verdict(ctx, games, s, &version, in_library, got.declared.as_ref())?;
    // not marked for the build of the game here: it may work, and nobody says so
    #[cfg(feature = "catalog")]
    let fit = match ctx.site.filter(|_| s.source.as_ref().is_some_and(|x| x.provider == Provider::Catalog)) {
        Some(site) if fit == Compatibility::Compatible
            && !site.marked_for(s, &games.iter().filter_map(|g| g.game.build_id.as_deref()).collect::<Vec<_>>()) => Compatibility::Unknown,
        _ => fit,
    };
    Ok(PlanMod {
        kind: r.kind,
        id: have.id.clone(),
        name: s.name.clone(),
        from: LibraryRef { kind: r.kind, id: have.id.clone(), version: have.version.clone(), hash: have.hash.clone() },
        version,
        source: got.source,
        fit,
        side,
        shared_with_server: env::shared_with_server(ctx.dirs, r),
        published: got.published,
        notes: got.notes,
        size: got.size,
        data_too_big: before::data_too_big(ctx.dirs, profile, &games.iter().map(|g| g.game.path.clone()).collect::<Vec<_>>(), &have.id),
        confirmed: false,
        page_url: s.page_url.clone(),
        needed_by: None,
    })
}

/// The update of a mod that another one needs newer than the profile has it: planned as its own update is, without what
/// an earlier answer keeps back. `s` is no check's answer: it names the version, of the site's, or of the Library
/// (`in_library`).
#[cfg(feature = "catalog")]
pub(crate) fn needed_newer(ctx: &Ctx, profile: &Profile, games: &[Runtime], s: &ModUpdateStatus, have: &ProfileMod, in_library: bool)
                           -> std::result::Result<PlanMod, Blocked> {
    let r = &s.library_ref;
    let got = if in_library {
        from_library(ctx, r)
    } else {
        from_site(ctx, s, &LibraryRef { kind: r.kind, id: have.id.clone(), version: have.version.clone(), hash: have.hash.clone() })
    };
    let got = got.map_err(|e| blocked(s, e.why, e.message, None))?;
    let version = s.candidate_version.clone().unwrap_or_else(|| r.version.clone());
    planned(ctx, profile, games, s, Known { version, in_library, have: have.clone() }, got)
}

/// Whether a check's answer is worth a word in the mod's row. A mod with no source, one no check has asked about yet
/// and a fresh "same version, other bytes unknown" say nothing.
fn speaks(s: &ModUpdateStatus) -> bool {
    s.source.is_some()
        && !matches!(s.state, UpdateState::Unsupported | UpdateState::Disabled)
        && !(s.state == UpdateState::Unknown && s.reason == Some(UnknownReason::NotChecked) && s.checked_at.is_none())
        && !(s.state == UpdateState::Unknown && s.reason == Some(UnknownReason::SameVersionUnbound) && !s.stale)
}

pub(super) fn offers(ctx: &Ctx, profile: &str, statuses: &[ModUpdateStatus]) -> Result<Offers> {
    let profile = crate::profile::get(ctx.dirs, profile)?;
    let games = env::games(ctx, &profile.id)?;
    offers_of(ctx, &profile, &games, statuses)
}

/// [`offers`] for mods that are no saved profile.
pub(super) fn offers_of(ctx: &Ctx, profile: &Profile, games: &[Runtime], statuses: &[ModUpdateStatus]) -> Result<Offers> {
    let read = Read::new(ctx, profile)?;
    let mut out = Offers::default();
    for s in statuses {
        let r = &s.library_ref;
        if !speaks(s) || !profile.mods.list(r.kind).iter().any(|m| m.id == r.id) {
            continue;
        }
        let s = &named(s);
        let checked = known(ctx, profile, &read, s).and_then(|k| {
            let declared = match s.source.as_ref().map(|x| x.provider) {
                _ if k.in_library => from_library(ctx, r).map(|x| x.declared),
                Some(Provider::Github) => github_local(&read, s, &k.version).and_then(|x| match x.identity_sha256 {
                    Some(_) => Ok(x.declared),
                    None => Err(no_checksum(&s.name, &k.version)),
                }),
                Some(Provider::Nexus) => nexus_local(ctx, &s.name).map(|_| None),
                #[cfg(feature = "catalog")]
                Some(Provider::Catalog) => site_local(ctx, s),
                _ => from_crucible(ctx, s).map(|_| None),
            };
            let declared = declared.map_err(|e| blocked(s, e.why, e.message, None))?;
            verdict(ctx, games, s, &k.version, k.in_library, declared.as_ref())?;
            Ok(k)
        });
        match checked {
            Ok(k) => out.offered.push(Offer {
                kind: r.kind,
                id: r.id.clone(),
                name: s.name.clone(),
                from: LibraryRef { kind: r.kind, id: k.have.id, version: k.have.version, hash: k.have.hash },
                version: k.version,
                page_url: s.page_url.clone(),
            }),
            Err(b) => out.blocked.push(b),
        }
    }
    Ok(out)
}

/// `keys` (`<kind>/<id>`) and the mods of `statuses` that depend on one of them or are needed by one, so a plan for one
/// mod takes what belongs with it and asks no other source.
pub(super) fn together(ctx: &Ctx, statuses: &[ModUpdateStatus], keys: &[String]) -> Vec<ModUpdateStatus> {
    let key = |kind: ModKind, id: &str| format!("{}/{id}", kind.as_str());
    let needs: Vec<(String, Vec<String>)> = statuses.iter().map(|s| {
        let r = &s.library_ref;
        (key(r.kind, &r.id), env::needs(ctx.dirs, r).into_iter().map(|(id, _)| key(r.kind, &id)).collect())
    }).collect();
    let mut taken: std::collections::BTreeSet<String> = keys.iter().cloned().collect();
    loop {
        let before = taken.len();
        for (own, of) in &needs {
            if taken.contains(own) {
                taken.extend(of.iter().cloned());
            } else if of.iter().any(|k| taken.contains(k)) {
                taken.insert(own.clone());
            }
        }
        if taken.len() == before {
            break;
        }
    }
    statuses.iter().zip(&needs).filter(|(_, (own, _))| taken.contains(own)).map(|(s, _)| s.clone()).collect()
}

/// The player went back from this version in this profile. The same file counts under any spelling of its version.
fn went_back(ctx: &Ctx, read: &Read, profile: &Profile, s: &ModUpdateStatus, version: &str) -> bool {
    let r = &s.library_ref;
    #[cfg(feature = "catalog")]
    if s.source.as_ref().is_some_and(|x| x.provider == Provider::Catalog) {
        // the site's version is a whole download: it is the same one when it brought all that this update did
        return read.history.iter()
            .filter(|e| history::left_behind(std::slice::from_ref(*e), profile).any(|c| c.kind == r.kind && c.id == r.id))
            .any(|e| ctx.site.is_some_and(|site| site.brought(s, &e.changes.iter().map(|c| &c.to).chain(&e.added).collect::<Vec<_>>())));
    }
    let _ = ctx;
    let sha = s.candidate_identity.as_ref().and_then(|c| c.artifact_sha256.as_deref());
    history::left_behind(&read.history, profile).filter(|c| c.kind == r.kind && c.id == r.id).any(|c| {
        same_version(&c.to.version, version)
            || sha.is_some_and(|sha| read.receipts.receipt(&c.to).and_then(|x| x.artifact_sha256.as_deref()) == Some(sha))
    })
}

// ------------------------------------------------------------------------------------------------ sources

/// The Library's entry: what it declares is read from its own manifest.
fn from_library(ctx: &Ctx, r: &LibraryRef) -> std::result::Result<FromSource, Refusal> {
    if !env::in_library(ctx.dirs, r) {
        return Err(refusal(Why::NotChecked, "The newer version is no longer in the Library. Check for updates again."));
    }
    let declared = (r.kind == ModKind::Kiln).then(|| env::manifest(ctx.dirs, r)).flatten()
        .map(|m| Declared { side: m.side, api_version: m.api_version });
    Ok(FromSource { source: Source::Library { hash: r.hash.clone() }, published: None, notes: None, size: None, declared })
}

/// One release by its id, and GitHub's own answer.
fn release(ctx: &Ctx, repository: &str, id: &str) -> std::result::Result<(Release, serde_json::Value), Refusal> {
    let gone = || refusal(Why::NotChecked, "The release is not on GitHub as the check saw it. Check for updates again.");
    let client = Client::new(github::policy(), ctx.github, &github::user_agent());
    let request = Request::get(format!("https://{}/repos/{repository}/releases/{id}", github::API_HOST))
        .header("Accept", "application/vnd.github+json")
        .header("X-GitHub-Api-Version", github::API_VERSION)
        .max_response(MAX_RELEASE_BYTES);
    let answer = client.send(request)
        .map_err(|_| refusal(Why::NotChecked, "Couldn't reach GitHub. Check your connection and try again."))?;
    match answer.status {
        200 => {}
        403 | 429 => return Err(refusal(Why::NotChecked, "GitHub limits how often it can be asked. Try again in a while.")),
        404 => return Err(gone()),
        n => return Err(refusal(Why::NotChecked, format!("GitHub answered with an error ({n}). Try again later."))),
    }
    let value: serde_json::Value = serde_json::from_slice(&answer.body).map_err(|_| gone())?;
    let mut list = b"[".to_vec();
    list.extend_from_slice(&answer.body);
    list.push(b']');
    let release = github_select::parse_page(&list).and_then(|mut l| l.pop()).ok_or_else(gone)?;
    Ok((release, value))
}

/// Since when this file has been what the release offers: the later of the release's date and the file's own, so a file
/// swapped into an old release counts from the swap. None: one of the two is not said.
fn out_since(release: &serde_json::Value, asset_id: &str) -> Option<String> {
    let date = |v: &serde_json::Value| Some((crate::util::parse_rfc3339(v.as_str()?)?, v.as_str()?.to_string()));
    let file = release["assets"].as_array()?.iter().find(|a| a["id"].to_string() == asset_id)?;
    Some(date(&release["published_at"])?.max(date(&file["updated_at"])?).1)
}

/// What the check remembered of a release, without asking GitHub about it.
struct LocalRelease<'a> {
    repository: String,
    release_id: &'a str,
    tag: &'a str,
    asset_id: &'a str,
    asset_name: &'a str,
    identity_sha256: Option<&'a str>,
    /// What the release's kiln-release.json declared.
    declared: Option<Declared>,
}

fn no_checksum(name: &str, version: &str) -> Refusal {
    refusal(Why::NoChecksum, format!("{name} {version} comes without a checksum, so Kiln won't install it. Get it on its page."))
}

/// The check's own answer names no release file Kiln could fetch: asking again gives the same.
fn unusable(name: &str) -> Refusal {
    refusal(Why::Unavailable, format!("{name} offers its new version in a way Kiln can't use. Get it on its page."))
}

fn github_local<'a>(read: &Read, s: &'a ModUpdateStatus, version: &str) -> std::result::Result<LocalRelease<'a>, Refusal> {
    let source = s.source.as_ref().ok_or_else(|| unusable(&s.name))?;
    let repository = match &source.spec {
        Some(UpdatesSpec::Github { repository, .. }) => repository.clone(),
        _ => source.destination.clone(),
    };
    let identity = s.candidate_identity.as_ref().ok_or_else(|| unusable(&s.name))?;
    let (Some(release_id), Some(tag), Some(asset_id), Some(asset_name)) =
        (&identity.release_id, &identity.tag, &identity.asset_id, &identity.asset_name)
    else {
        return Err(refusal(Why::NoChecksum, format!("{} {version} has no download Kiln can check. Get it on its page.", s.name)));
    };
    if !crate::publish::config::is_repository(&repository) || !release_id.bytes().all(|b| b.is_ascii_digit())
        || !crate::release_binding::is_asset_name(asset_name)
    {
        return Err(unusable(&s.name));
    }
    let declared = read.cache.entries.values()
        .filter(|e| e.destination == repository.to_ascii_lowercase() && e.mod_id == s.library_ref.id)
        .find_map(|e| match &e.selection.as_ref()?.outcome {
            github_select::Outcome::Candidate(c) if &c.release_id == release_id => c.declared.clone(),
            _ => None,
        });
    Ok(LocalRelease { repository, release_id, tag, asset_id, asset_name, identity_sha256: identity.artifact_sha256.as_deref(), declared })
}

fn from_github(ctx: &Ctx, read: &Read, s: &ModUpdateStatus, version: &str) -> std::result::Result<FromSource, Refusal> {
    // GitHub was asked and says something else than the check remembers: the next check knows
    let changed = || refusal(Why::NotChecked, "The release changed since the check. Check for updates again.");
    let LocalRelease { repository, release_id, tag, asset_id, asset_name, identity_sha256, declared } = github_local(read, s, version)?;
    let (release, answer) = release(ctx, &repository, release_id)?;
    let asset = release.assets.iter().find(|a| a.id == asset_id && a.name == asset_name).ok_or_else(changed)?;
    if release.draft || release.tag != tag {
        return Err(changed());
    }
    let sha256 = match (identity_sha256, &asset.sha256) {
        (Some(a), Some(b)) if !a.eq_ignore_ascii_case(b) => return Err(changed()),
        (Some(a), _) => a.to_ascii_lowercase(),
        (None, Some(b)) => b.clone(),
        (None, None) => return Err(no_checksum(&s.name, version)),
    };
    if !crate::release_binding::is_sha256_hex(&sha256) {
        return Err(changed());
    }
    Ok(FromSource {
        size: Some(asset.size),
        published: out_since(&answer, asset_id),
        notes: answer["body"].as_str().and_then(env::change_notes),
        declared,
        source: Source::Github {
            repository,
            release_id: release_id.to_string(),
            tag: tag.to_string(),
            asset_id: asset_id.to_string(),
            asset: asset_name.to_string(),
            size: asset.size,
            sha256,
        },
    })
}

fn premium_only(name: &str) -> Refusal {
    refusal(Why::NotPremium, format!("Nexus Mods lets only Premium members download from Kiln. Get {name} on its page."))
}

/// The catalog a Nexus Mods download goes through: the build has it and somebody is signed in.
fn nexus_local<'a>(ctx: &Ctx<'a>, name: &str) -> std::result::Result<&'a Catalog, Refusal> {
    let Some(catalog) = ctx.nexus.filter(|_| crate::nexus::enabled()) else {
        return Err(refusal(Why::Unavailable, format!("This build of Kiln doesn't download from Nexus Mods. Get {name} on its page.")));
    };
    if !catalog.client().has_credentials() {
        return Err(premium_only(name));
    }
    Ok(catalog)
}

fn from_nexus(ctx: &Ctx, read: &mut Read, s: &ModUpdateStatus) -> std::result::Result<FromSource, Refusal> {
    let name = &s.name;
    let catalog = nexus_local(ctx, name)?;
    let premium = read.premium.get_or_insert_with(|| catalog.client().validate().map(|a| a.premium).map_err(|e| e.message));
    match premium {
        Ok(true) => {}
        Ok(false) => return Err(premium_only(name)),
        Err(e) => return Err(refusal(Why::NotChecked, format!("Couldn't reach Nexus Mods: {e}"))),
    }
    let changed = || refusal(Why::NotChecked, format!("Couldn't check {name}. Check for updates again."));
    let Some(UpdatesSpec::Nexus { mod_id, file_chain_id, .. }) = s.source.as_ref().and_then(|x| x.spec.as_ref()) else {
        return Err(changed());
    };
    let file_id = s.candidate_identity.as_ref().and_then(|c| c.file_version_id.clone()).ok_or_else(changed)?;
    let version = catalog.client().file_version_by_gsid(crate::nexus::catalog::GAME, &file_id)
        .map_err(|e| refusal(Why::NotChecked, format!("Couldn't reach Nexus Mods: {}", e.message)))?;
    Ok(FromSource {
        published: Some(version.uploaded_at).filter(|d| !d.is_empty()),
        notes: None,
        size: None,
        declared: None,
        source: Source::Nexus { mod_id: mod_id.to_string(), file_id, chain_id: file_chain_id.clone() },
    })
}

#[cfg(feature = "catalog")]
fn site_of<'a>(ctx: &Ctx<'a>, name: &str) -> std::result::Result<&'a dyn super::SiteSteps, Refusal> {
    ctx.site.ok_or_else(|| refusal(Why::Unavailable, format!("This build of Kiln can't download {name} from its site.")))
}

#[cfg(feature = "catalog")]
fn site_local(ctx: &Ctx, s: &ModUpdateStatus) -> std::result::Result<Option<Declared>, Refusal> {
    site_of(ctx, &s.name)?.local(s).map_err(|(why, message)| refusal(why, message))
}

/// `from`: the copy the profile has.
#[cfg(feature = "catalog")]
fn from_site(ctx: &Ctx, s: &ModUpdateStatus, from: &LibraryRef) -> std::result::Result<FromSource, Refusal> {
    let got = site_of(ctx, &s.name)?.release(s, from).map_err(|(why, message)| refusal(why, message))?;
    Ok(FromSource { source: got.source, published: got.published, notes: got.notes, size: got.size, declared: got.declared })
}

fn from_crucible(ctx: &Ctx, s: &ModUpdateStatus) -> std::result::Result<FromSource, Refusal> {
    let name = &s.name;
    if !ctx.crucible.is_some_and(|c| c.endpoints().enabled()) {
        return Err(refusal(Why::Unavailable, format!("This build of Kiln can't download {name} from its pack.")));
    }
    let changed = || refusal(Why::NotChecked, format!("Couldn't check {name}. Check for updates again."));
    let pack = s.source.as_ref().and_then(|x| x.crucible.as_ref()).ok_or_else(changed)?;
    let sha256 = s.candidate_identity.as_ref().and_then(|c| c.artifact_sha256.clone())
        .filter(|h| crate::release_binding::is_sha256_hex(h))
        .ok_or_else(|| refusal(Why::NoChecksum, format!("{name} comes without a checksum, so Kiln won't install it.")))?;
    Ok(FromSource {
        published: None,
        notes: None,
        size: Some(pack.size),
        declared: None,
        source: Source::Crucible {
            pack_id: pack.pack_id.clone(),
            pack_name: env::shown(&pack.pack_name),
            version_id: pack.version_id.clone(),
            sha256,
            size: pack.size,
        },
    })
}
