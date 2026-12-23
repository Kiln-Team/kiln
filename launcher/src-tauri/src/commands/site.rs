//! kiln.nexus in the launcher's mod updates (`kiln_manage::crucible::site`). Direct builds only, like the rest of mod
//! updates: the Nexus Mods build has nothing of it. A build without the site's key asks it nothing.

use crate::state::{blocking, dirs};
use kiln_manage::crucible::site::updates::ledger::Ledger;
use kiln_manage::crucible::site::updates::{Asked, Site, SiteNote, Together};
use kiln_manage::crucible::site::{self, Client};
use kiln_manage::library::LibraryRef;
use kiln_manage::manifest::ModKind;
use kiln_manage::net::UreqTransport;
use kiln_manage::paths::DataDirs;
use kiln_manage::updates::apply::SiteSteps;
use kiln_manage::Error;
use kiln_manage::crucible::site::packs::{Connect, PackSource};
use kiln_manage::modpack::linked;
use serde::Serialize;

/// The connections one piece of work uses.
pub(crate) struct Connections {
    api: UreqTransport,
    feed: UreqTransport,
    files: UreqTransport,
}

impl Connections {
    /// None: there is nothing to ask. `quick`: at Play and when a game closes, where the site's list gets no longer
    /// than any other answer.
    pub(crate) fn new(quick: bool) -> Option<Connections> {
        site::configured().then(|| Connections {
            api: site::api_transport(),
            feed: if quick { site::api_transport() } else { site::feed_transport() },
            files: site::file_transport(),
        })
    }

    pub(crate) fn site<'a>(&'a self, dirs: &'a DataDirs) -> Site<'a> {
        Site::new(Client::new(dirs, &self.api, &self.feed, &self.files))
    }
}

impl Connect for Connections {
    fn site<'a>(&'a self, dirs: &'a DataDirs) -> Site<'a> {
        Connections::site(self, dirs)
    }
}

/// Whether this program asks the site anything: it has the site's key.
pub(crate) fn in_build() -> bool {
    Connections::new(true).is_some()
}

/// Runs one piece of work on packs with the site as where their linked mods come from, then counts what went in. A build
/// without the site's key asks it nothing: linked mods come from the Library.
pub(crate) fn with_packs<T>(dirs: &DataDirs, quick: bool, f: impl FnOnce() -> T) -> T {
    let Some(connections) = Connections::new(quick) else { return f() };
    let source = PackSource::new(dirs, connections);
    let done = linked::with_linked(Some(source.clone()), f);
    count(dirs, source.take_installed());
    done
}

/// Runs `f` with what tells whether a copy's version was taken down since, by the last list that passed a check: no
/// request. (A build without the site's key knows of none.)
pub(crate) fn with_down<T>(dirs: &DataDirs, f: impl FnOnce(&dyn Fn(&LibraryRef) -> bool) -> T) -> T {
    match Connections::new(true) {
        Some(connections) => {
            let site = connections.site(dirs);
            f(&|r| site.taken_back(r))
        }
        None => f(&|_| false),
    }
}

/// Counts the installs the work made, unless the player turned counting off. Nobody waits for it.
pub(crate) fn count(dirs: &DataDirs, installed: Vec<String>) {
    let counting = crate::state::read_settings().is_ok_and(|s| s.crucible_stats);
    if installed.is_empty() || !counting {
        return;
    }
    let dirs = dirs.clone();
    std::thread::spawn(move || {
        if let Some(c) = Connections::new(false) {
            let site = c.site(&dirs);
            for version in installed {
                site.client().count_install(&version, counting);
            }
        }
    });
}

/// What the mod list shows of the site: notes on installed mods, the mods the player is asked about, and the mods that
/// came in one download.
#[derive(Debug, Default, Serialize)]
pub(crate) struct Said {
    notes: Vec<SiteNote>,
    questions: Vec<Asked>,
    downloads: Vec<Together>,
}

/// From what is on the disk: no request. A part that cannot be read is left out, never the Update buttons.
pub(crate) fn said(dirs: &DataDirs, profile: &str) -> Said {
    let Some(connections) = Connections::new(true) else { return Said::default() };
    let site = connections.site(dirs);
    Said {
        notes: site.notes(profile).unwrap_or_default(),
        questions: site.questions(),
        downloads: site.downloads(profile).unwrap_or_default(),
    }
}

/// The same for a server's mods, read as a profile: what the site says of them. (Nothing is asked about them.)
pub(crate) fn said_of(dirs: &DataDirs, mods: &kiln_manage::profile::Profile) -> Said {
    let Some(connections) = Connections::new(true) else { return Said::default() };
    let site = connections.site(dirs);
    Said { notes: site.notes_of(mods).unwrap_or_default(), questions: Vec::new(), downloads: site.downloads_of(mods).unwrap_or_default() }
}

/// The mods a choice about `kind`/`id` counts for: all of its download.
pub(crate) fn chosen_with(dirs: &DataDirs, kind: ModKind, id: &str) -> Vec<(ModKind, String)> {
    let mut mods = Ledger::read(dirs).download_of(kind, id);
    if !mods.iter().any(|(k, m)| *k == kind && m == id) {
        mods.push((kind, id.to_string()));
    }
    mods
}

pub(super) async fn answer(kind: ModKind, id: String, yes: bool) -> Result<bool, Error> {
    blocking(move || Ledger::change(&dirs()?, |ledger| ledger.answer(kind, &id, yes))).await
}
