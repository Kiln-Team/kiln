//! What a check says of the Library's mods: the ones the site's (installed from it, or matched and confirmed) are
//! judged against the feed; the ones without any source that the site may know are written down as questions.

use super::Site;
use super::ledger::{Installed, Ledger, Question, SameFile};
use crate::crucible::catalog::{Failure, Feed, Unavailable, source_of};
use crate::library::LibraryRef;
use crate::manifest::Side;
use crate::task::Progress;
use crate::updates::apply::version_of;
use crate::updates::choice;
use crate::updates::github_select::{self, Declared};
use crate::updates::receipt::{ReceiptFile, SourceReceipt};
use crate::updates::{
    CandidateIdentity, CheckItem, CheckOptions, Coverage, ModUpdateStatus, Provider, SourceInfo, SourceOrigin, Target, UnknownReason,
    UpdateProvider, UpdateState,
};
use crate::Result;
use std::cmp::Ordering;
use std::collections::BTreeMap;

/// The site's project as a mod's source.
pub(super) fn source_info(project: &str) -> SourceInfo {
    SourceInfo {
        provider: Provider::Catalog,
        destination: source_of(project),
        origin: SourceOrigin::Receipt,
        authenticated: false,
        spec: None,
        crucible: None,
    }
}

/// The page of a project.
pub(super) fn page(slug: &str) -> String {
    format!("https://kiln.nexus/mods/{slug}")
}

/// Why a check that did not pass leaves a status. `NotChecked` is not among them: a mod nobody asked about yet says
/// nothing in its row, and one whose check failed has to.
fn why(f: &Failure) -> UnknownReason {
    match f {
        Failure::Unavailable(Unavailable::Wait(_)) => UnknownReason::RateLimited,
        _ => UnknownReason::Network,
    }
}

/// The project a mod is asked about, and what is known of the copy.
struct Claim<'a> {
    project: &'a str,
    copy: Option<&'a Installed>,
}

/// The site's mods: what was installed from it or matched by its file, else what the player said by name. The player's
/// own choice of another source, and a record of an install from elsewhere, come first.
fn claim_of<'a>(ledger: &'a Ledger, receipts: &ReceiptFile, t: &Target) -> Option<Claim<'a>> {
    let r = &t.library_ref;
    if receipts.manual(r.kind, &r.id).is_some() {
        return None;
    }
    if let Some(copy) = ledger.of(r) {
        return Some(Claim { project: &copy.project, copy: Some(copy) });
    }
    if receipts.receipt(r).and_then(SourceReceipt::source).is_some() {
        return None;
    }
    ledger.linked(r).map(|a| Claim { project: &a.project, copy: None })
}

/// The mod has no place to update from and nothing was said about it yet: the site may be asked about.
fn sourceless(ledger: &Ledger, receipts: &ReceiptFile, t: &Target) -> bool {
    let r = &t.library_ref;
    receipts.manual(r.kind, &r.id).is_none()
        && ledger.of(r).is_none()
        && ledger.answered(r).is_none()
        && receipts.receipt(r).and_then(SourceReceipt::source).is_none()
        && t.authored.is_none()
        && receipts.source(r.kind, &r.id).is_none()
}

/// "Is this mod that project?", when one project holds the mod's identity: with the version when the file is the one
/// the site lists for it. Several projects for one name: no question, no guess. A mod of an optional file is asked about
/// by that file alone: by its name it is an ordinary mod.
fn question(t: &Target, receipts: &ReceiptFile, feed: &Feed) -> std::result::Result<Option<Question>, Failure> {
    let r = &t.library_ref;
    let kind = r.kind.as_str();
    let sha = receipts.receipt(r).and_then(|x| x.artifact_sha256.as_deref()).or(t.package_sha256.as_deref());
    let by_file = match sha {
        Some(sha) => feed.by_file(kind, &r.id, sha)?
            .map(|found| (found, false)).or(feed.by_optional_file(kind, &r.id, sha)?.map(|found| (found, true)))
            .map(|((p, e), optional)| (p, Some(SameFile { version_id: e.mv.clone(), version: e.v.clone(), sha256: sha.to_string(), optional }))),
        None => None,
    };
    let found = match by_file {
        Some(found) => Some(found),
        None => match feed.by_identity(kind, &r.id)?.as_slice() {
            [one] => Some((*one, None)),
            _ => None,
        },
    };
    Ok(found.map(|(project, file)| Question { library_ref: r.clone(), name: t.name.clone(), project: project.p.clone(), owner: project.o.clone(), adult: project.adult, file }))
}

impl Site<'_> {
    /// Writes down the questions about mods without a source.
    fn match_library(&self, targets: &[Target], receipts: &ReceiptFile, feed: &Feed) -> Result<()> {
        Ledger::change(self.client.dirs, |ledger| {
            let mut asked = BTreeMap::new();
            for t in targets.iter().filter(|t| sourceless(ledger, receipts, t)) {
                match question(t, receipts, feed) {
                    Ok(Some(q)) => {
                        asked.insert(choice::key(t.library_ref.kind, &t.library_ref.id), q);
                    }
                    Ok(None) => {}
                    // a part of the list is not here: what was asked before stays asked
                    Err(_) => return,
                }
            }
            // a check may be about some mods only: the questions about the others stay
            for t in targets {
                ledger.questions.remove(&choice::key(t.library_ref.kind, &t.library_ref.id));
            }
            ledger.questions.extend(asked);
        })
    }

    /// The status of one of the site's mods by a feed that passed its checks.
    fn judge(&self, mut s: ModUpdateStatus, t: &Target, claim: &Claim, feed: &Feed, opts: &CheckOptions) -> ModUpdateStatus {
        s.coverage = Coverage::Complete;
        let r = &t.library_ref;
        let entry = match feed.project(claim.project).and_then(|p| Ok(p.zip(feed.newest(claim.project)?))) {
            // (a project that no longer has this very mod offers nothing for it, whatever else it has)
            Ok(Some((project, entry))) if project.has(r.kind.as_str(), &r.id) => entry,
            // on hold, withdrawn, gone or somebody else's by now: not offered any more
            Ok(_) => return s.unknown(UnknownReason::ReleaseRemoved),
            Err(_) => return s.unknown(UnknownReason::Network),
        };
        s.candidate_identity = Some(CandidateIdentity {
            release_id: Some(entry.mv.clone()),
            artifact_sha256: entry.sha.first().cloned(),
            ..Default::default()
        });
        let from = claim.copy.map_or(r.version.as_str(), |c| c.version.as_str());
        let state = if claim.copy.is_some_and(|c| c.is(&entry.mv)) {
            UpdateState::Current
        } else {
            match version_of(&entry.v).zip(version_of(from)).map(|(new, old)| new.compare(&old)) {
                // never a downgrade
                Some(Ordering::Less) => UpdateState::Current,
                Some(Ordering::Greater) => UpdateState::Available,
                Some(Ordering::Equal) if claim.copy.is_some() => UpdateState::NewUpload,
                // matched by name, and the same number: nobody knows whether these are the same bytes
                Some(Ordering::Equal) => return s.unknown(UnknownReason::SameVersionUnbound),
                None => return s.unknown(UnknownReason::NonSemver),
            }
        };
        if state != UpdateState::Current {
            s.candidate_version = Some(entry.v.clone());
            // (the list does not say the side: the record does, before anything is installed)
            let declared = entry.api.clone().map(|api_version| Declared { side: Side::Both, api_version });
            s.compatibility = github_select::compatibility_for_kind(declared.as_ref(), &opts.api_version, t.side, r.kind);
        }
        s.with_state(state)
    }

    fn status(&self, t: &Target, claim: &Claim, feed: Option<&Feed>, failed: Option<UnknownReason>, opts: &CheckOptions) -> ModUpdateStatus {
        let mut s = ModUpdateStatus::new(t.library_ref.clone(), &t.name, Some(source_info(claim.project)));
        s.page_url = claim.copy.and_then(|c| c.slug.as_deref()).map(page);
        let Some(feed) = feed else { return s.unknown(failed.unwrap_or(UnknownReason::NotChecked)) };
        s.checked_at = Some(crate::util::rfc3339(feed.checked / 1000));
        let s = self.judge(s, t, claim, feed, opts);
        match failed {
            Some(why) => s.into_stale(why),
            None => s,
        }
    }

    /// The version the last list offers for `s`, by its number.
    pub(super) fn offered_version(&self, s: &ModUpdateStatus, project: &str, mv: &str) -> Option<String> {
        let feed = self.kept();
        let entry = feed.as_ref().and_then(|f| f.newest(project).ok().flatten()).filter(|e| e.mv == mv);
        entry.map(|e| e.v.clone()).or_else(|| s.candidate_version.clone())
    }

    /// Whether version `v` of `project` is a newer one than the copy `have`: by the download's number for a copy that
    /// is known to be the project's, by the mod's own for one the player brought.
    pub(super) fn is_newer(&self, project: &str, mv: &str, v: &str, have: &LibraryRef) -> bool {
        let order = |new: &str, old: &str| version_of(new).zip(version_of(old)).map(|(new, old)| new.compare(&old));
        match self.ledger().of(have).filter(|c| c.project == project) {
            // (the same number may be published again)
            Some(copy) => !copy.is(mv) && matches!(order(v, &copy.version), Some(Ordering::Greater | Ordering::Equal)),
            None => order(self.part_version(mv, have).as_deref().unwrap_or(v), &have.version) == Some(Ordering::Greater),
        }
    }
}

impl UpdateProvider for Site<'_> {
    fn provider(&self) -> Provider {
        Provider::Catalog
    }

    /// No item is ever the site's by a manifest or a receipt: its mods are claimed.
    fn check(&self, items: &[CheckItem], _: &CheckOptions, _: &mut dyn Progress) -> Result<Vec<ModUpdateStatus>> {
        Ok(items.iter().map(|i| i.status(false)).collect())
    }

    fn claim(&self, targets: &[Target], opts: &CheckOptions, _: &mut dyn Progress) -> Result<Vec<Option<ModUpdateStatus>>> {
        if targets.is_empty() {
            return Ok(Vec::new());
        }
        let answer = if opts.offline { self.last() } else { self.checked() };
        // a check that failed still knows what an earlier one saw, and says that it is old
        let (feed, failed) = match answer {
            Ok(f) => (Some(f), None),
            Err(f) => (self.kept(), Some(why(&f))),
        };
        self.read_again();
        let receipts = self.receipts()?;
        if let Some(feed) = &feed {
            self.match_library(targets, &receipts, feed)?;
        }
        self.read_again();
        let ledger = self.ledger();
        Ok(targets.iter()
            .map(|t| claim_of(&ledger, &receipts, t).map(|claim| self.status(t, &claim, feed.as_deref(), failed, opts)))
            .collect())
    }
}
