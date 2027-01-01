// SPDX-License-Identifier: MIT
//! The worlds an older Kiln has no room for, for the question before somebody goes back to one (since 1.1.2).
//!
//! Kiln leaves a mark beside such a world, `kiln/data/worlds/<world id>/needs-kiln.json` (Kiln.Saves' WorldNeeds.cs):
//! the oldest Kiln that holds the world, and why. A world without a mark fits every Kiln there was before marks.
//! Everything here only reads. A mark that can't be read counts as none, and a mark whose world is gone is not spoken of.
//!
//! [`going_back`] is the one rule, for the launcher's window and for [`crate::install`], which refuses such an install
//! unless it is told to go on ([`crate::install::InstallOptions::older_anyway`]).

use super::voxel_envelope::{Walk, open_plain, world_name};
use super::world_mods::header;
use super::SaveDir;
use crate::game::{GameInstall, GameKind};
use crate::{Error, ErrorCode, Result};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::io::Read;
use std::path::Path;

/// The mark's name in a world's own folder.
pub const MARK: &str = "needs-kiln.json";
const MAX_MARK_BYTES: u64 = 64 * 1024;
/// `detail.kind` of the refusal.
pub const REFUSAL: &str = "olderKiln";

/// A world the older Kiln has no room for.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct TightWorld {
    /// The world's own id.
    pub world: String,
    /// Its name as the game shows it; None: it can't be read.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub name: Option<String>,
    /// Its files (`.../world0.ksd`, more than one when there are copies). Empty: the save folders could not all be read.
    #[serde(default)]
    pub files: Vec<String>,
    /// The oldest Kiln that holds it.
    pub kiln: String,
    /// Why. Empty: a later Kiln wrote the mark in a form this one does not know.
    #[serde(default)]
    pub reasons: Vec<TightReason>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct TightReason {
    /// `items`: kinds of items in the world's list; `templates-placed`: different things standing in it;
    /// `templates-list`: different things it can have. A later Kiln may add more.
    pub kind: String,
    /// How many there were.
    #[serde(default)]
    pub count: u64,
    /// How many an older Kiln has room for.
    #[serde(default)]
    pub room: u64,
    /// The oldest Kiln with room for them.
    #[serde(default)]
    pub kiln: String,
}

/// `1.1.2` of `1.1.2`, `1.1.2+beta.3`, `1.1.2-dev` and `1.1.2+20270101.abc1234`: a test build has the room of its version.
fn core(version: &str) -> Option<[u64; 3]> {
    let v = version.trim();
    let mut parts = v[..v.find(['-', '+']).unwrap_or(v.len())].split('.').map(|p| p.parse().ok());
    let out = [parts.next()??, parts.next()??, parts.next()??];
    parts.next().is_none().then_some(out)
}

/// True when `version` is a Kiln older than `needed`. Never for a version nobody can read.
fn older(version: &str, needed: &str) -> bool {
    matches!((core(version), core(needed)), (Some(v), Some(n)) if v < n)
}

fn read_mark(path: &Path) -> Option<(String, Vec<TightReason>)> {
    let (file, md) = open_plain(path)?;
    if md.len() > MAX_MARK_BYTES {
        return None;
    }
    let mark: serde_json::Value = serde_json::from_reader(file.take(MAX_MARK_BYTES)).ok()?;
    mark["format"].as_u64()?;
    let all = mark["kiln"].as_str().filter(|v| core(v).is_some())?;
    let reasons = mark["reasons"].as_array().into_iter().flatten().filter_map(|r| {
        let mut r: TightReason = serde_json::from_value(r.clone()).ok()?;
        if core(&r.kiln).is_none() {
            r.kiln = all.into();
        }
        Some(r)
    }).collect();
    Some((all.into(), reasons))
}

/// The marks of this game's worlds, by world id.
fn marks(install: &GameInstall) -> BTreeMap<String, (String, Vec<TightReason>)> {
    let worlds = install.path.join(crate::paths::game::DATA).join("worlds");
    std::fs::read_dir(worlds).into_iter().flatten().flatten().filter_map(|e| {
        let id = e.file_name().to_str()?.to_ascii_lowercase();
        Some((id, read_mark(&e.path().join(MARK))?))
    }).collect()
}

/// Where the game's worlds are, and whether a place could not be looked at. A server whose save folder is gone has no
/// world (its next start makes a new one), unless the place it was in is gone too: a drive that is not there.
fn save_folders(install: &GameInstall) -> (Vec<SaveDir>, bool) {
    match install.kind {
        GameKind::Client => super::guard_dirs(install).unwrap_or((Vec::new(), true)),
        GameKind::Server => match crate::server::reset::save_folder(&install.path, install.prefix.as_deref()) {
            Ok(path) if path.is_dir() => (vec![SaveDir { label: "savegame".into(), path, steam_id: None, recursive: true }], false),
            Ok(path) => (Vec::new(), path.symlink_metadata().is_ok() || !path.parent().is_some_and(Path::is_dir)),
            Err(_) => (Vec::new(), true),
        },
    }
}

/// The first bytes of a world file, [`header`]'s. None: it could not be opened or read.
fn first_bytes(path: &Path) -> Option<Vec<u8>> {
    let mut out = Vec::new();
    open_plain(path)?.0.take(36).read_to_end(&mut out).ok()?;
    Some(out)
}

/// The worlds of this game that `target` has no room for, when that is a step back. `installed`: the Kiln the game has
/// now (None: none is installed, or nobody knows). Whoever has already gone back past a world's mark is not asked again:
/// of a mark with more than one reason only those that this step is the one to go past.
pub fn going_back(install: &GameInstall, installed: Option<&str>, target: &str) -> Vec<TightWorld> {
    let back = |needed: &str| older(target, needed) && !installed.is_some_and(|now| older(now, needed));
    let mut marks = marks(install);
    marks.retain(|_, (kiln, reasons)| {
        let all = back(kiln);
        reasons.retain(|r| back(&r.kiln));
        all || !reasons.is_empty()
    });
    if marks.is_empty() {
        return Vec::new();
    }
    let (folders, unchecked) = save_folders(install);
    let walk = Walk::of(&folders);
    let mut found: BTreeMap<String, (Option<String>, Vec<String>)> = BTreeMap::new();
    let mut unread = false; // a file that can't be read now may be any world: none is called deleted then
    for path in walk.worlds() {
        let Some(head) = first_bytes(path) else { unread = true; continue };
        let Some(save) = header(&mut head.as_slice()).filter(|s| marks.contains_key(&s.world)) else { continue };
        let at = found.entry(save.world).or_default();
        at.0 = at.0.take().or_else(|| world_name(path));
        at.1.push(path.display().to_string());
    }
    let unchecked = unchecked || unread || walk.incomplete();
    marks.into_iter().filter_map(|(world, (kiln, reasons))| {
        let (name, files) = match found.remove(&world) {
            Some(f) => f,
            None if unchecked => (None, Vec::new()),
            None => return None, // deleted, or moved to another computer
        };
        Some(TightWorld { world, name, files, kiln, reasons })
    }).collect()
}

/// [`going_back`] from the Kiln this game's receipt says, which comes with it (None: no Kiln, or no readable receipt).
pub fn from_installed(install: &GameInstall, target: &str) -> (Option<String>, Vec<TightWorld>) {
    let now = crate::install::read_receipt(&install.path).ok().flatten().map(|r| r.runtime.version);
    let worlds = going_back(install, now.as_deref(), target);
    (now, worlds)
}

fn thousands(n: u64) -> String {
    let digits = n.to_string();
    let mut out = String::new();
    for (i, c) in digits.chars().enumerate() {
        if i > 0 && (digits.len() - i).is_multiple_of(3) {
            out.push(',');
        }
        out.push(c);
    }
    out
}

fn sentence(r: &TightReason, target: &str) -> String {
    let (count, room) = (thousands(r.count), thousands(r.room));
    match r.kind.as_str() {
        "items" => format!("with its mods it had {count} kinds of items, and Kiln {target} has room for {room}. Stacks of the others can go missing from chests and \
                            backpacks, and the next save there makes that final"),
        "templates-placed" => format!("{count} different things stand in it, and Kiln {target} can't save a world with more than {room}. What is in it now stays, but \
                                       nothing done there is kept, and the game or server can stop at its first save. Take things down before you go back, until {room} different ones or fewer are left"),
        "templates-list" => format!("with its mods it had {count} different things to build and meet, and Kiln {target} has room for {room}. What was made from the others can go missing, \
                                     and the next save there makes that final"),
        _ => format!("it needs Kiln {} or newer", r.kiln),
    }
}

/// The refusal of an install that goes back too far, in plain English for a command line; the launcher asks with its own
/// window before it comes to this (`detail`: the worlds).
pub fn refusal(target: &str, worlds: &[TightWorld]) -> Error {
    let target = crate::install::without_build(target);
    let mut text = format!("Kiln {target} has no room for {}:", if worlds.len() == 1 { "a world of this game" } else { "some worlds of this game" });
    for w in worlds {
        let name = w.name.as_deref().unwrap_or(&w.world);
        let why = match w.reasons.is_empty() {
            true => format!("it needs Kiln {} or newer", w.kiln),
            false => w.reasons.iter().map(|r| sentence(r, target)).collect::<Vec<_>>().join("; "),
        };
        text.push_str(&format!("\n  {name}: {why}."));
    }
    text.push_str("\nNothing was changed.");
    Error::new(ErrorCode::ConsentRequired, text).with_detail(serde_json::json!({ "kind": REFUSAL, "version": target, "worlds": worlds }))
}

/// Refuses the install of `target` when it goes back too far.
pub fn check(install: &GameInstall, installed: Option<&str>, target: &str) -> Result<()> {
    let worlds = going_back(install, installed, target);
    if worlds.is_empty() { Ok(()) } else { Err(refusal(target, &worlds)) }
}

#[cfg(test)]
pub(crate) mod tests {
    use super::super::voxel_envelope::tests::{build_sv2c, build_world_metadata};
    use super::super::world_mods::tests::bytes;
    use super::*;
    use crate::game::{PathMode, Platform};
    use std::path::PathBuf;

    const A: &str = "6f1c2a3b-0000-4000-8000-00000000000a";
    const B: &str = "6f1c2a3b-0000-4000-8000-00000000000b";

    struct Fx {
        root: PathBuf,
        install: GameInstall,
    }

    impl Drop for Fx {
        fn drop(&mut self) {
            super::super::set_test_save_dirs(None);
            let _ = std::fs::remove_dir_all(&self.root);
        }
    }

    fn put(path: PathBuf, data: impl AsRef<[u8]>) {
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(path, data).unwrap();
    }

    fn world(path: PathBuf, id: &str, name: &str) {
        let mut b = build_sv2c(&[("world_metadata", build_world_metadata(name, false))]);
        b[12..28].copy_from_slice(&bytes(id));
        put(path, b);
    }

    const ITEMS: &str = r#"{"format":1,"kiln":"1.1.2","reasons":[{"kind":"items","count":9310,"room":8192,"kiln":"1.1.2","seen":"2027-01-01T12:00:00Z"}]}"#;

    impl Fx {
        fn new(tag: &str, kind: GameKind) -> Self {
            let root = std::env::temp_dir().join(format!("kiln-older-{tag}-{}", std::process::id()));
            let _ = std::fs::remove_dir_all(&root);
            let server = kind == GameKind::Server;
            let install = GameInstall {
                id: "fixture".into(), kind, path: root.join("game"), exe: if server { "enshrouded_server.exe" } else { "enshrouded.exe" }.into(),
                app_id: crate::CLIENT_APP_ID, library: None, platform: Platform::Proton, prefix: None, build_id: None, exe_sha256: None,
                steam_flavor: None, path_mode: PathMode::Native, source: "manual".into(),
            };
            std::fs::create_dir_all(&install.path).unwrap();
            if !server {
                std::fs::create_dir_all(root.join("saves")).unwrap();
                super::super::set_test_save_dirs(Some(vec![SaveDir { label: "local".into(), path: root.join("saves"), steam_id: None, recursive: true }]));
            }
            Self { root, install }
        }
        fn mark(&self, id: &str, text: &str) {
            put(self.install.path.join("kiln/data/worlds").join(id).join(MARK), text);
        }
        fn names(&self, installed: Option<&str>, target: &str) -> Vec<String> {
            going_back(&self.install, installed, target).into_iter().map(|w| w.name.unwrap_or(w.world)).collect()
        }
    }

    #[test]
    fn only_a_step_back_over_the_mark_is_asked_about() {
        let f = Fx::new("step", GameKind::Client);
        world(f.root.join("saves/world0.ksd"), A, "Embervale");
        world(f.root.join("saves/world1.ksd"), B, "Small");
        let now = Some("1.1.2+20270110.abcdef0");
        assert!(f.names(now, "1.0.5").is_empty(), "no world has a mark");
        f.mark(A, ITEMS);
        assert_eq!(f.names(now, "1.0.5+20270103.1234567"), ["Embervale"], "one of two worlds");
        assert_eq!(f.names(now, "0.2.0-dev.33.47"), ["Embervale"]);
        assert_eq!(f.names(None, "1.0.5"), ["Embervale"], "no Kiln in the game now: the world is still too big");
        for same in ["1.1.2", "1.1.2+20270111.fffffff", "1.1.2+beta.1", "1.1.2-dev", "1.2.0", "1.10.0", "2.0.0", "", "nightly"] {
            assert!(f.names(now, same).is_empty(), "{same}");
        }
        assert!(f.names(Some("1.0.5"), "1.0.4").is_empty(), "went back before: asked then");
        assert!(f.names(Some("1.0.5"), "1.0.6").is_empty(), "an update of an older one is no step back");
    }

    #[test]
    fn the_worlds_come_with_their_files_and_their_numbers() {
        let f = Fx::new("facts", GameKind::Client);
        world(f.root.join("saves/world3.ksd"), A, "Embervale");
        world(f.root.join("saves/backup/world3.ksd"), A, "Embervale");
        f.mark(A, include_str!("../../../../tests/fixtures/world-needs/needs-kiln.json"));
        let worlds = going_back(&f.install, Some("1.1.2"), "1.0.5");
        assert_eq!(worlds.len(), 1);
        assert_eq!(worlds[0].files, [f.root.join("saves").join("world3.ksd").display().to_string()], "the game's own copies are no world");
        let said: Vec<_> = worlds[0].reasons.iter().map(|r| (r.kind.as_str(), r.count, r.room)).collect();
        assert_eq!(said, [("items", 9310, 8192), ("templates-placed", 8490, 8192), ("templates-list", 20000, 16384)]);
        let e = refusal("1.0.5+20270103.1234567", &worlds);
        assert_eq!(e.code, ErrorCode::ConsentRequired);
        assert!(e.message.contains("Embervale: with its mods it had 9,310 kinds of items, and Kiln 1.0.5 has room for 8,192"), "{}", e.message);
        assert!(!e.message.contains("  has") && !e.message.contains("should"), "{}", e.message);
        assert_eq!(e.detail.as_ref().unwrap()["worlds"][0]["world"], A);
    }

    #[test]
    fn a_damaged_mark_and_a_world_that_is_gone_ask_nothing() {
        let f = Fx::new("damaged", GameKind::Client);
        world(f.root.join("saves/world0.ksd"), A, "Embervale");
        for bad in ["", "{", "[]", "7", r#"{"kiln":"1.1.2"}"#, r#"{"format":1}"#, r#"{"format":1,"kiln":"soon"}"#, r#"{"format":1,"kiln":7}"#] {
            f.mark(A, bad);
            assert!(f.names(Some("1.1.2"), "1.0.5").is_empty(), "{bad}");
        }
        f.mark(A, &" ".repeat(MAX_MARK_BYTES as usize + 1));
        assert!(f.names(Some("1.1.2"), "1.0.5").is_empty());
        std::fs::remove_dir_all(f.install.path.join("kiln/data/worlds").join(A)).unwrap();
        f.mark(B, ITEMS);
        assert!(f.names(Some("1.1.2"), "1.0.5").is_empty(), "that world was deleted");
        // where the worlds are could not be looked at: what Kiln noted still counts
        super::super::set_test_save_dirs(Some(vec![SaveDir { label: "local".into(), path: f.root.join("nowhere"), steam_id: None, recursive: true }]));
        assert_eq!(f.names(Some("1.1.2"), "1.0.5"), [B]);
    }

    #[test]
    fn a_later_kilns_mark_still_counts() {
        let f = Fx::new("later", GameKind::Client);
        world(f.root.join("saves/world0.ksd"), A, "Embervale");
        f.mark(A, r#"{"format":1,"kiln":"1.4.0","reasons":[{"kind":"items","count":9000,"room":8192,"kiln":"1.1.2"},{"kind":"bases","count":70,"room":64,"kiln":"1.4.0"},{"x":1}]}"#);
        let worlds = going_back(&f.install, Some("1.4.0"), "1.2.0");
        assert_eq!(worlds[0].reasons.iter().map(|r| r.kind.as_str()).collect::<Vec<_>>(), ["bases"], "1.2.0 has room for the items");
        assert!(refusal("1.2.0", &worlds).message.contains("Embervale: it needs Kiln 1.4.0 or newer."));
        f.mark(A, r#"{"format":2,"kiln":"2.0.0","what":"ever"}"#);
        let worlds = going_back(&f.install, Some("2.0.0"), "1.4.0");
        assert!(worlds[0].reasons.is_empty());
        assert!(refusal("1.4.0", &worlds).message.contains("Embervale: it needs Kiln 2.0.0 or newer."));
    }

    #[test]
    fn a_second_step_back_asks_about_what_it_costs_itself() {
        let f = Fx::new("second", GameKind::Client);
        world(f.root.join("saves/world0.ksd"), A, "Embervale");
        f.mark(A, r#"{"format":1,"kiln":"1.4.0","reasons":[{"kind":"items","count":9000,"room":8192,"kiln":"1.1.2"},{"kind":"bases","count":70,"room":64,"kiln":"1.4.0"}]}"#);
        // went back from 1.4.0 to 1.2.0, and was asked about the bases then: the items are still whole
        let worlds = going_back(&f.install, Some("1.2.0"), "1.0.5");
        assert_eq!(worlds.len(), 1);
        assert_eq!(worlds[0].reasons.iter().map(|r| r.kind.as_str()).collect::<Vec<_>>(), ["items"]);
        assert!(going_back(&f.install, Some("1.2.0"), "1.1.2").is_empty());
        assert!(going_back(&f.install, Some("1.0.5"), "1.0.4").is_empty());
    }

    /// Another program holds it, or the cloud has it and can't bring it: that is no sign that the world was deleted.
    #[cfg(unix)]
    #[test]
    fn a_world_file_that_cannot_be_opened_is_no_deleted_world() {
        use std::os::unix::fs::PermissionsExt;
        let f = Fx::new("closed", GameKind::Client);
        let file = f.root.join("saves/world0.ksd");
        world(file.clone(), A, "Embervale");
        f.mark(A, ITEMS);
        std::fs::set_permissions(&file, std::fs::Permissions::from_mode(0o000)).unwrap();
        if std::fs::File::open(&file).is_ok() {
            eprintln!("this user opens every file: nothing to test");
            return;
        }
        assert_eq!(f.names(Some("1.1.2"), "1.0.5"), [A]);
        // one that opens and is no world hides none
        std::fs::set_permissions(&file, std::fs::Permissions::from_mode(0o644)).unwrap();
        std::fs::write(&file, b"SV2C").unwrap();
        assert!(f.names(Some("1.1.2"), "1.0.5").is_empty());
    }

    #[test]
    fn a_servers_world_is_found_where_its_settings_say() {
        let f = Fx::new("server", GameKind::Server);
        f.mark(A, ITEMS);
        world(f.install.path.join("savegame/world0.ksd"), A, "Server World");
        assert_eq!(f.names(Some("1.1.2"), "1.0.5"), ["Server World"]);
        put(f.install.path.join("enshrouded_server.json"), r#"{"saveDirectory":"./elsewhere"}"#);
        world(f.install.path.join("elsewhere/world0.ksd"), B, "Other World");
        assert!(f.names(Some("1.1.2"), "1.0.5").is_empty(), "the server plays another world now");
        f.mark(B, ITEMS);
        assert_eq!(f.names(Some("1.1.2"), "1.0.5"), ["Other World"]);
        std::fs::remove_dir_all(f.install.path.join("elsewhere")).unwrap();
        assert!(f.names(Some("1.1.2"), "1.0.5").is_empty(), "its save folder was deleted, for a new world");
        put(f.install.path.join("enshrouded_server.json"), r#"{"saveDirectory":"./unplugged/savegame"}"#);
        assert_eq!(f.names(Some("1.1.2"), "1.0.5"), [A, B], "nobody can say what is there");
        put(f.install.path.join("enshrouded_server.json"), "{");
        assert_eq!(f.names(Some("1.1.2"), "1.0.5"), [A, B], "nor here");
    }
}
