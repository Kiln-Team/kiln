//! What a check says of the Library's mods: the ones the site's (installed from it, or matched and confirmed) are
//! judged against the feed; the ones without any source that the site may know are written down as questions.

use super::Site;
use super::ledger::{How, Installed, Ledger, Question};
use crate::crucible::catalog::{Failure, Feed, FeedEntry, FeedProject, Unavailable, mod_kind, source_of};
use crate::library::LibraryRef;
use crate::manifest::{ModKind, Side};
use crate::task::Progress;
use crate::updates::apply::version_of;
use crate::updates::choice;
use crate::updates::github_select::{self, Declared};
use crate::updates::receipt::{self, ReceiptFile, SourceReceipt};
use crate::updates::{
    CandidateIdentity, CheckItem, CheckOptions, Coverage, ModUpdateStatus, Provider, SourceInfo, SourceOrigin, Target, UnknownReason,
    UpdateProvider, UpdateState,
};
use crate::Result;
use std::cmp::Ordering;
use std::collections::BTreeMap;

/// The page of a project.
pub(super) fn page(slug: &str) -> String {
    format!("https://kiln.nexus/mods/{slug}")
}

/// Why a check that did not pass leaves a status.
fn why(f: &Failure) -> UnknownReason {
    match f {
        Failure::Unavailable(Unavailable::Offline | Unavailable::Server(_)) => UnknownReason::Network,
        Failure::Unavailable(Unavailable::Wait(_)) => UnknownReason::RateLimited,
        _ => UnknownReason::NotChecked,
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
    ledger.answered(r).filter(|a| a.yes).map(|a| Claim { project: &a.project, copy: None })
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

/// What the site's list says of the copy.
fn seen(project: &FeedProject, entry: &FeedEntry, library_ref: LibraryRef, sha256: &str) -> Installed {
    let mods = project.ids.iter().filter_map(|(k, m)| Some((mod_kind(k)?, m.clone()))).collect();
    Installed { library_ref, project: project.p.clone(), version_id: Some(entry.mv.clone()), version: Some(entry.v.clone()),
        owner: Some(project.o.clone()), sha256: Some(sha256.to_string()), slug: None, mods, how: How::Seen }
}

impl Site<'_> {
    /// Writes down which copies hold a file the site lists, and the questions about mods without a source: by the file
    /// first, else by the mod's identity when exactly one project holds it.
    fn match_library(&self, targets: &[Target], receipts: &ReceiptFile, feed: &Feed) -> Result<()> {
        let known: Vec<Installed> = receipts.receipts.iter().filter_map(|r| {
            let sha = r.artifact_sha256.as_deref()?;
            let (project, entry) = feed.by_sha(sha).ok()??;
            Some(seen(project, entry, r.library_ref.clone(), sha))
        }).collect();
        Ledger::change(self.client.dirs, |ledger| {
            for copy in known {
                ledger.put(copy);
            }
            // a check may be about some mods only: the questions about the others stay
            for t in targets {
                ledger.questions.remove(&choice::key(t.library_ref.kind, &t.library_ref.id));
            }
            let mut questions = BTreeMap::new();
            for t in targets.iter().filter(|t| sourceless(ledger, receipts, t)) {
                let r = &t.library_ref;
                let sha = receipts.receipt(r).and_then(|x| x.artifact_sha256.as_deref()).or(t.package_sha256.as_deref());
                let by_file = match sha.map(|sha| feed.by_sha(sha)) {
                    Some(Ok(found)) => found,
                    Some(Err(_)) => return,
                    None => None,
                };
                let found = match by_file {
                    Some((project, entry)) => Some((project, Some(entry))),
                    None => match feed.by_identity(r.kind.as_str(), &t.mod_id) {
                        // several projects for one name: no question, no guess
                        Ok(hits) => (hits.len() == 1).then(|| (hits[0], None)),
                        Err(_) => return,
                    },
                };
                if let Some((project, entry)) = found {
                    questions.insert(choice::key(r.kind, &r.id), Question {
                        library_ref: r.clone(),
                        name: t.name.clone(),
                        project: project.p.clone(),
                        version_id: entry.map(|e| e.mv.clone()),
                        version: entry.map(|e| e.v.clone()),
                        owner: Some(project.o.clone()),
                        sha256: entry.and(sha).map(str::to_string),
                    });
                }
            }
            ledger.questions.extend(questions);
        })
    }

    /// The status of one of the site's mods by a feed that passed its checks.
    fn judge(&self, mut s: ModUpdateStatus, t: &Target, claim: &Claim, feed: &Feed, opts: &CheckOptions) -> ModUpdateStatus {
        s.coverage = Coverage::Complete;
        let entry = match feed.newest(claim.project) {
            Ok(Some(e)) => e,
            // on hold, withdrawn or gone: not offered any more
            Ok(None) => return s.unknown(UnknownReason::ReleaseRemoved),
            Err(_) => return s.unknown(UnknownReason::NotChecked),
        };
        s.candidate_identity = Some(CandidateIdentity {
            release_id: Some(entry.mv.clone()),
            artifact_sha256: entry.sha.first().cloned(),
            ..Default::default()
        });
        let have = claim.copy.and_then(|c| c.version_id.as_deref());
        let from = claim.copy.and_then(|c| c.version.as_deref()).unwrap_or(&t.library_ref.version);
        let state = if have == Some(entry.mv.as_str()) {
            UpdateState::Current
        } else {
            match version_of(&entry.v).zip(version_of(from)).map(|(new, old)| new.compare(&old)) {
                // never a downgrade
                Some(Ordering::Less) => UpdateState::Current,
                Some(Ordering::Greater) => UpdateState::Available,
                Some(Ordering::Equal) if have.is_some() => UpdateState::NewUpload,
                // matched by name, and the same number: nobody knows whether these are the same bytes
                Some(Ordering::Equal) => return s.unknown(UnknownReason::SameVersionUnbound),
                None => return s.unknown(UnknownReason::NonSemver),
            }
        };
        if state != UpdateState::Current {
            s.candidate_version = Some(entry.v.clone());
            // (the list does not say the side: the record does, before anything is installed)
            let declared = entry.api.clone().map(|api_version| Declared { side: Side::Both, api_version });
            s.compatibility = github_select::compatibility_for_kind(declared.as_ref(), &opts.api_version, t.side, t.library_ref.kind);
        }
        s.with_state(state)
    }

    fn status(&self, t: &Target, claim: &Claim, feed: Option<&Feed>, failed: Option<UnknownReason>, opts: &CheckOptions) -> ModUpdateStatus {
        let source = SourceInfo {
            provider: Provider::Catalog,
            destination: source_of(claim.project),
            origin: SourceOrigin::Receipt,
            authenticated: false,
            spec: None,
            crucible: None,
        };
        let mut s = ModUpdateStatus::new(t.library_ref.clone(), &t.name, Some(source));
        s.page_url = claim.copy.and_then(|c| c.slug.as_deref()).map(page);
        let Some(feed) = feed else { return s.unknown(failed.unwrap_or(UnknownReason::NotChecked)) };
        s.checked_at = Some(crate::util::rfc3339(feed.checked / 1000));
        let s = self.judge(s, t, claim, feed, opts);
        match failed {
            Some(why) => s.into_stale(why),
            None => s,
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
        let answer = if opts.offline { self.client.last_check() } else { self.client.check_feed() };
        // a check that failed still knows what an earlier one saw, and says that it is old
        let (feed, failed) = match answer {
            Ok(f) => (Some(f), None),
            Err(f) => (self.client.kept_feed(), Some(why(&f))),
        };
        let receipts = receipt::load(self.client.dirs)?;
        if let Some(feed) = &feed {
            self.match_library(targets, &receipts, feed)?;
        }
        let ledger = Ledger::read(self.client.dirs);
        Ok(targets.iter()
            .map(|t| claim_of(&ledger, &receipts, t).map(|claim| self.status(t, &claim, feed.as_ref(), failed, opts)))
            .collect())
    }
}

/// The mod kind of a catalog word, for callers that only have the word.
pub(super) fn kind_of(word: &str) -> Option<ModKind> {
    mod_kind(word)
}
