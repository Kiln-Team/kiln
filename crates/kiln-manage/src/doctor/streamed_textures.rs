//! Mods' textures over the game's limit of streamed textures (kiln#536). The game holds 16,383 of them and stops at start with
//! "too many streamed textures" when there are more. kiln.assets then shows a plain texture of the game's in place of the
//! surplus ones of mods (native/services/assets/stream_limit.h) and warns once, or warns that it could not.
//!
//! This check reads those lines of the latest boot in `kiln/logs/kiln.log`:
//! - `streamed textures: 200 more than the game's 16,383 (16,583 in all). So that the game can start, 200 textures of mods
//!   show a plain one of the game's instead: a.big 200 of 1,000. To get them all back, ...`
//! - `streamed textures: 20 more than the game's 16,383 (16,403 in all) and Kiln ..., so the game stops at start with ...`
//! - `streamed textures: 16,583 of 16,383, 200 over; game or unknown 15,233, a.big 1,000, b.middle 300` (what fills it)
//!
//! Only switching mods off gets the textures back, so the steps say that, and that a world loaded without a mod loses the
//! items it added.

use super::{Check, DoctorFinding, Fix, FixKind};
use crate::logs;
use crate::report::Level;
use std::collections::BTreeMap;
use std::path::Path;

const SOURCE: &str = "service:kiln-assets.dll";
const PREFIX: &str = "streamed textures: ";

/// What the latest boot said.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Over {
    /// How many textures more than the game holds: `200`.
    pub over: String,
    /// The game stopped: Kiln could not leave enough of them out.
    pub stops: bool,
    /// Started: what each mod lost of what it brought, `a.big 200/1,000`. Stopped: the mods with the most textures,
    /// `a.big 1,000, b.middle 300`. Ten at most, then `, and 2 more mods`: the launcher says that end, and the numbers, in the
    /// player's language (launcher/src/pages/doctor/words.ts). Empty when the log does not say.
    pub mods: String,
}

/// The lines of the latest boot in kiln.log's `text`.
pub fn parse(text: &str) -> Option<Over> {
    let (mut over, mut biggest) = (None, String::new());
    for line in text.lines() {
        let Some(parsed) = logs::parse_line(line) else { continue };
        let body = parsed.message.trim();
        if parsed.source == "kiln" && body.starts_with("Kiln ") && body.contains(" starting") {
            (over, biggest) = (None, String::new());
            continue;
        }
        if parsed.source != SOURCE {
            continue;
        }
        let Some(body) = body.strip_prefix(PREFIX) else { continue };
        if let Some((count, rest)) = body.split_once(" more than the game's ") {
            let lost = rest
                .split_once(" of the game's instead: ")
                .and_then(|(_, list)| list.split_once(". To get them all back"))
                .map(|(list, _)| list.replace(" of ", "/"));
            let stops = lost.is_none() && rest.contains("so the game stops at start");
            if stops || lost.is_some() {
                over = Some(Over { over: count.into(), stops, mods: lost.unwrap_or_default() });
            }
        } else if let Some((_, rest)) = body.split_once("; game or unknown ") {
            biggest = rest.split_once(", ").map(|(_, mods)| mods.to_string()).unwrap_or_default();
        }
    }
    over.map(|mut o| {
        if o.stops {
            o.mods = biggest;
        }
        o
    })
}

pub fn findings_from(found: &Over) -> DoctorFinding {
    let (level, title, mut text, steps): (Level, &str, String, &[&str]) = if found.stops {
        (
            Level::Problem,
            "The game stops at start: too many textures",
            format!("Your mods bring more textures than the game can hold ({} too many), and Kiln could not make room for them.", found.over),
            &[
                "Switch off some mods with many textures, then start the game again.",
                "A world loaded without a mod loses the items that mod added, so make a copy of your world first.",
            ],
        )
    } else {
        (
            Level::Warning,
            "Some mod textures show as plain ones: the game holds no more",
            format!(
                "Your mods bring more textures than the game can hold ({} too many). So that the game can start, Kiln shows plain textures of the game's in their place.",
                found.over
            ),
            &[
                "To get the textures back, switch off some mods with many textures.",
                "A world loaded without a mod loses the items that mod added, so make a copy of your world first.",
            ],
        )
    };
    let mut args = BTreeMap::new();
    args.insert("reason".to_string(), if found.stops { "stops" } else { "plain" }.to_string());
    args.insert("over".to_string(), found.over.clone());
    if !found.mods.is_empty() {
        let label = if found.stops { "Mods with the most textures" } else { "Textures replaced, of each mod's total" };
        text.push_str(&format!(" {label}: {}.", found.mods));
        args.insert("mods".to_string(), found.mods.clone());
    }
    DoctorFinding {
        id: "streamed-textures-over".into(),
        check: Check::StreamedTextures,
        level,
        title: title.into(),
        text,
        args,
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

/// Runs the check against the bounded tail of `<game>/kiln/logs/kiln.log` (read-only).
pub(crate) fn check(game: &Path) -> Option<DoctorFinding> {
    let path = super::game_file(game, "kiln/logs/kiln.log").ok()??;
    if !std::fs::symlink_metadata(&path).is_ok_and(|m| m.is_file()) {
        return None;
    }
    parse(&logs::read_path(&path, None, Some(crate::report::KILN_LOG_MAX)).ok()?.text).map(|f| findings_from(&f))
}

/// The support report's finding (a server owner's report to HQ included).
pub(crate) fn report_finding(text: &str) -> Option<crate::report::Finding> {
    let found = findings_from(&parse(text)?);
    Some(crate::report::Finding { id: found.id, level: found.level, text: found.text })
}

#[cfg(test)]
mod tests {
    use super::*;

    // The lines kiln.assets writes: its own test (native/services/assets/tests/test_stream_limit.cpp) compares with this very
    // file, so neither side's words can change alone. Started with plain textures, stopped, and what fills the table.
    const LINES: &str = include_str!("../../../../native/services/assets/tests/stream_limit_warnings.txt");
    fn line(i: usize) -> &'static str {
        LINES.lines().nth(i).unwrap()
    }

    fn boot(lines: &[&str]) -> String {
        let mut log = "[I 12:00:00.100] [kiln] Kiln 1.0.5 starting (pid 42)\n".to_string();
        for l in lines {
            log.push_str(&format!("[W 12:00:09.000] [service:kiln-assets.dll] {l}\n"));
        }
        log
    }

    #[test]
    fn a_start_with_plain_textures_is_a_warning_that_names_the_mods() {
        let over = parse(&boot(&[line(2), line(0)])).unwrap();
        assert_eq!(over, Over { over: "200".into(), stops: false, mods: "a.big 200/1,000".into() });
        let f = findings_from(&over);
        assert_eq!((f.id.as_str(), f.check, f.level), ("streamed-textures-over", Check::StreamedTextures, Level::Warning));
        assert!(f.text.contains("(200 too many)") && f.text.contains("a.big 200/1,000."), "{}", f.text);
        assert_eq!(f.fix.unwrap().steps.len(), 2);
    }

    #[test]
    fn a_stop_is_a_problem_with_the_biggest_mods() {
        let over = parse(&boot(&[line(2), line(1)])).unwrap();
        assert_eq!(over, Over { over: "20".into(), stops: true, mods: "a.big 1,000, b.middle 300, c.small 50".into() });
        let f = findings_from(&over);
        assert_eq!(f.level, Level::Problem);
        assert!(f.text.contains("c.small 50."), "{}", f.text);
        assert_eq!(parse(&boot(&[line(1)])).unwrap().mods, "");
        // The other reasons the game's stop can have (stream_limit.h) read the same.
        for why in ["Kiln can leave out only 10 of them (only textures that mods added)", "Kiln cannot leave out that many", "Kiln cannot leave any out on this game build"] {
            let other = line(1).replace("Kiln knows of none that it can leave out (only textures that mods added)", why);
            assert!(other.contains(why) && parse(&boot(&[&other])).unwrap().stops, "{other}");
        }
    }

    #[test]
    fn a_list_of_more_than_ten_mods_keeps_its_end() {
        let started = line(0).replace("a.big 200 of 1,000.", "a.big 200 of 1,000, b.two 3 of 4, and 2 more mods.");
        assert_eq!(parse(&boot(&[&started])).unwrap().mods, "a.big 200/1,000, b.two 3/4, and 2 more mods");
    }

    #[test]
    fn only_the_latest_boot_and_only_kiln_assets_lines_count() {
        assert_eq!(parse(&format!("{}{}", boot(&[line(0)]), boot(&[]))), None);
        assert_eq!(parse(&boot(&[line(2)])), None); // near or over without the warning says nothing
        let spoof = boot(&[]) + &format!("[W 12:00:09.000] [mod:fx] {}\n", line(0));
        assert_eq!(parse(&spoof), None);
        assert!(report_finding(&boot(&[line(0)])).unwrap().text.contains("a.big"));
        assert!(report_finding(&boot(&[])).is_none());
    }
}
