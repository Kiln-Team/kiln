//! Files Windows did not let the game load (since 1.0.5). An Application Control policy (Smart App Control, or a rule of whoever
//! manages the PC) refuses a program file it does not trust with error 4551, and whoever wanted to load it writes that down:
//! - ShroudForge, in its own log and through Kiln's in kiln.log: `... dll=\\?\C:\...\mods\x\bin\x.dll error=Windows could not load
//!   the native DLL: An Application Control policy has blocked this file. (os error 4551)` (Windows' words are in its language);
//! - Greeneye Loader, in `greeneye/loader.log`: `x 1.0: could not load C:\...\greeneye\x\x.dll (error 4551)`;
//! - Kiln, in kiln.log and proxy.log: `kiln\x.dll failed to load (error 4551)`, `early plugin x.dll: LoadLibrary failed (4551)`, of an
//!   EMF mod `x 1.0: its DLL x.dll did not load (Windows error 4551)`; of its own core, which writes no kiln.log then, the proxy in
//!   proxy.log: `kiln-core.dll failed to load (error 4551): ...`.
//!
//! The check names the files of the last start. Nothing here changes a protection, and no step tells the player to.

use super::{Check, DoctorFinding, Fix, FixKind};
use crate::logs;
use crate::report::Level;
use std::collections::BTreeMap;
use std::path::Path;

/// How a line gives the error: a number, or what .NET makes of it.
const MARKS: [&str; 3] = ["error 4551", "failed (4551)", "0x800711c7"];
/// Files are loaded at the start of a session: a long one's kiln.log is read from further back than for the other checks.
const LOG_MAX: u64 = 16 << 20;
/// Names shown at most.
const SHOWN: usize = 12;

/// The file a line says Windows blocked: its place in the game (`/` separators), or its name alone when it is elsewhere.
fn blocked_file(line: &str, game: &Path) -> Option<String> {
    let low = line.to_ascii_lowercase();
    let at = MARKS.iter().filter_map(|m| {
        low.find(m).filter(|i| !low[i + m.len()..].starts_with(|c: char| c.is_ascii_digit()))
    }).min()?;
    let end = [".dll", ".exe"].iter().filter_map(|x| low[..at].rfind(x).map(|i| i + x.len())).max()?;
    let named = line[..end].replace('\\', "/");
    // a whole path can have spaces in it; anything else is the last word
    let path = match named.rfind(":/").filter(|i| *i > 0 && named.as_bytes()[i - 1].is_ascii_alphabetic()) {
        Some(i) => &named[i - 1..],
        None => &named[named.rfind(|c: char| c.is_whitespace() || matches!(c, '=' | '"' | '\'')).map_or(0, |i| i + 1)..],
    };
    let folder = format!("{}/", game.to_string_lossy().replace('\\', "/").trim_end_matches('/'));
    let inside = path.get(..folder.len()).is_some_and(|p| p.eq_ignore_ascii_case(&folder));
    Some(if inside { path[folder.len()..].to_string() } else { path.rsplit('/').next()?.to_string() })
}

/// kiln.log's lines since its last start.
fn last_start(text: &str) -> impl Iterator<Item = &str> {
    let starts = |line: &&str| logs::parse_line(line).is_some_and(|l| l.source == "kiln" && l.message.trim().starts_with("Kiln ") && l.message.contains(" starting"));
    let from = text.lines().enumerate().filter(|(_, l)| starts(l)).map(|(i, _)| i).last().unwrap_or(0);
    text.lines().skip(from)
}

fn read(game: &Path, rel: &str, max: u64) -> Option<(String, std::time::SystemTime)> {
    let path = super::game_file(game, rel).ok()??;
    let m = std::fs::symlink_metadata(&path).ok().filter(|m| m.is_file())?;
    Some((logs::read_path(&path, None, Some(max)).ok()?.text, m.modified().ok()?))
}

/// The files Windows blocked at the game's last start, each once, in the order the logs have them.
fn files(game: &Path) -> Vec<String> {
    let mut out: Vec<String> = Vec::new();
    let mut add = |line: &str| {
        if let Some(f) = blocked_file(line, game).filter(|f| !out.iter().any(|x| x.eq_ignore_ascii_case(f))) {
            out.push(f);
        }
    };
    for log in [crate::paths::game::PROXY_LOG, "kiln/logs/kiln.log"] {
        if let Some((text, _)) = read(game, log, LOG_MAX) {
            last_start(&text).for_each(&mut add);
        }
    }
    // The loaders' own logs: only what they wrote since that start. Greeneye Loader begins its log anew each time, its lines have
    // no date; ShroudForge's goes on for weeks, its lines have one.
    let boot: Option<crate::state::BootJson> = crate::util::read_json(&game.join(crate::paths::game::BOOT_JSON)).ok().flatten();
    if let Some(since) = boot.as_ref().and_then(crate::report::boot_start_ms).map(|ms| ms / 1000 - 5) {
        if let Some((text, written)) = read(game, "greeneye/loader.log", crate::report::GREENEYE_LOG_MAX)
            && written.duration_since(std::time::UNIX_EPOCH).is_ok_and(|d| d.as_secs() as i64 >= since)
        {
            text.lines().for_each(&mut add);
        }
        if let Some((text, _)) = read(game, "shroudforge/logs/shroudforge-client.log", crate::report::KILN_LOG_MAX) {
            text.lines().filter(|l| crate::report::sf_line_time(l).is_some_and(|t| t >= since)).for_each(&mut add);
        }
    }
    out
}

fn finding(files: &[String]) -> DoctorFinding {
    let mut names = files.iter().take(SHOWN).cloned().collect::<Vec<_>>().join(", ");
    if files.len() > SHOWN {
        names.push_str(", ...");
    }
    let steps = [
        "See if there is a newer version of the mod the file belongs to, and update it.",
        "If Windows blocks that one too, tell the mod's author the file's name. If it is one of Kiln's own files, send us a support report from Kiln.",
        "If somebody else looks after this PC, ask them about it.",
    ];
    DoctorFinding {
        id: "windows-blocked".into(),
        check: Check::WindowsBlocked,
        level: Level::Problem,
        title: "Windows blocked a file of a mod or of Kiln".into(),
        text: format!("At the last start Windows did not let the game load this: {names}. Windows' app control stops files it does not trust. What depends on this did not run."),
        args: BTreeMap::from([("files".to_string(), names)]),
        fix: Some(Fix {
            kind: FixKind::Advice,
            action: None,
            changes: Vec::new(),
            lines: Vec::new(),
            undo: false,
            game_closed: false,
            version: None,
            page: None,
            steps: steps.iter().map(|s| s.to_string()).collect(),
            token: String::new(),
            blocked: None,
        }),
        fingerprint: None,
    }
}

/// Reads the last start's logs (read-only).
pub(crate) fn check(game: &Path) -> Option<DoctorFinding> {
    let files = files(game);
    (!files.is_empty()).then(|| finding(&files))
}

/// The support report's finding, with Windows' number for who reads it.
pub(crate) fn report_finding(game: &Path) -> Option<crate::report::Finding> {
    let f = check(game)?;
    Some(crate::report::Finding { id: f.id, level: f.level, text: format!("{} (Windows error 4551, an Application Control policy.)", f.text) })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn each_loaders_line_names_its_file() {
        let game = Path::new("D:\\Steam Games (x86)\\Enshrouded");
        for (line, want) in [
            (r"[E 2026-01-05 10:00:01,140 UTC] [dll_manager] Native DLL could not be initialized status_id=dll:my-mod:bin/my.dll dll=\\?\D:\Steam Games (x86)\Enshrouded\mods\my-mod\bin\my.dll error=Windows could not load the native DLL: An Application Control policy has blocked this file. (os error 4551)", "mods/my-mod/bin/my.dll"),
            (r"[10:00:01.639] My Mod 1.0.1: could not load d:\steam games (x86)\enshrouded\greeneye\my-mod\my-mod.dll (error 4551)", "greeneye/my-mod/my-mod.dll"),
            (r"[W 10:00:01.143] [kiln] late: kiln\x.dll failed to load (error 4551)", "x.dll"),
            (r"[E 10:00:01.143] [kiln] early plugin kiln-x.dll: LoadLibrary failed (4551)", "kiln-x.dll"),
            (r"[E 10:00:01.143] [emf:my-mod] my-mod 1.0.1: its DLL harvest.dll did not load (Windows error 4551)", "harvest.dll"),
            (r"chain: chain.ini [chain]: ..\helper.dll failed to load (error 4551)", "helper.dll"),
            (r"kiln-core.dll failed to load (error 4551): Kiln does not run in this start", "kiln-core.dll"),
            (r"Could not load file or assembly 'C:\Users\Somebody\lib.dll'. Richtlinie. (0x800711C7)", "lib.dll"),
        ] {
            assert_eq!(blocked_file(line, game).as_deref(), Some(want), "{line}");
        }
        for line in [
            r"[W 10:00:01.143] [kiln] late: kiln\x.dll failed to load (error 126)",
            r"[W 10:00:01.143] [kiln] late: kiln\x.dll failed to load (error 45510)",
            r"[I 10:00:01.143] [mod:x] took 4551 ms for x.dll",
            r"its DLL did not load (Windows error 4551)", // (an EMF mod's before 1.0.5)
            r"[I 10:00:01.143] [mod:x] x.dll: 12 tables (4551)",
        ] {
            assert_eq!(blocked_file(line, game), None, "{line}");
        }
    }

    /// Only the last start counts, in each log; each file once; and no step touches the protection.
    #[test]
    fn the_last_starts_files_are_named_once() {
        struct Tmp(std::path::PathBuf);
        impl Drop for Tmp {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let t = Tmp(std::env::temp_dir().join(format!("km-windows-blocked-{}", std::process::id())));
        let game = t.0.as_path();
        let put = |rel: &str, text: &str| {
            let p = game.join(rel);
            std::fs::create_dir_all(p.parent().unwrap()).unwrap();
            std::fs::write(p, text).unwrap();
        };
        put("kiln/logs/kiln.log", concat!(
            "[I 09:00:00.000] [kiln] Kiln 1.0.5 starting\n",
            "[W 09:00:01.000] [kiln] late: old.dll failed to load (error 4551)\n",
            "[I 10:00:00.000] [kiln] Kiln 1.0.5 starting\n",
            "[E 10:00:01.000] [early:kiln-shroudforge.dll] [sf] dll=C:\\Else\\harvest.dll error=x (os error 4551)\n"));
        assert_eq!(files(game), ["harvest.dll"]);

        put("kiln/state/boot.json", r#"{"format":2,"kiln":"1.0.5","pid":7,"started":"2026-01-05T10:00:00Z",
            "written":"2026-01-05T10:00:20Z","side":"client","hooks":true,"profile":{"mode":"active","id":"p1"}}"#);
        put("shroudforge/logs/shroudforge-client.log", concat!(
            "[E 2026-01-04 10:00:01,140 UTC] [dll_manager] dll=C:\\Else\\yesterday.dll error=x (os error 4551)\n",
            "[E 2026-01-05 10:00:01,140 UTC] [dll_manager] dll=C:\\Else\\Harvest.dll error=x (os error 4551)\n",
            "[E 2026-01-05 10:00:02,140 UTC] [dll_manager] dll=C:\\Else\\second.dll error=x (os error 4551)\n"));
        put("greeneye/loader.log", "[10:00:01.639] My Mod 1.0.1: could not load C:\\Else\\third.dll (error 4551)\n");
        assert_eq!(files(game), ["harvest.dll", "third.dll", "second.dll"]);

        // (a loader.log of an earlier start: Greeneye Loader was taken out since)
        let day_before = std::time::UNIX_EPOCH + std::time::Duration::from_secs(1_767_398_400);
        std::fs::File::options().write(true).open(game.join("greeneye/loader.log")).unwrap().set_modified(day_before).unwrap();
        assert_eq!(files(game), ["harvest.dll", "second.dll"]);

        let f = check(game).unwrap();
        assert_eq!((f.id.as_str(), f.level, f.args["files"].as_str()), ("windows-blocked", Level::Problem, "harvest.dll, second.dll"));
        let words = format!("{} {}", f.text, f.fix.unwrap().steps.join(" ")).to_lowercase();
        assert!(!["turn off", "switch off", "disable", "exception"].iter().any(|w| words.contains(w)), "{words}");
        assert!(report_finding(game).unwrap().text.contains("harvest.dll, second.dll"));
    }
}
