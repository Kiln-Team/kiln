//! kiln.nexus in the launcher's mod updates (`kiln_mod_updates::crucible::site`). Direct builds only, like the rest of mod
//! updates: the Nexus Mods build has nothing of it. A build without the site's key asks it nothing.

use kiln_launcher_lib::state::{blocking, dirs};
use kiln_mod_updates::crucible::site::updates::ledger::Ledger;
use kiln_mod_updates::crucible::site::updates::{Asked, Site, SiteNote, Together, WithFiles};
use kiln_mod_updates::crucible::site::{self, Client};
use kiln_manage::library::LibraryRef;
use kiln_manage::manifest::ModKind;
use kiln_manage::net::Transport;
use kiln_manage::paths::DataDirs;
use kiln_mod_updates::apply::SiteSteps;
use kiln_manage::Error;
use kiln_mod_updates::crucible::site::packs::{Connect, PackSource};
use kiln_manage::modpack::linked;
use serde::Serialize;

#[cfg(test)]
pub(crate) static LATER_MS: std::sync::atomic::AtomicI64 = std::sync::atomic::AtomicI64::new(0);

/// The connections one piece of work uses.
pub(crate) struct Connections {
    api: Box<dyn Transport>,
    feed: Box<dyn Transport>,
    files: Box<dyn Transport>,
    /// A debug build given a service on this machine (KILN_CRUCIBLE_DEV): it is asked instead of the real site.
    elsewhere: Option<site::dev::Elsewhere>,
}

impl Connections {
    /// None: there is nothing to ask. `quick`: at Play and when a game closes, where the site's list gets no longer
    /// than any other answer.
    pub(crate) fn new(quick: bool) -> Option<Connections> {
        #[cfg(any(debug_assertions, feature = "crucible-dev"))]
        if let Some(spec) = std::env::var("KILN_CRUCIBLE_DEV").ok().filter(|s| !s.trim().is_empty()) {
            // with a local service named, the real site is never asked, whether it names a mod site or not
            return Connections::on_this_machine(&spec);
        }
        site::configured().then(|| Connections {
            api: Box::new(site::api_transport()),
            feed: Box::new(if quick { site::api_transport() } else { site::feed_transport() }),
            files: Box::new(site::file_transport()),
            elsewhere: None,
        })
    }

    #[cfg(any(debug_assertions, feature = "crucible-dev"))]
    fn on_this_machine(spec: &str) -> Option<Connections> {
        let one = || site::dev::from_spec(spec).ok().flatten();
        let ((elsewhere, api), (_, feed), (_, files)) = (one()?, one()?, one()?);
        Some(Connections { api: Box::new(api), feed: Box::new(feed), files: Box::new(kiln_manage::net::Cancelable::new(std::sync::Arc::new(files))), elsewhere: Some(elsewhere) })
    }

    /// The client of one piece of work.
    pub(crate) fn client<'a>(&'a self, dirs: &'a DataDirs) -> Client<'a> {
        let client = Client::new(dirs, &*self.api, &*self.feed, &*self.files);
        let client = match &self.elsewhere {
            Some(at) => client.elsewhere(at),
            None => client,
        };
        // the end-to-end test of a list that is too old
        #[cfg(test)]
        let client = match LATER_MS.load(std::sync::atomic::Ordering::SeqCst) {
            0 => client,
            later => client.with_clock_for_tests(move || kiln_manage::util::now_unix() * 1000 + later),
        };
        client
    }

    pub(crate) fn site<'a>(&'a self, dirs: &'a DataDirs) -> Site<'a> {
        Site::new(self.client(dirs))
    }
}

impl Connect for Connections {
    fn site<'a>(&'a self, dirs: &'a DataDirs) -> Site<'a> {
        Connections::site(self, dirs)
    }
}

/// Whether this program asks the site anything: it has the site's key (a debug build: or was given a local site's).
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
    let counting = kiln_launcher_lib::state::read_settings().is_ok_and(|s| s.crucible_stats);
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

/// What the mod list shows of the site: notes on installed mods, the mods the player is asked about, the mods that came
/// in one download, and those whose version has optional files.
#[derive(Debug, Default, Serialize)]
pub(crate) struct Said {
    notes: Vec<SiteNote>,
    questions: Vec<Asked>,
    downloads: Vec<Together>,
    optional: Vec<WithFiles>,
}

/// From what is on the disk: no request. A part that cannot be read is left out, never the Update buttons.
pub(crate) fn said(dirs: &DataDirs, profile: &str) -> Said {
    let Some(connections) = Connections::new(true) else { return Said::default() };
    let site = connections.site(dirs);
    Said {
        notes: site.notes(profile).unwrap_or_default(),
        questions: site.questions(),
        downloads: site.downloads(profile).unwrap_or_default(),
        optional: site.with_files(profile).unwrap_or_default(),
    }
}

/// The same for a server's mods, read as a profile: what the site says of them. (Nothing is asked about them.)
pub(crate) fn said_of(dirs: &DataDirs, mods: &kiln_manage::profile::Profile) -> Said {
    let Some(connections) = Connections::new(true) else { return Said::default() };
    let site = connections.site(dirs);
    Said {
        notes: site.notes_of(mods).unwrap_or_default(),
        questions: Vec::new(),
        downloads: site.downloads_of(mods).unwrap_or_default(),
        optional: site.with_files_of(mods).unwrap_or_default(),
    }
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

#[cfg(test)]
mod e2e;
