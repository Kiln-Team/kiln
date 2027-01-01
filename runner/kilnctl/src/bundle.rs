// SPDX-License-Identifier: MIT
//! `kilnctl bundle`: runtime bundles (docs/kiln/launcher/bundle.md) on kiln_manage::{bundle, install}.
use crate::util::Km;
use anyhow::{Context, Result, bail};
use kiln_manage::game::{GameInstall, GameKind};
use kiln_manage::install::{self, InstallOptions};
use kiln_manage::paths::DataDirs;
use kiln_manage::task::Progress;
use std::path::{Path, PathBuf};

/// Prints a long operation's progress: every 10 %, and the messages that are not per-file steps.
pub struct Printer {
    last: i32,
}

impl Printer {
    pub fn new() -> Self {
        Printer { last: -1 }
    }
}

impl Progress for Printer {
    fn report(&mut self, fraction: Option<f32>, message: &str) {
        let per_file = ["verified ", "staged ", "installed kiln/", "installed dinput8", "removed "].iter().any(|p| message.starts_with(p));
        let step = fraction.map(|f| (f * 10.0) as i32).unwrap_or(-1);
        if !per_file {
            println!("  {message}");
        } else if step > self.last {
            self.last = step;
            println!("  {:>3}% {message}", step * 10);
        }
    }
}

pub fn data_dirs() -> Result<DataDirs> {
    DataDirs::locate().km()
}

/// The git id and commit time of the Kiln tree (bundle names, entry times).
pub fn git_facts(source: &Path) -> Result<(String, i64)> {
    let out = std::process::Command::new("git").arg("-C").arg(source).args(["log", "-1", "--format=%h %ct", "--abbrev=7"]).output()
        .context("running git")?;
    let s = String::from_utf8_lossy(&out.stdout);
    let mut it = s.split_whitespace();
    match (it.next(), it.next().and_then(|t| t.parse().ok())) {
        (Some(h), Some(t)) if out.status.success() => Ok((h.to_string(), t)),
        _ => bail!("no git commit in {} (pass --git and --epoch)", source.display()),
    }
}

pub fn create(stage: &Path, out: &Path, git: Option<String>, epoch: Option<i64>) -> Result<i32> {
    let (g, e) = match (git, epoch) {
        (Some(g), Some(e)) => (g, e),
        (g, e) => {
            let (fg, fe) = git_facts(&kiln_manage::server::instance::compiled_source())?;
            (g.unwrap_or(fg), e.unwrap_or(fe))
        }
    };
    let zip = kiln_manage::bundle::create(stage, out, &kiln_manage::bundle::CreateOptions { source_date_epoch: e, git: g }).km()?;
    let m = kiln_manage::bundle::verify(&zip, &mut kiln_manage::task::NoProgress).km()?;
    let sha = kiln_manage::util::sha256(&zip).km()?;
    let size: u64 = m.files.iter().map(|f| f.size).sum();
    println!("bundle {} ({} files, {} unpacked, components {})", zip.display(), m.files.len(),
        crate::util::human_size(size), m.components.keys().cloned().collect::<Vec<_>>().join(", "));
    println!("sha256 {sha}");
    Ok(0)
}

/// `kilnctl bundle verify`: a bundle zip, or the folder it was unpacked to (the Nexus Mods runtime file has one), under
/// the same rules (kiln_manage::bundle::verify).
pub fn verify(bundle: &Path) -> Result<i32> {
    let m = kiln_manage::bundle::verify(bundle, &mut kiln_manage::task::NoProgress).km()?;
    // tools/release/nexus.py finds "the folder holds nothing else" in a kilnctl that takes a bundle folder (it builds the
    // Nexus runtime file, which holds the bundle as a folder, only then): keep these words
    let form = if kiln_manage::bundle::is_folder(bundle) { "the folder holds nothing else" } else { "the zip holds nothing else" };
    println!("ok: {} {} files, every size and sha256 matches kiln-runtime.json; {form}", m.version, m.files.len());
    for (name, c) in &m.components {
        let n = m.files.iter().filter(|f| &f.component == name).count();
        let sides: Vec<&str> = c.sides.iter().map(|s| if *s == kiln_manage::manifest::RunSide::Server { "server" } else { "client" }).collect();
        println!("  {name:<13} {n:>4} files  {:<14} {}{}", sides.join(","), if c.default { "default" } else { "optional" },
            c.description.as_deref().map(|d| format!("  {d}")).unwrap_or_default());
    }
    for (side, b) in [("server", &m.builds.server), ("client", &m.builds.client)] {
        for x in b {
            println!("  verified {side} build {}{}", &x.sha256[..12], x.steam_build.as_deref().map(|s| format!(" (steam build {s})")).unwrap_or_default());
        }
    }
    Ok(0)
}

/// `kilnctl bundle fits`'s exit code for a Kiln without room for one of the worlds.
pub const NO_ROOM: i32 = 3;

/// `kilnctl bundle fits` (since 1.1.2): has Kiln `version` room for the worlds of this game folder, if it went back to it?
/// Only reads. Of use to whatever brings an older kilnctl for the install (the Docker image): that one doesn't know the
/// worlds' marks, so the kilnctl that is there now is asked first.
pub fn fits(version: &str, dir: &Path) -> Result<i32> {
    let (_, worlds) = kiln_manage::saves::older_kiln::from_installed(&kiln_manage::game::inspect(dir).km()?, version);
    if worlds.is_empty() {
        println!("Going to Kiln {version} leaves nothing out of this game's worlds, as far as Kiln noted.");
        return Ok(0);
    }
    println!("{}", kiln_manage::saves::older_kiln::refusal(version, &worlds).message);
    Ok(NO_ROOM)
}

/// A game folder as an install, refusing a Steam library folder unless `real` (tests run on copies).
pub fn game_at(dir: &Path, real: bool) -> Result<GameInstall> {
    let g = kiln_manage::game::inspect(dir).km()?;
    // Check native components, including Windows paths and Steam libraries on case-insensitive volumes.
    if !real && g.path.ancestors().any(|p| p.file_name().is_some_and(|n| n.eq_ignore_ascii_case("common"))
        && p.parent().and_then(Path::file_name).is_some_and(|n| n.eq_ignore_ascii_case("steamapps"))) {
        bail!("{} is inside a Steam library (the real game): add --real to change it", g.path.display());
    }
    Ok(g)
}

pub fn print_receipt(r: &install::InstallReceipt, dir: &Path) {
    println!("installed Kiln {} into {} ({} side, install id {})", r.runtime.version, dir.display(),
        if r.side == kiln_manage::manifest::RunSide::Server { "server" } else { "client" }, r.install_id);
    println!("  components {}; {} files; receipt {}", r.runtime.components.join(", "), r.files.len(), dir.join("kiln/.install.json").display());
    let adopted = r.replaced.iter().filter(|x| x.action == install::ReplacedAction::Adopted).count();
    if adopted > 0 {
        println!("  adopted {adopted} file(s) that were already there with the bundle's bytes (uninstall leaves them)");
    }
    for x in r.replaced.iter().filter(|x| x.action != install::ReplacedAction::Adopted) {
        println!("  replaced {} ({:?}, {:?}){}{}", x.path, x.class.map(|c| format!("{c:?}").to_lowercase()).unwrap_or_default(),
            x.action, x.chain_path.as_deref().map(|c| format!(" -> chained as {c}")).unwrap_or_default(),
            x.backup.as_deref().map(|b| format!(", backup {b}")).unwrap_or_default());
    }
}

pub struct InstallArgs {
    /// The bundle: its zip, or the folder it was unpacked to.
    pub bundle: PathBuf,
    pub dir: PathBuf,
    pub components: Option<Vec<String>>,
    /// Components left out on purpose (InstallOptions::without).
    pub without: Vec<String>,
    pub switch_from_shroudforge: bool,
    /// Go back to a Kiln without room for one of the worlds (InstallOptions::older_anyway).
    pub older_anyway: bool,
    pub real: bool,
}

pub fn install_cmd(a: InstallArgs) -> Result<i32> {
    let g = game_at(&a.dir, a.real)?;
    install_into(&g, &a.bundle, a.components, a.without, a.switch_from_shroudforge, a.older_anyway)?;
    Ok(0)
}

/// Installs a bundle (its zip or the folder it was unpacked to) into `g`.
pub fn install_into(g: &GameInstall, bundle: &Path, components: Option<Vec<String>>, without: Vec<String>, sf: bool, older_anyway: bool) -> Result<install::InstallReceipt> {
    let dirs = data_dirs()?;
    println!("installing {} into {} ({})", bundle.display(), g.path.display(), if g.kind == GameKind::Server { "server" } else { "client" });
    let r = install::install(&dirs, g, bundle, &InstallOptions {
        components,
        without,
        greeneye: None,
        add: Vec::new(),  // the launcher's added parts (kiln-manage 0.2.0-dev.32.37); kilnctl adds none
        switch_from_shroudforge: sf,
        installer: Some(format!("kilnctl {}", env!("CARGO_PKG_VERSION"))),
        older_anyway,
        checked: None,
    }, &mut Printer::new())
    .map_err(install_error)?;
    print_receipt(&r, &g.path);
    for line in refresh_notes(&dirs, g) { println!("{line}"); }
    Ok(r)
}

/// An install's error in words. The refusal to go back to a Kiln without room for a world (kiln_manage::saves::older_kiln)
/// also says how to go on.
pub fn install_error(e: kiln_manage::Error) -> anyhow::Error {
    let older = e.detail.as_ref().is_some_and(|d| d["kind"] == kiln_manage::saves::older_kiln::REFUSAL);
    anyhow::Error::msg(if older { format!("{}\nMake a backup of the worlds first, then run this again with --older-anyway to go back.", e.message) } else { e.message })
}

/// Refresh for the installed runtime and report both writes and copies left in place.
fn refresh_notes(dirs: &DataDirs, g: &GameInstall) -> Vec<String> {
    let before = kiln_manage::profile::read_game_profile(&g.path).ok().flatten().map(|f| f.generation);
    let mut notes = Vec::new();
    match kiln_manage::profile::refresh_active(dirs, g) {
        Ok(Some(a)) => {
            if before != Some(a.generation) {
                notes.push(format!("  profile {} written again for this runtime (generation {})", a.profile_id, a.generation));
            }
            for line in a.kept_files.iter().chain(&a.warnings) { notes.push(format!("  note: {line}")); }
            for k in &a.retained {
                notes.push(format!("  kept {}: {}{}", k.path.display(), k.reason, if k.may_run { " (this mod may still run)" } else { "" }));
            }
        }
        Ok(None) => {}
        Err(e) => notes.push(format!("  note: the active profile was not written again for this runtime: {}", e.message)),
    }
    // what the check before Play would show for the active profile now
    let request = kiln_manage::launch::LaunchRequest { mode: kiln_manage::launch::LaunchMode::Profile, profile_id: None, skip_backup: true, unverified_build: None };
    notes.extend(kiln_manage::sfi_launch::headless_warnings(dirs, g, &request).lines().into_iter().map(|l| format!("  {l}")));
    notes
}

#[cfg(all(test, unix))]
mod tests {
    use super::*;
    use kiln_manage::{library, manifest::ModKind, profile};

    struct Tmp(PathBuf);
    impl Drop for Tmp {
        fn drop(&mut self) { let _ = std::fs::remove_dir_all(&self.0); }
    }

    #[test]
    fn going_back_too_far_names_the_option_and_nothing_else_does() {
        let plain = install_error(kiln_manage::Error::new(kiln_manage::ErrorCode::ConsentRequired, "Close the game first."));
        assert_eq!(plain.to_string(), "Close the game first.");
        let world = kiln_manage::saves::older_kiln::TightWorld { world: "w".into(), name: Some("Embervale".into()), files: vec![], kiln: "1.1.2".into(), reasons: vec![] };
        let text = install_error(kiln_manage::saves::older_kiln::refusal("1.0.5+20270103.1234567", &[world])).to_string();
        assert!(text.starts_with("Kiln 1.0.5 has no room for a world of this game:\n  Embervale: it needs Kiln 1.1.2 or newer."), "{text}");
        assert!(text.ends_with("run this again with --older-anyway to go back."), "{text}");
    }

    #[test]
    fn a_folder_says_whether_an_older_kiln_has_room_for_its_worlds() {
        let t = Tmp(std::env::temp_dir().join(format!("kilnctl-fits-{}", std::process::id())));
        let _ = std::fs::remove_dir_all(&t.0);
        let world = t.0.join("kiln/data/worlds/6f1c2a3b-0000-4000-8000-00000000000a");
        std::fs::create_dir_all(&world).unwrap();
        std::fs::write(t.0.join("enshrouded_server.exe"), b"MZ").unwrap();
        assert_eq!(fits("1.0.5", &t.0).unwrap(), 0);
        let mut save = b"SV2C".to_vec();
        save.resize(12, 0);
        save.extend([0x3b, 0x2a, 0x1c, 0x6f, 0, 0, 0, 0x40, 0x80, 0, 0, 0, 0, 0, 0, 0x0a]);
        save.resize(64, 0);
        std::fs::create_dir_all(t.0.join("savegame")).unwrap();
        std::fs::write(t.0.join("savegame/world0.ksd"), save).unwrap();
        std::fs::write(world.join(kiln_manage::saves::older_kiln::MARK),
            r#"{"format":1,"kiln":"1.1.2","reasons":[{"kind":"items","count":9310,"room":8192,"kiln":"1.1.2"}]}"#).unwrap();
        assert_eq!(fits("1.0.5", &t.0).unwrap(), NO_ROOM);
        assert_eq!(fits("1.1.2", &t.0).unwrap(), 0);
    }

    #[test]
    fn refresh_reports_retained_copies_without_claiming_an_unchanged_profile_was_written() {
        let t = Tmp(std::env::temp_dir().join(format!("kilnctl-refresh-notes-{}", std::process::id())));
        std::fs::create_dir_all(&t.0).unwrap();
        let dirs = DataDirs::at(t.0.join("data"));
        let source = t.0.join("flymode");
        std::fs::create_dir_all(&source).unwrap();
        std::fs::write(source.join("init.lua"), b"return {}").unwrap();
        let imported = library::import(&dirs, &[source], &mut kiln_manage::task::NoProgress).unwrap();
        let r = imported.imported.iter().find(|r| r.kind == ModKind::Set).unwrap();
        let game = t.0.join("game");
        std::fs::create_dir_all(game.join("kiln")).unwrap();
        std::fs::write(game.join("enshrouded.exe"), b"MZ").unwrap();
        let mut g = kiln_manage::game::inspect(&game).unwrap();
        g.path_mode = kiln_manage::game::PathMode::Copy;
        let mut p = profile::create(&dirs, "Notes", None).unwrap();
        p.mods.set.push(profile::ProfileMod { id: r.id.clone(), version: r.version.clone(), hash: r.hash.clone(), enabled: true });
        let mut p = profile::save(&dirs, &p).unwrap();
        profile::activate(&dirs, &p.id, &g).unwrap();
        let dst = game.join("shrouded_engine_tweaks/mods/flymode");
        std::fs::write(dst.join("init.lua"), b"player edit").unwrap();
        let before = std::fs::read(game.join("kiln/profile.json")).unwrap();
        let generation = profile::read_game_profile(&game).unwrap().unwrap().generation;
        let notes = refresh_notes(&dirs, &g);
        assert_eq!(std::fs::read(game.join("kiln/profile.json")).unwrap(), before);
        assert_eq!(profile::read_game_profile(&game).unwrap().unwrap().generation, generation);
        assert!(!notes.iter().any(|n| n.contains("written again")), "no profile write occurred: {notes:?}");
        assert!(notes.iter().any(|n| n.contains("kept ") && n.contains("may still run")), "retained copy still reported: {notes:?}");
        p.mods.set.clear();
        profile::save(&dirs, &p).unwrap();
        let notes = refresh_notes(&dirs, &g);
        assert!(profile::read_game_profile(&game).unwrap().unwrap().generation > generation);
        assert!(notes.iter().any(|n| n.contains("written again")), "a real write is reported: {notes:?}");
        // the mod left the profile: its copy goes, and what the player changed in it is kept aside and named
        assert!(notes.iter().any(|n| n.contains("Your version is kept in kiln/kept-mod-files/set/flymode")), "{notes:?}");
        assert!(!notes.iter().any(|n| n.contains("may still run")), "nothing is left that runs: {notes:?}");
        assert!(!dst.join("init.lua").exists(), "{notes:?}");
        assert_eq!(std::fs::read(game.join("kiln/kept-mod-files/set/flymode/init.lua.kept-1")).unwrap(), b"player edit");
    }
}

pub fn uninstall_cmd(dir: &Path, real: bool) -> Result<i32> {
    let g = game_at(dir, real)?;
    let dirs = data_dirs()?;
    let rep = install::uninstall_report(&dirs, &g, &mut Printer::new()).km()?;
    println!("uninstalled Kiln from {}: {} file(s) removed, restored {}, {} file(s) that were there before left in place; kiln/ kept",
        g.path.display(), rep.removed, if rep.restored.is_empty() { "nothing".into() } else { rep.restored.join(", ") }, rep.adopted.len());
    if !rep.kept.is_empty() {
        println!("  changed since the install, left in place: {}", rep.kept.join(", "));
    }
    Ok(0)
}
