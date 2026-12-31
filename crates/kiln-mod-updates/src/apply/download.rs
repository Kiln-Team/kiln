//! Downloading the new versions, checking them and putting them into the Library. No profile and no game changes.

use super::env::{self, authors, in_library, manifest, name_of, needs, newer, version_of, Runtime};
use super::planning::canceled;
use super::{for_an_older_kiln, needs_newer_kiln, Ctx, Failed, Fetched, Group, LeavingMod, Plan, PlanMod, Ready, ReadyMod, SiteVersion, Source};
use crate::fetch::{Meter, PinnedFile, Stop};
use crate::library::LibraryRef;
use crate::manifest::ModKind;
use crate::net::Client;
use crate::paths::DataDirs;
use crate::profile::{Profile, ProfileMod};
use crate::semver::VersionRange;
use crate::task::Progress;
use crate::updates::choice::{self, Choice};
use crate::updates::{github, history, receipt};
use crate::util::LockedFile;
use crate::{Error, ErrorCode, Result};
use std::path::{Path, PathBuf};

/// A download that was never imported is dropped after this long (a part is what "Try again" continues).
const KEEP_DOWNLOADS: std::time::Duration = std::time::Duration::from_secs(7 * 24 * 3600);

fn download_dir(dirs: &DataDirs) -> PathBuf {
    crate::updates::root_of(dirs).join("download")
}

/// A group whose own downloads are in the Library.
pub(super) struct Got {
    pub(super) group: String,
    pub(super) mods: Vec<ReadyMod>,
    /// What the archives held besides: they can satisfy a dependency.
    pub(super) extras: Vec<LibraryRef>,
    pub(super) notes: Vec<String>,
    pub(super) leaving: Vec<LeavingMod>,
    pub(super) from_site: Vec<SiteVersion>,
}

/// An error that asks the player about a mod says which one: the yes is for that mod alone.
fn about(m: &PlanMod, mut e: Error) -> Error {
    if let Some(detail) = e.detail.as_mut().and_then(serde_json::Value::as_object_mut)
        && detail.contains_key("reason")
    {
        detail.insert("mod".into(), choice::key(m.kind, &m.id).into());
        detail.insert("name".into(), m.name.clone().into());
        // names somebody else chose, for a sentence
        for key in ["installed", "candidate"] {
            for author in detail.get_mut(key).and_then(serde_json::Value::as_array_mut).into_iter().flatten() {
                if let Some(name) = author.as_str().map(env::shown) {
                    *author = name.into();
                }
            }
        }
    }
    e
}

pub(super) fn fetch(ctx: &Ctx, plan: &Plan, groups: Option<&[String]>, progress: &mut dyn Progress) -> Result<Fetched> {
    let profile = crate::profile::get(ctx.dirs, &plan.profile)?;
    let _alone = alone(ctx.dirs, progress)?;
    drop_old(ctx.dirs);
    let chosen: Vec<&Group> = plan.groups.iter().filter(|g| groups.is_none_or(|ids| ids.contains(&g.id))).collect();
    let total_items: u32 = chosen.iter().map(|g| planned_items(&profile, g)).sum();
    let mut item_index = 0u32;
    let mut out = Fetched::default();
    let mut got: Vec<Got> = Vec::new();
    for group in chosen {
        canceled(progress)?;
        match download_group(ctx, &profile, group, &mut item_index, total_items, progress) {
            Ok(g) => got.push(g),
            Err(e) if e.code == ErrorCode::Canceled => return Err(e),
            Err(error) => out.failed.push(group.failed(error)),
        }
    }
    let games = env::games(ctx, &profile.id)?;
    for group in merged(ctx.dirs, got)? {
        canceled(progress)?;
        // as downloaded: what it would have brought along is not a mod that failed
        let own = Ready { profile: String::new(), created: String::new(), group: group.group.clone(), mods: group.mods.clone(), notes: Vec::new(),
            leaving: group.leaving.clone(), from_site: Vec::new() };
        match finish(ctx, &profile, &games, group) {
            Ok(ready) => out.ready.push(ready),
            Err((error, api)) => out.failed.push(Failed::of(&own, error, api)),
        }
    }
    Ok(out)
}

/// Two downloads of one file would write into the same part: a pass that updates by itself, the player's Update and a
/// second launcher go one after the other, and the later one finds what the first brought.
pub(crate) fn alone(dirs: &DataDirs, progress: &mut dyn Progress) -> Result<LockedFile> {
    let path = crate::updates::root_of(dirs).join("download.lock");
    std::fs::create_dir_all(crate::updates::root_of(dirs))?;
    let file = std::fs::File::create(&path).map_err(crate::util::io_at(&path, "opening"))?;
    loop {
        match file.try_lock() {
            Ok(()) => return Ok(LockedFile(file)),
            Err(std::fs::TryLockError::Error(e)) => return Err(crate::util::io_at(&path, "locking")(e)),
            Err(std::fs::TryLockError::WouldBlock) => {
                canceled(progress)?;
                progress.stage("waiting");
                progress.report(None, "waiting for another download");
                std::thread::sleep(std::time::Duration::from_millis(200));
            }
        }
    }
}

/// Downloads older than [`KEEP_DOWNLOADS`].
pub(crate) fn drop_old(dirs: &DataDirs) {
    for e in std::fs::read_dir(download_dir(dirs)).into_iter().flatten().flatten() {
        let old = e.metadata().and_then(|m| m.modified()).ok().and_then(|t| t.elapsed().ok()).is_some_and(|age| age > KEEP_DOWNLOADS);
        if old {
            let _ = std::fs::remove_dir_all(e.path());
        }
    }
}

// ------------------------------------------------------------------------------------------------ one group

pub(super) fn planned_items(profile: &Profile, group: &Group) -> u32 {
    #[cfg(feature = "catalog")]
    let brings = group.brings.iter().filter(|a| !profile.mods.list(a.kind).iter().any(|x| x.id.eq_ignore_ascii_case(&a.id))).count();
    #[cfg(not(feature = "catalog"))]
    let brings = 0usize;
    (group.mods.len() + brings) as u32
}

pub(super) fn download_group(ctx: &Ctx, profile: &Profile, group: &Group, item_index: &mut u32, total_items: u32, progress: &mut dyn Progress) -> Result<Got> {
    let mut got = Got { group: group.id.clone(), mods: Vec::new(), extras: Vec::new(), notes: Vec::new(), leaving: Vec::new(), from_site: Vec::new() };
    for m in &group.mods {
        canceled(progress)?;
        *item_index += 1;
        if total_items > 1 {
            progress.item(*item_index, total_items, &m.name);
        }
        let have = profile.mods.list(m.kind).iter().find(|x| x.id == m.id)
            .ok_or_else(|| Error::new(ErrorCode::Conflict, format!("{} is not in this profile any more.", m.name)))?;
        if have.version != m.from.version || have.hash != m.from.hash {
            return Err(Error::new(ErrorCode::Conflict, format!("{} changed while the update was being looked up. Check for updates again.", m.name)));
        }
        let refs = one(ctx, m, progress).map_err(|e| about(m, e))?;
        let new = expected(ctx.dirs, m, &refs).map_err(|e| about(m, e))?;
        // (one that another mod needs is of no use switched off)
        let switch_on = m.needed_by.is_some() && !have.enabled;
        if let Some(by) = &m.needed_by {
            let on = if switch_on { " and switched on" } else { "" };
            got.notes.push(format!("{} is updated to {} too{on}: {by} needs it.", m.name, new.version));
        }
        got.mods.push(ReadyMod { kind: m.kind, id: m.id.clone(), name: m.name.clone(), from: Some(m.from.clone()), to: new.clone(), switch_on });
        got.extras.extend(refs.into_iter().filter(|r| *r != new));
        note_site(&mut got.from_site, &m.source);
    }
    #[cfg(feature = "catalog")]
    for a in &group.brings {
        canceled(progress)?;
        if profile.mods.list(a.kind).iter().any(|x| x.id.eq_ignore_ascii_case(&a.id)) {
            continue;
        }
        *item_index += 1;
        if total_items > 1 {
            progress.item(*item_index, total_items, &a.name);
        }
        let refs = match &a.source {
            Source::Library { hash } => {
                let r = LibraryRef { kind: a.kind, id: a.id.clone(), version: a.version.clone(), hash: hash.clone() };
                if !in_library(ctx.dirs, &r) {
                    return Err(Error::new(ErrorCode::NotFound, format!("{} is no longer in the Library. Check for updates again.", a.name)));
                }
                vec![r]
            }
            source => site_fetch(ctx, &a.name, source, progress)?,
        };
        let new = refs.iter().find(|r| r.kind == a.kind && r.id.eq_ignore_ascii_case(&a.id)).cloned().ok_or_else(|| {
            Error::new(ErrorCode::Refused, format!("The download for {} doesn't contain that mod, so Kiln didn't install it.", a.name))
        })?;
        match &a.needed_by {
            Some(by) => got.notes.push(format!("{} is added: {by} needs it.", a.name)),
            None if a.chosen => got.notes.push(format!("{} is added: you picked its optional file.", a.name)),
            // (an install is all of the download: nothing of it is new)
            None if !group.mods.is_empty() => got.notes.push(format!("{} is added: it is part of the download now.", a.name)),
            None => {}
        }
        got.mods.push(ReadyMod { kind: a.kind, id: new.id.clone(), name: a.name.clone(), from: None, to: new.clone(), switch_on: false });
        got.extras.extend(refs.into_iter().filter(|r| *r != new));
        note_site(&mut got.from_site, &a.source);
    }
    for gone in &group.leaves {
        if profile.mods.list(gone.kind).iter().any(|x| x.id == gone.id && x.version == gone.from.version && x.hash == gone.from.hash) {
            let from = if super::server::server_of(&profile.id).is_some() { "off the server" } else { "out of the profile" };
            let why = if gone.chosen { "you took its optional file off" } else { "it is no longer part of the download" };
            got.notes.push(format!("{} is taken {from}: {why}. It stays in the Library.", gone.name));
            got.leaving.push(gone.clone());
        }
    }
    Ok(got)
}

/// Remembers a version of the site that the group installs.
fn note_site(versions: &mut Vec<SiteVersion>, source: &Source) {
    #[cfg(feature = "catalog")]
    if let Source::Catalog { project, version_id, owner, named, .. } = source
        && !versions.iter().any(|v| &v.version_id == version_id)
    {
        versions.push(SiteVersion { project: project.clone(), version_id: version_id.clone(), owner: owner.clone(), named: *named, stay: false });
    }
    #[cfg(not(feature = "catalog"))]
    let _ = (versions, source);
}

#[cfg(feature = "catalog")]
fn site_fetch(ctx: &Ctx, name: &str, source: &Source, progress: &mut dyn Progress) -> Result<Vec<LibraryRef>> {
    let site = ctx.site.ok_or_else(|| Error::new(ErrorCode::Unsupported, format!("This build of Kiln can't download {name} from its site.")))?;
    site.fetch(ctx, name, source, progress)
}

/// The entry for this mod among what was imported, and that it is one to switch to.
fn expected(dirs: &DataDirs, m: &PlanMod, refs: &[LibraryRef]) -> Result<LibraryRef> {
    let new = refs.iter().find(|r| r.kind == m.kind && r.id == m.id).cloned().ok_or_else(|| {
        Error::new(ErrorCode::Refused, format!("The download for {} doesn't contain that mod, so Kiln didn't install it.", m.name))
    })?;
    // a download from the site may hold several mods, and not all of them change; its versions are not told apart by the
    // mods' own version texts
    #[cfg(feature = "catalog")]
    let whole_download = matches!(m.source, Source::Catalog { .. });
    #[cfg(not(feature = "catalog"))]
    let whole_download = false;
    if !whole_download && new.version == m.from.version && new.hash == m.from.hash {
        return Err(Error::new(ErrorCode::Refused, format!("The download for {} is what you already have.", m.name)));
    }
    if !whole_download && newer(&m.from.version, &new.version) {
        return Err(Error::new(ErrorCode::Refused, format!("The download holds {} {}, which is older than the {} you have. Kiln didn't install it.",
            m.name, new.version, m.from.version)));
    }
    // Crucible asks its own question about authors before it imports
    if !m.confirmed && !matches!(m.source, Source::Crucible { .. }) {
        let (installed, candidate) = (authors(dirs, &m.from), authors(dirs, &new));
        if installed.is_some() && candidate.is_some() && installed != candidate {
            return Err(Error::new(ErrorCode::Conflict, format!("{} {} names other authors than the version you have. Install it only if you trust them.", m.name, new.version))
                .with_detail(serde_json::json!({ "installed": installed, "candidate": candidate, "reason": "authors" })));
        }
    }
    Ok(new)
}

/// The Library entry that already holds exactly the bytes this source would send.
pub(super) fn held(receipts: &receipt::ReceiptFile, kind: ModKind, id: &str, source: &Source) -> Option<LibraryRef> {
    let sha = source.sha256()?;
    receipts.receipts.iter()
        .find(|r| r.library_ref.kind == kind && r.library_ref.id == id && r.artifact_sha256.as_deref() == Some(sha))
        .map(|r| r.library_ref.clone())
}

/// What the Library holds after this mod's source was asked: the entries of its archive.
fn one(ctx: &Ctx, m: &PlanMod, progress: &mut dyn Progress) -> Result<Vec<LibraryRef>> {
    let receipts = receipt::load(ctx.dirs)?;
    // the site's client looks at what the Library holds itself, and writes down where it is from
    #[cfg(feature = "catalog")]
    if matches!(m.source, Source::Catalog { .. }) {
        if !m.confirmed && let Some(reason) = m.source.needs_yes() {
            return Err(Error::new(ErrorCode::Conflict, format!("{} comes from someone else now. Update it only if you trust them.", m.name))
                .with_detail(serde_json::json!({ "reason": reason })));
        }
        return site_fetch(ctx, &m.name, &m.source, progress);
    }
    if let Some(r) = held(&receipts, m.kind, &m.id, &m.source)
        && in_library(ctx.dirs, &r)
    {
        // with whatever else came out of the same file
        let sha = receipts.receipt(&r).and_then(|x| x.artifact_sha256.clone());
        return Ok(receipts.receipts.iter().filter(|x| x.artifact_sha256 == sha && in_library(ctx.dirs, &x.library_ref)).map(|x| x.library_ref.clone()).collect());
    }
    match &m.source {
        Source::Library { hash } => {
            let r = LibraryRef { kind: m.kind, id: m.id.clone(), version: m.version.clone(), hash: hash.clone() };
            if !in_library(ctx.dirs, &r) {
                return Err(Error::new(ErrorCode::NotFound, format!("The newer {} is no longer in the Library. Check for updates again.", m.name)));
            }
            Ok(vec![r])
        }
        Source::Github { repository, release_id, tag, asset_id, asset, size, sha256 } => {
            let file = github_file(ctx, m, repository, tag, asset, *size, sha256, progress)?;
            let refs = import(ctx.dirs, m, &file, Some(m.version.strip_prefix('v').unwrap_or(&m.version)), Some(&m.name), progress)?;
            receipt::capture_github(ctx.dirs, &refs, repository, release_id, tag, asset_id, sha256)?;
            let _ = std::fs::remove_file(&file);
            if let Some(folder) = file.parent() {
                let _ = std::fs::remove_dir(folder);
            }
            Ok(refs)
        }
        Source::Nexus { mod_id, file_id, chain_id } => nexus_file(ctx, m, mod_id, file_id, chain_id, progress),
        Source::Crucible { version_id, sha256, .. } => {
            let client = ctx.crucible.ok_or_else(|| Error::new(ErrorCode::Unsupported, format!("This build of Kiln can't download {} from its pack.", m.name)))?;
            progress.stage("download");
            let request = crate::crucible::mod_updates::InstallRequest {
                kind: m.kind, id: m.id.clone(), version_id: version_id.clone(), sha256: sha256.clone(), accept_authors: m.confirmed,
            };
            Ok(vec![crate::crucible::mod_updates::install(ctx.dirs, client, &request, progress)?.library_ref])
        }
        #[cfg(feature = "catalog")]
        Source::Catalog { .. } => site_fetch(ctx, &m.name, &m.source, progress),
    }
}

/// A path segment of a download URL.
fn segment(text: &str) -> String {
    text.bytes()
        .map(|b| if b.is_ascii_alphanumeric() || matches!(b, b'.' | b'_' | b'-' | b'~') { (b as char).to_string() } else { format!("%{b:02X}") })
        .collect()
}

/// The release file, downloaded into `<data>/updates/download` and verified against its size and SHA-256.
#[allow(clippy::too_many_arguments)]
fn github_file(ctx: &Ctx, m: &PlanMod, repository: &str, tag: &str, asset: &str, size: u64, sha256: &str, progress: &mut dyn Progress)
               -> Result<PathBuf> {
    if !crate::publish::config::is_repository(repository) || !crate::release_binding::is_asset_name(asset)
        || !crate::release_binding::is_sha256_hex(sha256)
    {
        return Err(Error::new(ErrorCode::Refused, format!("{}: the release names a file Kiln won't fetch.", m.name)));
    }
    let url = format!("https://github.com/{repository}/releases/download/{}/{}", segment(tag), segment(asset));
    let client = Client::new(github::policy().plain_host("github.com"), ctx.github, &github::user_agent());
    let pinned = PinnedFile { name: asset, label: &m.name, url: &url, size, sha256, redirects: &github::ASSET_HOSTS };
    pinned_file(ctx.dirs, &client, &pinned, "GitHub", "its release lists", progress)
}

/// A mod's download names its step: from its first count of bytes on it is "download".
struct Fetching<'p>(&'p mut dyn Progress);

impl Progress for Fetching<'_> {
    fn report(&mut self, fraction: Option<f32>, message: &str) {
        self.0.report(fraction, message);
    }

    fn stage(&mut self, id: &str) {
        self.0.stage(id);
    }

    fn transfer(&mut self, done: u64, total: u64, resumed: u64) {
        self.0.stage("download");
        self.0.transfer(done, total, resumed);
    }

    fn item(&mut self, index: u32, total: u32, name: &str) {
        self.0.item(index, total, name);
    }

    fn canceled(&self) -> bool {
        self.0.canceled()
    }
}

/// A file a source lists with its size and SHA-256, downloaded into `<data>/updates/download/<sha256, 16 characters>`
/// (one already there with those bytes is used). The caller holds [`alone`]. `from`: who answered; `listed`: what names
/// the file.
pub(crate) fn pinned_file(dirs: &DataDirs, client: &Client, pinned: &PinnedFile, from: &str, listed: &str, progress: &mut dyn Progress)
                          -> Result<PathBuf> {
    let (name, size) = (pinned.label, pinned.size);
    let folder = download_dir(dirs).join(&pinned.sha256[..16]);
    let file = folder.join(pinned.name);
    crate::mod_size::file_size(size)?;
    if std::fs::symlink_metadata(&file).is_ok_and(|m| m.is_file() && m.len() == size) {
        progress.stage("check");
        if crate::hash::sha256_file_with(&file, progress).is_ok_and(|(sha, n)| n == size && sha == pinned.sha256) {
            return Ok(file);
        }
    }
    if progress.canceled() { return Err(Error::new(ErrorCode::Canceled, "The update was canceled.")); }
    let held = std::fs::symlink_metadata(pinned.part(&folder)).ok()
        .filter(|m| m.is_file() && m.len() <= size).map_or(0, |m| m.len());
    crate::mod_size::room(&folder, size - held, 0, false, 1)?;
    std::fs::create_dir_all(&folder).map_err(crate::util::io_at(&folder, "creating"))?;
    // (what an earlier try left is read first, then the rest comes)
    if held > 0 { progress.stage("check"); }
    crate::fetch::fetch(&folder, pinned, client, Meter { done: 0, total: size }, &mut Fetching(progress)).map_err(|stop| match stop {
        Stop::Canceled => Error::new(ErrorCode::Canceled, "The update was canceled."),
        Stop::TooLong | Stop::Short(_) | Stop::Mismatch => Error::new(ErrorCode::HashMismatch,
            format!("The download of {name} isn't the file {listed}, so Kiln didn't install it. Try again later.")),
        Stop::Status(status) => Error::new(ErrorCode::Network,
            format!("Couldn't download {name}: {from} says {}.", crate::fetch::status_means(status))),
        Stop::Lost(_) => Error::new(ErrorCode::Network,
            format!("The download of {name} broke off. Try again: it continues where it stopped.")),
        Stop::Disk(e) => Error::new(e.code, format!("Kiln couldn't write the download of {name}: {}", e.message)),
        Stop::NotPlain(path) => Error::new(ErrorCode::Refused, format!("{} is in the way of the download. Remove it and try again.", path.display())),
        Stop::Refused(e) | Stop::Other(e) => Error::new(e.code, format!("Couldn't download {name}: {}", e.message)),
    })?;
    Ok(file)
}

/// Imports a checked file. The Library keeps what it had: the new version is a new entry.
fn import(dirs: &DataDirs, m: &PlanMod, file: &Path, version: Option<&str>, title: Option<&str>, progress: &mut dyn Progress)
          -> Result<Vec<LibraryRef>> {
    progress.stage("import");
    let hints = crate::library::ImportHints { title: title.map(str::to_string), version: version.map(str::to_string), ..Default::default() };
    let paths = [file.to_path_buf()];
    let report = crate::library::with_import_hints(hints, || crate::library::import(dirs, &paths, progress))?;
    let refs: Vec<LibraryRef> = report.imported.into_iter().chain(report.existing).collect();
    if refs.is_empty() {
        let why = report.skipped.first().map(|s| format!(" {}", s.reason)).unwrap_or_default();
        return Err(Error::new(ErrorCode::Unsupported, format!("Kiln can't use the download for {}.{why}", m.name)));
    }
    Ok(refs)
}

fn nexus_file(ctx: &Ctx, m: &PlanMod, mod_id: &str, file_id: &str, chain_id: &str, progress: &mut dyn Progress) -> Result<Vec<LibraryRef>> {
    let catalog = ctx.nexus.ok_or_else(|| Error::new(ErrorCode::Unsupported, format!("This build of Kiln doesn't download {} from Nexus Mods.", m.name)))?;
    let version = catalog.client().file_version_by_gsid(crate::nexus::catalog::GAME, file_id)?;
    if version.file.id != chain_id {
        return Err(Error::new(ErrorCode::Refused, format!("Nexus Mods names another file for {}. Check for updates again.", m.name)));
    }
    let receipts = receipt::load(ctx.dirs)?;
    if let Some(r) = receipts.receipts.iter().find(|r| {
        r.library_ref.kind == m.kind && r.library_ref.id == m.id && r.file_version_id.as_deref() == Some(version.id.as_str())
    }) && in_library(ctx.dirs, &r.library_ref)
    {
        return Ok(vec![r.library_ref.clone()]);
    }
    let dir = download_dir(ctx.dirs).join(format!("nexus-{}", file_id.chars().filter(char::is_ascii_digit).collect::<String>()));
    std::fs::create_dir_all(&dir).map_err(crate::util::io_at(&dir, "creating"))?;
    progress.stage("download");
    let got = crate::nexus::install::fetch_checked(catalog, mod_id, file_id, None, None, &dir, progress)?;
    if got.check.no_manifest || got.check.matched == 0 {
        let _ = std::fs::remove_dir_all(&dir);
        return Err(Error::new(ErrorCode::HashMismatch,
            format!("Nexus Mods lists nothing to check the download of {} against, so Kiln won't install it. Get it on its page.", m.name)));
    }
    // imports and the catalog's records are read, changed and written: one install at a time
    let _one = crate::nexus::handler::lock_state(catalog.root(), "install.lock")?;
    let refs = import(ctx.dirs, m, &got.path, Some(&got.version.version), Some(&got.name), progress)?;
    crate::nexus::install::record(catalog, ctx.dirs, mod_id, &got.name, &got.version, refs.clone(), "catalog")?;
    let _ = std::fs::remove_dir_all(&dir);
    Ok(refs)
}

// ------------------------------------------------------------------------------------------------ groups together

/// Groups that need each other in their new versions become one: they go together or not at all.
pub(super) fn merged(dirs: &DataDirs, mut got: Vec<Got>) -> Result<Vec<Got>> {
    let links = |a: &Got, b: &Got| {
        a.mods.iter().any(|m| needs(dirs, &m.to).iter().any(|(id, _)| b.mods.iter().any(|o| o.kind == m.kind && &o.id == id)))
    };
    let mut i = 0;
    while i < got.len() {
        let other = (i + 1..got.len()).find(|&j| links(&got[i], &got[j]) || links(&got[j], &got[i]));
        match other {
            Some(j) => {
                let b = got.remove(j);
                got[i].mods.extend(b.mods);
                got[i].extras.extend(b.extras);
                got[i].notes.extend(b.notes);
                got[i].leaving.extend(b.leaving);
                for version in b.from_site {
                    if !got[i].from_site.contains(&version) {
                        got[i].from_site.push(version);
                    }
                }
            }
            None => i += 1,
        }
    }
    Ok(got)
}

/// The profile with these changes in it, as the switch will save it.
pub(super) fn changed(profile: &Profile, mods: &[ReadyMod], leaving: &[LeavingMod]) -> Profile {
    let mut out = profile.clone();
    for gone in leaving {
        out.mods.list_mut(gone.kind).retain(|x| x.id != gone.id);
    }
    for m in mods {
        let list = out.mods.list_mut(m.kind);
        match list.iter_mut().find(|x| x.id == m.id) {
            Some(x) => {
                (x.version, x.hash) = (m.to.version.clone(), m.to.hash.clone());
                x.enabled |= m.switch_on;
            }
            None => list.push(ProfileMod { id: m.id.clone(), version: m.to.version.clone(), hash: m.to.hash.clone(), enabled: true }),
        }
    }
    out
}

pub(crate) fn satisfies(version: &str, range: &str) -> bool {
    match (VersionRange::try_parse(range), version_of(version)) {
        (Ok(range), Some(v)) => range.satisfies(&v),
        _ => true,
    }
}

/// The newest entry of this mod in `from` that satisfies `range`.
fn newest<'a>(from: impl Iterator<Item = &'a LibraryRef>, kind: ModKind, id: &str, range: &str) -> Option<LibraryRef> {
    from.filter(|r| r.kind == kind && r.id == id && satisfies(&r.version, range))
        .max_by(|a, b| match (version_of(&a.version), version_of(&b.version)) {
            (Some(x), Some(y)) => x.compare(&y),
            (x, y) => x.is_some().cmp(&y.is_some()),
        })
        .cloned()
}

/// Why this mod of the profile keeps its version whatever comes with another mod's update.
pub(crate) fn fixed(dirs: &DataDirs, profile: &Profile, kind: ModKind, id: &str) -> Result<Option<String>> {
    if choice::load(dirs).choices.of(kind, id) == Choice::Stay {
        return Ok(Some("you chose to stay on it".into()));
    }
    Ok(crate::modpack::pack::Pins::of(dirs, &profile.id)?.by(kind, id).map(|pack| format!("it comes from {pack}")))
}

/// The site that publishes mods took this copy's version back.
fn taken_back(ctx: &Ctx, r: &LibraryRef) -> bool {
    #[cfg(feature = "catalog")]
    {
        ctx.site.is_some_and(|site| site.taken_back(r))
    }
    #[cfg(not(feature = "catalog"))]
    {
        let _ = (ctx, r);
        false
    }
}

/// Adds what the new versions need and the profile does not have on: from the archives, the profile's switched-off mods
/// or the Library. What cannot be found is left for the check that follows to report. A mod the player wants to stay,
/// or a pack brings, keeps its version.
pub(super) fn complete(ctx: &Ctx, profile: &Profile, group: &mut Got) -> Result<()> {
    let dirs = ctx.dirs;
    let library: Vec<LibraryRef> = crate::library::list(dirs, None)?.into_iter()
        .flat_map(|e| e.versions.into_iter().map(move |v| LibraryRef { kind: e.kind, id: e.id.clone(), version: v.version, hash: v.hash }))
        .collect();
    let usable = |r: &LibraryRef| !taken_back(ctx, r);
    let mut at = 0;
    while at < group.mods.len() {
        let of = group.mods[at].clone();
        at += 1;
        for (id, range) in needs(dirs, &of.to) {
            let kind = of.kind;
            if group.mods.iter().any(|m| m.kind == kind && m.id == id) {
                continue;
            }
            let have = profile.mods.list(kind).iter().find(|m| m.id == id);
            if have.is_some_and(|m| m.enabled && satisfies(&m.version, &range)) {
                continue;
            }
            let current = have.map(|m| LibraryRef { kind, id: id.clone(), version: m.version.clone(), hash: m.hash.clone() });
            // never an older one than the profile has
            let not_older = |r: &LibraryRef| current.as_ref().is_none_or(|c| !newer(&c.version, &r.version));
            let pick = newest(group.extras.iter().filter(|r| not_older(r)), kind, &id, &range)
                .or_else(|| current.clone().filter(|c| satisfies(&c.version, &range)))
                .or_else(|| newest(library.iter().filter(|r| r.kind == kind && r.id == id && not_older(r) && usable(r)), kind, &id, &range));
            let Some(to) = pick else { continue };
            let off = !have.is_some_and(|m| m.enabled);
            let name = name_of(dirs, &to);
            if let Some(now) = current.as_ref().filter(|c| **c != to) {
                if let Some(why) = fixed(dirs, profile, kind, &id)? {
                    return Err(Error::new(ErrorCode::Refused, format!("{} {} needs a newer {name}, which stays on {}: {why}. Change that in its menu first.",
                        of.name, of.to.version, now.version)));
                }
                group.notes.push(format!("{name} is updated to {} too: {} needs it.", to.version, of.name));
            } else {
                let how = if current.is_some() { "switched on" } else { "added" };
                group.notes.push(format!("{name} is {how}: {} needs it.", of.name));
            }
            let switch_on = off && current.is_some();
            group.mods.push(ReadyMod { kind, id, name, from: current, to, switch_on });
        }
    }
    // a newer version in an archive of another mod of this profile goes in too. What a download from the site holds was
    // planned mod by mod: one that was left out has another source, or is newer
    if !group.from_site.is_empty() {
        return Ok(());
    }
    let entries = history::list(dirs)?;
    for r in group.extras.clone() {
        let Some(have) = profile.mods.list(r.kind).iter().find(|m| m.id == r.id && m.enabled) else { continue };
        if !newer(&r.version, &have.version) || group.mods.iter().any(|m| m.kind == r.kind && m.id == r.id)
            || history::left_behind(&entries, profile).any(|c| c.to == r) || fixed(dirs, profile, r.kind, &r.id)?.is_some()
        {
            continue;
        }
        let from = LibraryRef { kind: r.kind, id: r.id.clone(), version: have.version.clone(), hash: have.hash.clone() };
        let name = name_of(dirs, &r);
        group.notes.push(format!("{name} is updated to {} too: it was in the same download.", r.version));
        group.mods.push(ReadyMod { kind: r.kind, id: r.id.clone(), name, from: Some(from), to: r, switch_on: false });
    }
    Ok(())
}

/// Why these changes cannot go into the profile as it is now (None: they can): what would stop loading.
pub(super) fn obstacle(ctx: &Ctx, games: &[Runtime], profile: &Profile, mods: &[ReadyMod], leaving: &[LeavingMod])
                       -> Result<Option<(Error, Option<String>)>> {
    let after = changed(profile, mods, leaving);
    let broken = env::breaks(ctx, games, profile, &after)?;
    let Some(first) = broken.first() else { return Ok(None) };
    // a new version for an older Kiln than a game has, or for a newer one
    let new: Vec<_> = mods.iter().filter(|m| broken.iter().any(|b| b.kind == m.kind && b.id == m.id))
        .filter_map(|m| Some((m, manifest(ctx.dirs, &m.to)?))).collect();
    if let Some((m, asks)) = new.iter().find_map(|(m, x)| Some((m, env::older_kiln(x, m.kind, games)?))) {
        return Ok(Some((Error::new(ErrorCode::Refused, for_an_older_kiln(&m.name, &m.to.version, &asks, false)), None)));
    }
    for (m, x) in &new {
        let (api, range) = (env::needs_api(x, m.kind, games), env::needs_kiln(ctx.dirs, &m.to, games));
        if api.is_some() || range.is_some() {
            return Ok(Some((needs_newer_kiln(m, api.as_deref(), range.as_deref(), false), api)));
        }
    }
    let names = super::names_of(mods, leaving).join(", ");
    // the name of another mod that would stop, for the window's own sentence
    let mut stops = None;
    let message = match mods.iter().find(|m| broken.iter().any(|b| b.kind == m.kind && b.id == m.id)) {
        Some(m) => {
            let reason = &broken.iter().find(|b| b.kind == m.kind && b.id == m.id).unwrap_or(first).reason;
            format!("{} {} wouldn't load ({reason}). It stays as it is.", m.name, m.to.version)
        }
        None => {
            let other = profile.mods.list(first.kind).iter().find(|m| m.id == first.id)
                .map(|m| name_of(ctx.dirs, &LibraryRef { kind: first.kind, id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone() }))
                .unwrap_or_else(|| first.id.clone());
            let message = if mods.is_empty() {
                format!("Taking {names} out would stop {other} from loading ({}). It stays.", first.reason)
            } else {
                format!("Updating {names} would stop {other} from loading ({}). It waits.", first.reason)
            };
            stops = Some(other);
            message
        }
    };
    let mut why = Error::new(ErrorCode::Refused, message);
    if let Some(other) = stops {
        why = why.with_detail(serde_json::json!({ "stops": other }));
    }
    Ok(Some((why, None)))
}

/// The group with everything it needs, checked against the profile as it is now.
fn finish(ctx: &Ctx, before: &Profile, games: &[Runtime], mut group: Got) -> std::result::Result<Ready, (Error, Option<String>)> {
    let fail = |e: Error| (e, None);
    let profile = crate::profile::get(ctx.dirs, &before.id).map_err(fail)?;
    if profile.created != before.created {
        return Err(fail(Error::new(ErrorCode::Conflict, "The profile this update was for is gone.")));
    }
    complete(ctx, &profile, &mut group).map_err(fail)?;
    if let Some(why) = obstacle(ctx, games, &profile, &group.mods, &group.leaving).map_err(fail)? {
        return Err(why);
    }
    Ok(Ready { profile: profile.id, created: profile.created, group: group.group, mods: group.mods, notes: group.notes,
        leaving: group.leaving, from_site: group.from_site })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::net::{Policy, Response, Transport, WireRequest};

    #[derive(Default)]
    struct Stages { stages: Vec<String>, counts: Vec<(u64, u64, u64)>, cancel_after_wait: bool }
    impl Progress for Stages {
        fn report(&mut self, _: Option<f32>, _: &str) {}
        fn stage(&mut self, id: &str) { if self.stages.last().is_none_or(|s| s != id) { self.stages.push(id.to_string()); } }
        fn transfer(&mut self, done: u64, total: u64, resumed: u64) { self.counts.push((done, total, resumed)); }
        fn canceled(&self) -> bool { self.cancel_after_wait && self.stages.iter().any(|s| s == "waiting") }
    }

    #[test]
    fn waiting_for_download_lock_reports_waiting_stage() {
        let temp = crate::library::TempDir::new(&std::env::temp_dir(), "km-alone-stage").unwrap();
        let dirs = DataDirs::at(temp.path());
        let mut first = Stages::default();
        let _guard = alone(&dirs, &mut first).unwrap();
        assert!(first.stages.is_empty());

        let mut second = Stages { cancel_after_wait: true, ..Default::default() };
        let err = alone(&dirs, &mut second).unwrap_err();
        assert_eq!(err.code, ErrorCode::Canceled);
        assert_eq!(second.stages, vec!["waiting"]);
    }

    #[test]
    fn cached_pinned_file_checks_without_emitting_download_stage() {
        struct Never;
        impl Transport for Never {
            fn exchange(&self, _: WireRequest) -> Result<Response> { panic!("must not fetch cached file") }
        }
        let temp = crate::library::TempDir::new(&std::env::temp_dir(), "km-pinned-cached").unwrap();
        let dirs = DataDirs::at(temp.path());
        let body = b"already verified archive bytes";
        let sha = crate::hash::sha256_hex(body);
        let folder = download_dir(&dirs).join(&sha[..16]);
        std::fs::create_dir_all(&folder).unwrap();
        std::fs::write(folder.join("mod.zip"), body).unwrap();

        let pinned = PinnedFile { name: "mod.zip", label: "Mod", url: "https://cdn.example/mod.zip", size: body.len() as u64, sha256: &sha, redirects: &[] };
        let client = Client::new(Policy::new("test").plain_host("cdn.example"), &Never, "kiln-test");
        let mut log = Stages::default();
        let got = pinned_file(&dirs, &client, &pinned, "kiln.nexus", "kiln.nexus lists", &mut log).unwrap();
        assert_eq!(got, folder.join("mod.zip"));
        assert_eq!(log.stages, vec!["check"]);
    }

    #[test]
    fn a_download_says_it_checks_what_was_there_and_then_downloads_the_rest() {
        struct Host(Vec<u8>);
        impl Transport for Host {
            fn exchange(&self, _: WireRequest) -> Result<Response> { unreachable!() }
            fn download(&self, req: WireRequest, sink: &mut dyn std::io::Write) -> Result<Response> {
                let from: Option<usize> = req.headers.iter().find(|(k, _)| k.eq_ignore_ascii_case("range"))
                    .map(|(_, r)| r.strip_prefix("bytes=").and_then(|r| r.strip_suffix('-')).unwrap().parse().unwrap());
                sink.write_all(&self.0[from.unwrap_or(0)..]).unwrap();
                let headers = from.map(|n| ("Content-Range".to_string(), format!("bytes {n}-{}/{}", self.0.len() - 1, self.0.len()))).into_iter().collect();
                Ok(Response { status: if from.is_some() { 206 } else { 200 }, headers, body: Vec::new() })
            }
        }
        let body = b"a mod's archive, as its site lists it".to_vec();
        let (sha, size) = (crate::hash::sha256_hex(&body), body.len() as u64);
        let host = Host(body.clone());
        let client = Client::new(Policy::new("test").plain_host("cdn.example"), &host, "kiln-test");
        let pinned = PinnedFile { name: "mod.zip", label: "Mod", url: "https://cdn.example/mod.zip", size, sha256: &sha, redirects: &[] };
        for (held, stages) in [(0, vec!["download"]), (10, vec!["check", "download"])] {
            let temp = crate::library::TempDir::new(&std::env::temp_dir(), "km-pinned-steps").unwrap();
            let dirs = DataDirs::at(temp.path());
            let folder = download_dir(&dirs).join(&sha[..16]);
            if held > 0 {
                std::fs::create_dir_all(&folder).unwrap();
                std::fs::write(pinned.part(&folder), &body[..held]).unwrap();
            }
            let mut log = Stages::default();
            let got = pinned_file(&dirs, &client, &pinned, "kiln.nexus", "kiln.nexus lists", &mut log).unwrap();
            assert_eq!(std::fs::read(got).unwrap(), body);
            assert_eq!(log.stages, stages);
            assert_eq!(log.counts.first(), Some(&(held as u64, size, held as u64)));
            assert_eq!(log.counts.last(), Some(&(size, size, held as u64)));
        }
    }
}
