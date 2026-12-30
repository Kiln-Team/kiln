// SPDX-License-Identifier: MIT
//! Offline reader and formatter for `<game>/kiln/state/limits.json` (DESIGN.md, "Room, refusal and support").
//!
//! Shared by `kiln limits [--game DIR] [--json]` and `report.rs` (`limits.txt`) so both show the exact same
//! deterministic lines, boot pairing, staleness check, finished-run label and sanitized contributor summaries.
//! Strictly offline: never launches, attaches to, or writes into a game folder.

use crate::manifest::RunSide;
use crate::state::BootJson;
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::fmt::Write as _;
use std::io::Read;
use std::path::{Path, PathBuf};

/// Bounded read cap for `kiln/state/limits.json` (matches `state::read_capabilities_for`).
pub const LIMITS_JSON_MAX: u64 = 4 * 1024 * 1024;
/// Maximum contributor entries shown inline per limit line (totals are preserved when shortened).
pub const MAX_CONTRIBUTORS_SHOWN: usize = 16;
/// Maximum display length of any contributor name after sanitization.
pub const MAX_CONTRIBUTOR_NAME: usize = 64;
/// Maximum display length of any free-form phase/reason string after sanitization.
pub const MAX_TEXT_LEN: usize = 160;

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct LimitExeInfo {
    #[serde(default)]
    pub sha256: Option<String>,
    #[serde(default)]
    pub verified: Option<bool>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct LimitContributor {
    pub name: String,
    pub quantity: u64,
    #[serde(default, skip_serializing_if = "is_false")]
    pub external: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct LimitEntry {
    pub key: String,
    #[serde(default)]
    pub display_name: String,
    #[serde(default)]
    pub owner: String,
    #[serde(default)]
    pub unit: String,
    #[serde(default)]
    pub scope: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub world: Option<String>,
    #[serde(default)]
    pub generation: u32,
    #[serde(default)]
    pub instance: u32,
    #[serde(default)]
    pub ended: bool,
    #[serde(default)]
    pub revision: u64,
    pub readiness: String,
    #[serde(default)]
    pub expanded: bool,
    #[serde(default)]
    pub peak_only: bool,
    #[serde(default)]
    pub unknown_usage: bool,
    #[serde(default)]
    pub stock_capacity: u64,
    pub effective_capacity: u64,
    pub game_used: u64,
    pub kiln_used: u64,
    pub reserved: u64,
    #[serde(default)]
    pub room: Option<u64>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub peak_used: Option<u64>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub requested_add: Option<u64>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub phase: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub reason: Option<String>,
    #[serde(default)]
    pub contributors: Vec<LimitContributor>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub total_contributors: Option<usize>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub omitted_contributors: Option<usize>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub omitted_quantity: Option<u64>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct LimitRefusal {
    pub key: String,
    #[serde(default)]
    pub owner: String,
    #[serde(default)]
    pub scope: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub world: Option<String>,
    #[serde(default)]
    pub generation: u32,
    #[serde(default)]
    pub instance: u32,
    #[serde(default)]
    pub code: String,
    #[serde(default)]
    pub reason: String,
    #[serde(default)]
    pub requested_add: u64,
    #[serde(default = "one_u64")]
    pub occurrences: u64,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub contributors: Vec<LimitContributor>,
}

/// `kiln/state/limits.json`, format 1.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct LimitsJson {
    pub format: u32,
    pub kiln: String,
    pub pid: u32,
    pub written: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub boot_id: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub boot_started: Option<String>,
    pub side: RunSide,
    #[serde(default)]
    pub exe: Option<LimitExeInfo>,
    #[serde(default)]
    pub hooks: bool,
    pub closed: bool,
    #[serde(default)]
    pub revision: u64,
    pub limits: Vec<LimitEntry>,
    pub refusals: Vec<LimitRefusal>,
    #[serde(default)]
    pub omitted_limits: usize,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum SnapshotStatus {
    /// Snapshot parsed and matches the recorded boot.
    Current,
    /// Snapshot parsed cleanly, but belongs to a different/older boot than `kiln/state/boot.json`.
    Stale,
    /// `kiln/state/limits.json` does not exist.
    Missing,
    /// `kiln/state/limits.json` could not be read, exceeded size bounds, was truncated/malformed, or had an unsupported format.
    Malformed,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum RunState {
    /// Snapshot is open (`closed: false`) and the game process is currently running.
    Running,
    /// Snapshot was closed cleanly (`closed: true`) or the game process is no longer running.
    Finished,
    /// Run liveness could not be determined (e.g. missing/malformed file or no process check).
    Unknown,
}

/// Complete offline inspection result for `<game>/kiln/state/limits.json`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct LimitsReport {
    #[serde(skip)]
    pub path: PathBuf,
    pub status: SnapshotStatus,
    pub run_state: RunState,
    pub boot_paired: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub message: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub snapshot: Option<LimitsJson>,
}

impl LimitsReport {
    /// True when the file exists, parses cleanly, and matches the current `boot.json`.
    pub fn is_ok(&self) -> bool {
        self.status == SnapshotStatus::Current
    }

    /// True when the file exists on disk (even if stale or malformed).
    pub fn exists(&self) -> bool {
        self.status != SnapshotStatus::Missing
    }
}

fn is_false(b: &bool) -> bool {
    !*b
}

fn one_u64() -> u64 {
    1
}

/// Offline inspection of `<game_dir>/kiln/state/limits.json`, checking `boot.json` and whether the game runs.
pub fn inspect(game_dir: &Path) -> LimitsReport {
    let boot = crate::report::read_plain_bounded(
        &game_dir.join(crate::paths::game::BOOT_JSON),
        crate::report::BOOT_JSON_MAX,
    )
    .and_then(|bytes| serde_json::from_slice(&bytes).ok());
    let running = detect_running(game_dir, boot.as_ref());
    inspect_with(game_dir, boot.as_ref(), running)
}

/// Offline inspection with caller-supplied `boot.json` and `running` state (used by `report.rs` and tests).
pub fn inspect_with(game_dir: &Path, boot: Option<&BootJson>, running: Option<bool>) -> LimitsReport {
    let path = game_dir.join(crate::paths::game::LIMITS_JSON);
    let meta = match std::fs::symlink_metadata(&path) {
        Ok(m) => m,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            return LimitsReport {
                path,
                status: SnapshotStatus::Missing,
                run_state: RunState::Unknown,
                boot_paired: false,
                message: Some("no kiln/state/limits.json found (start the game with Kiln first)".into()),
                snapshot: None,
            };
        }
        Err(e) => {
            return LimitsReport {
                path,
                status: SnapshotStatus::Malformed,
                run_state: RunState::Unknown,
                boot_paired: false,
                message: Some(format!("could not stat kiln/state/limits.json: {e}")),
                snapshot: None,
            };
        }
    };
    if !meta.file_type().is_file() {
        return LimitsReport {
            path,
            status: SnapshotStatus::Malformed,
            run_state: RunState::Unknown,
            boot_paired: false,
            message: Some("kiln/state/limits.json is not a regular file".into()),
            snapshot: None,
        };
    }

    let mut bytes = Vec::new();
    let read_res = std::fs::File::open(&path)
        .and_then(|f| f.take(LIMITS_JSON_MAX + 1).read_to_end(&mut bytes));
    if let Err(e) = read_res {
        return LimitsReport {
            path,
            status: SnapshotStatus::Malformed,
            run_state: RunState::Unknown,
            boot_paired: false,
            message: Some(format!("could not read kiln/state/limits.json: {e}")),
            snapshot: None,
        };
    }
    if bytes.len() as u64 > LIMITS_JSON_MAX {
        return LimitsReport {
            path,
            status: SnapshotStatus::Malformed,
            run_state: RunState::Unknown,
            boot_paired: false,
            message: Some(format!("kiln/state/limits.json exceeds {} bytes", LIMITS_JSON_MAX)),
            snapshot: None,
        };
    }
    if bytes.is_empty() {
        return LimitsReport {
            path,
            status: SnapshotStatus::Malformed,
            run_state: RunState::Unknown,
            boot_paired: false,
            message: Some("kiln/state/limits.json is empty (partial or interrupted write)".into()),
            snapshot: None,
        };
    }

    let mut doc: LimitsJson = match serde_json::from_slice(&bytes) {
        Ok(v) => v,
        Err(_) => {
            return LimitsReport {
                path,
                status: SnapshotStatus::Malformed,
                run_state: RunState::Unknown,
                boot_paired: false,
                message: Some("kiln/state/limits.json is partial or malformed".into()),
                snapshot: None,
            };
        }
    };

    if doc.format != 1 {
        return LimitsReport {
            path,
            status: SnapshotStatus::Malformed,
            run_state: RunState::Unknown,
            boot_paired: false,
            message: Some(format!("kiln/state/limits.json has unsupported format {}", doc.format)),
            snapshot: None,
        };
    }
    if !validate_rows(&doc) {
        return LimitsReport {
            path,
            status: SnapshotStatus::Malformed,
            run_state: RunState::Unknown,
            boot_paired: false,
            message: Some("kiln/state/limits.json contains invalid or inconsistent counts, names or scopes".into()),
            snapshot: None,
        };
    }

    let (status, boot_paired, message) = match boot {
        Some(b) => match check_boot_pair(&doc, b) {
            Ok(()) => (SnapshotStatus::Current, true, None),
            Err(why) => (SnapshotStatus::Stale, false, Some(why)),
        },
        None => (
            SnapshotStatus::Stale,
            false,
            Some("stale: boot.json is missing or unreadable, so Kiln cannot confirm the run".into()),
        ),
    };

    let run_state = if status == SnapshotStatus::Stale || doc.closed {
        RunState::Finished
    } else {
        match running {
            Some(true) => RunState::Running,
            Some(false) => RunState::Finished,
            None => RunState::Unknown,
        }
    };

    if boot_paired {
        sanitize_snapshot(&mut doc);
        sort_entries(&mut doc);
    }
    LimitsReport {
        path,
        status,
        run_state,
        boot_paired,
        message,
        snapshot: boot_paired.then_some(doc),
    }
}

fn detect_running(game_dir: &Path, boot: Option<&BootJson>) -> Option<bool> {
    let exe_name = boot
        .and_then(|b| b.exe.as_ref())
        .and_then(|e| e.name.as_deref())
        .filter(|n| !n.is_empty())
        .map(str::to_string)
        .or_else(|| {
            if game_dir.join("enshrouded_server.exe").is_file() {
                Some("enshrouded_server.exe".into())
            } else if game_dir.join("enshrouded.exe").is_file() {
                Some("enshrouded.exe".into())
            } else {
                None
            }
        })?;
    let found = crate::proc::find_exe(game_dir, &exe_name).ok()?;
    Some(found.is_some())
}

fn valid_boot_id(id: &str) -> bool {
    id.len() == 32 && id.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

fn check_boot_pair(doc: &LimitsJson, boot: &BootJson) -> std::result::Result<(), String> {
    if boot.format != 1 {
        return Err(format!("boot.json has unsupported format {}", boot.format));
    }
    if doc.pid == 0 || doc.pid != boot.pid {
        return Err(format!("stale: limits.json is from pid {}, current boot.json is pid {}", doc.pid, boot.pid));
    }
    if doc.side != boot.side {
        return Err("stale: limits.json and boot.json are from different sides".into());
    }
    if doc.kiln.is_empty() || doc.kiln != boot.kiln {
        return Err("stale: limits.json is from a different Kiln version".into());
    }
    let Some(id) = boot.boot_id.as_deref().filter(|id| valid_boot_id(id)) else {
        return Err("stale: boot.json has no usable run ID".into());
    };
    if doc.boot_id.as_deref() != Some(id) || boot.boot_started != doc.boot_started {
        return Err("stale: limits.json and boot.json are from different runs".into());
    }
    let matched = boot.exe.as_ref().zip(doc.exe.as_ref()).is_some_and(|(b, l)| {
        b.verified.is_some() && b.verified == l.verified &&
            b.sha256.as_deref().zip(l.sha256.as_deref()).is_some_and(|(a, b)| {
                a.len() == 64 && a.bytes().all(|c| c.is_ascii_hexdigit()) && a.eq_ignore_ascii_case(b)
            })
    });
    if !matched {
        return Err("stale: Kiln could not match the game build in limits.json to boot.json".into());
    }
    Ok(())
}

fn validate_rows(doc: &LimitsJson) -> bool {
    let valid = |key: &str, scope: &str, world: Option<&str>| {
        key.len() <= 96 && key.contains('.') && key.split('.').all(|part| !part.is_empty()) &&
            key.bytes().all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || matches!(c, b'.' | b'_')) &&
            matches!(scope, "process" | "world" | "instance") &&
            matches!(world, None | Some("server" | "client"))
    };
    let mut seen = BTreeSet::new();
    doc.refusals.len() <= 256 &&
        doc.refusals.iter().all(|r| valid(&r.key, &r.scope, r.world.as_deref())) &&
        doc.limits.iter().all(|e| {
            if !valid(&e.key, &e.scope, e.world.as_deref()) ||
                !seen.insert((&e.key, &e.scope, &e.world, e.instance, e.generation)) {
                return false;
            }
            match e.readiness.as_str() {
                "ready" if !e.ended && !e.unknown_usage && !e.peak_only => {
                    let room = e.effective_capacity.checked_sub(e.game_used)
                        .and_then(|v| v.checked_sub(e.kiln_used))
                        .and_then(|v| v.checked_sub(e.reserved));
                    room.is_some() && room == e.room
                }
                "not_ready" | "no_world" | "world_ended" | "unknown_external" |
                "accounting_mismatch" | "not_found" => e.room.is_none(),
                _ => false,
            }
        })
}

fn sanitize_snapshot(doc: &mut LimitsJson) {
    let clean = |s: &mut String, max| *s = sanitize_display(s, max);
    clean(&mut doc.kiln, 40);
    clean(&mut doc.written, 40);
    if let Some(start) = &mut doc.boot_started {
        clean(start, 40);
    }
    for e in &mut doc.limits {
        clean(&mut e.display_name, 96);
        clean(&mut e.owner, 64);
        clean(&mut e.unit, 24);
        for s in e.phase.iter_mut().chain(e.reason.iter_mut()) {
            clean(s, MAX_TEXT_LEN);
        }
        for c in &mut e.contributors {
            clean(&mut c.name, MAX_CONTRIBUTOR_NAME);
        }
        if e.contributors.len() > MAX_CONTRIBUTORS_SHOWN {
            let excess = e.contributors.len() - MAX_CONTRIBUTORS_SHOWN;
            let omitted = e.omitted_contributors.unwrap_or(0).saturating_add(excess);
            e.omitted_contributors = Some(omitted);
            e.total_contributors = Some(omitted.saturating_add(MAX_CONTRIBUTORS_SHOWN));
            e.omitted_quantity = Some(e.contributors.drain(MAX_CONTRIBUTORS_SHOWN..)
                .fold(e.omitted_quantity.unwrap_or(0), |n, c| n.saturating_add(c.quantity)));
        }
    }
    for r in &mut doc.refusals {
        clean(&mut r.owner, 64);
        clean(&mut r.code, 48);
        clean(&mut r.reason, MAX_TEXT_LEN);
        r.contributors.truncate(4);
        for c in &mut r.contributors {
            clean(&mut c.name, MAX_CONTRIBUTOR_NAME);
        }
    }
}

/// Deterministic sorting: refusals first, then pressure (room == 0, >= 80% full, or mismatch),
/// then key, world, instance and generation.
fn sort_entries(doc: &mut LimitsJson) {
    let refusal_keys: BTreeSet<(String, Option<String>, u32, u32)> = doc
        .refusals
        .iter()
        .map(|r| (r.key.clone(), r.world.clone(), r.instance, r.generation))
        .collect();
    let refusal_key_only: BTreeSet<String> = doc.refusals.iter().map(|r| r.key.clone()).collect();

    let rank = |e: &LimitEntry| -> u8 {
        if refusal_keys.contains(&(e.key.clone(), e.world.clone(), e.instance, e.generation))
            || (e.instance == 0 && e.world.is_none() && refusal_key_only.contains(&e.key))
        {
            return 0;
        }
        if is_under_pressure(e) {
            return 1;
        }
        2
    };

    doc.limits.sort_by(|a, b| {
        rank(a)
            .cmp(&rank(b))
            .then_with(|| a.key.cmp(&b.key))
            .then_with(|| world_order(a.world.as_deref()).cmp(&world_order(b.world.as_deref())))
            .then_with(|| a.instance.cmp(&b.instance))
            .then_with(|| a.generation.cmp(&b.generation))
    });

    doc.refusals.sort_by(|a, b| {
        a.key
            .cmp(&b.key)
            .then_with(|| world_order(a.world.as_deref()).cmp(&world_order(b.world.as_deref())))
            .then_with(|| a.instance.cmp(&b.instance))
            .then_with(|| a.generation.cmp(&b.generation))
            .then_with(|| a.code.cmp(&b.code))
    });
}

fn world_order(w: Option<&str>) -> u8 {
    match w {
        None => 0,
        Some("server") => 1,
        Some("client") => 2,
        Some(_) => 3,
    }
}

fn total_used(e: &LimitEntry) -> u64 {
    e.game_used.saturating_add(e.kiln_used).saturating_add(e.reserved)
}

fn is_under_pressure(e: &LimitEntry) -> bool {
    if e.readiness == "accounting_mismatch" {
        return true;
    }
    if e.ended || e.unknown_usage || e.peak_only || e.readiness == "not_ready" || e.readiness == "world_ended" {
        return false;
    }
    if e.room == Some(0) {
        return true;
    }
    if e.effective_capacity > 0 {
        let used = u128::from(total_used(e));
        let cap = u128::from(e.effective_capacity);
        return used.saturating_mul(5) >= cap.saturating_mul(4);
    }
    false
}

/// Sanitizes untrusted display names and messages so terminal escapes, control characters,
/// bidi overrides, newlines and raw filesystem paths never leak into CLI output or support reports.
pub fn sanitize_display(raw: &str, max_chars: usize) -> String {
    let trimmed = raw.trim();
    // Redact the whole field, including any path prefix, quoted user name or account ID.
    if trimmed.contains(['/', '\\']) || trimmed.contains("Player '") || trimmed.contains("players: ") ||
        trimmed.split(|c: char| !c.is_ascii_digit()).any(|part| part.len() >= 17) {
        return "<redacted>".into();
    }
    let mut out = String::new();
    let mut prev_space = false;
    let mut chars = 0usize;
    let mut in_ansi = false;
    for c in trimmed.chars() {
        if c == '\x1b' {
            in_ansi = true;
            continue;
        }
        if in_ansi {
            if c.is_ascii_alphabetic() {
                in_ansi = false;
            }
            continue;
        }
        if c.is_control() || c == '\u{7f}' || ('\u{80}'..='\u{9f}').contains(&c) || is_invisible_format(c) {
            if !prev_space && !out.is_empty() && chars < max_chars {
                out.push(' ');
                prev_space = true;
                chars += 1;
            }
            continue;
        }
        if c.is_whitespace() {
            if !prev_space && !out.is_empty() && chars < max_chars {
                out.push(' ');
                prev_space = true;
                chars += 1;
            }
            continue;
        }
        if chars >= max_chars {
            break;
        }
        out.push(c);
        prev_space = false;
        chars += 1;
    }
    out.trim().to_string()
}

fn is_invisible_format(c: char) -> bool {
    matches!(
        c,
        '\u{061c}'
            | '\u{200b}'..='\u{200f}'
            | '\u{202a}'..='\u{202e}'
            | '\u{2060}'..='\u{2064}'
            | '\u{2066}'..='\u{206f}'
            | '\u{feff}'
            | '\u{fff9}'..='\u{fffb}'
    )
}

fn unit_suffix(unit: &str) -> String {
    match unit {
        "" | "entries" => String::new(),
        "bytes" => " B".into(),
        other => {
            let clean = sanitize_display(other, 24);
            if clean.is_empty() { String::new() } else { format!(" {clean}") }
        }
    }
}

fn side_label(side: RunSide) -> &'static str {
    match side {
        RunSide::Server => "server",
        RunSide::Client => "client",
    }
}

fn refusal_matches(r: &LimitRefusal, e: &LimitEntry) -> bool {
    r.key == e.key && r.world == e.world && r.instance == e.instance && r.generation == e.generation
}

fn append_refusals(parts: &mut Vec<String>, refusals: &[&LimitRefusal]) -> Vec<String> {
    let mut refusal_reasons: Vec<String> = Vec::new();
    for r in refusals {
        let occ = if r.occurrences > 1 { format!(" (x{})", r.occurrences) } else { String::new() };
        if r.contributors.is_empty() {
            if r.requested_add > 0 {
                parts.push(format!("refused +{}{occ}", r.requested_add));
            } else {
                parts.push(format!("refused{occ}"));
            }
        } else {
            let mut shown = Vec::new();
            for c in r.contributors.iter().take(4) {
                let mut name = sanitize_display(&c.name, MAX_CONTRIBUTOR_NAME);
                if name.is_empty() {
                    name = "unknown".into();
                }
                shown.push(format!("{name} +{}", c.quantity));
            }
            parts.push(format!("refused {}{occ}", shown.join(", ")));
        }
        let reason = if r.reason.is_empty() || r.reason == r.code {
            sanitize_display(&r.code.replace('_', " "), MAX_TEXT_LEN)
        } else {
            sanitize_display(&r.reason, MAX_TEXT_LEN)
        };
        if !reason.is_empty() && !refusal_reasons.contains(&reason) {
            refusal_reasons.push(reason);
        }
    }
    for r in &refusal_reasons {
        parts.push(r.clone());
    }

    refusal_reasons
}

/// Formats one limit entry (and its matching refusals) as a single deterministic line matching DESIGN.md.
pub fn format_entry_line(side: RunSide, e: &LimitEntry, matching_refusals: &[&LimitRefusal]) -> String {
    let lane = e.world.as_deref().unwrap_or_else(|| side_label(side));
    let key = sanitize_display(&e.key, 96);
    let unit = unit_suffix(&e.unit);

    let mut parts: Vec<String> = Vec::new();
    parts.push(lane.to_string());
    parts.push(key);
    if e.scope == "instance" && e.instance != 0 {
        parts.push(format!("instance {}", e.instance));
    }

    let unknown = e.unknown_usage
        || (e.readiness == "not_ready" && !e.peak_only)
        || e.readiness == "no_world"
        || matches!(e.readiness.as_str(), "unknown_external" | "not_found" | "accounting_mismatch");

    if e.peak_only && !unknown {
        let peak = e.peak_used.unwrap_or_else(|| total_used(e));
        parts.push(format!("peak {peak} of {}{unit}", e.effective_capacity));
        parts.push("room ?".into());
    } else if unknown {
        if e.effective_capacity > 0 {
            parts.push(format!("used ? of {}{unit}", e.effective_capacity));
        } else {
            parts.push("used ?".into());
        }
        parts.push("room ?".into());
    } else if e.ended || e.readiness == "world_ended" {
        parts.push(format!("used {} of {}{unit}", total_used(e), e.effective_capacity));
        parts.push("room -".into());
    } else {
        parts.push(format!("used {} of {}{unit}", total_used(e), e.effective_capacity));
        match e.room {
            Some(r) => parts.push(format!("room {r}")),
            None => parts.push("room ?".into()),
        }
    }

    if e.expanded && e.effective_capacity != e.stock_capacity {
        parts.push(format!("extended {} → {}", e.stock_capacity, e.effective_capacity));
    } else {
        parts.push("unchanged".into());
    }

    if e.ended || e.readiness == "world_ended" {
        if e.scope == "world" {
            parts.push(format!("world ended (gen {})", e.generation));
        } else {
            parts.push("closed".into());
        }
    }

    if !unknown {
        if e.game_used > 0 || !e.contributors.is_empty() || e.kiln_used > 0 {
            parts.push(format!("game {}", e.game_used));
        }
        if e.reserved > 0 {
            parts.push(format!("reserved {}", e.reserved));
        }

        let mut omitted_count = e.omitted_contributors.unwrap_or(0);
        let mut omitted_qty = e.omitted_quantity.unwrap_or(0);
        for (idx, c) in e.contributors.iter().enumerate() {
            if idx < MAX_CONTRIBUTORS_SHOWN {
                let mut name = sanitize_display(&c.name, MAX_CONTRIBUTOR_NAME);
                if name.is_empty() {
                    name = if c.external { "external".into() } else { "unknown".into() };
                }
                if c.external {
                    parts.push(format!("{name} +{} (external)", c.quantity));
                } else {
                    parts.push(format!("{name} +{}", c.quantity));
                }
            } else {
                omitted_count = omitted_count.saturating_add(1);
                omitted_qty = omitted_qty.saturating_add(c.quantity);
            }
        }
        if omitted_count > 0 {
            parts.push(format!("+{omitted_count} more (+{omitted_qty})"));
        }
    }

    let refusal_reasons = append_refusals(&mut parts, matching_refusals);

    if let Some(phase) = e.phase.as_deref() {
        let clean = match phase {
            "waiting for observation" => "not measured yet".to_string(),
            "prepared" => String::new(),
            _ => sanitize_display(phase, MAX_TEXT_LEN),
        };
        if !clean.is_empty() && (unknown || e.peak_only || clean != "ready") {
            parts.push(clean);
        }
    } else if unknown {
        let note = match e.readiness.as_str() {
            "no_world" => "no active world",
            "unknown_external" => "unknown external usage",
            "accounting_mismatch" => "the counts do not add up",
            "not_found" => "unavailable here",
            _ => "not measured yet",
        };
        parts.push(note.into());
    }

    if let Some(reason) = e.reason.as_deref() {
        let clean = sanitize_display(reason, MAX_TEXT_LEN);
        if !clean.is_empty() && !refusal_reasons.contains(&clean) {
            parts.push(clean);
        }
    } else if e.readiness == "accounting_mismatch" && e.phase.is_some() {
        parts.push("the counts do not add up".into());
    }

    parts.join("  ")
}

/// Formats the complete offline report text (shared verbatim by `kiln limits` and `report.rs`'s `limits.txt`).
pub fn format_text(report: &LimitsReport) -> String {
    let mut out = String::new();
    match report.status {
        SnapshotStatus::Missing => {
            let msg = report.message.as_deref().unwrap_or("no kiln/state/limits.json found");
            let _ = writeln!(out, "limits: missing ({msg})");
            return out;
        }
        SnapshotStatus::Malformed => {
            let msg = report.message.as_deref().unwrap_or("kiln/state/limits.json could not be parsed");
            let _ = writeln!(out, "limits: malformed ({msg})");
            return out;
        }
        SnapshotStatus::Stale => {
            let _ = writeln!(out, "limits [STALE]  {}", report.message.as_deref().unwrap_or("unconfirmed run"));
            return out;
        }
        SnapshotStatus::Current => {}
    }

    let Some(doc) = &report.snapshot else {
        let _ = writeln!(out, "limits: empty snapshot");
        return out;
    };

    // Header line summarizes run identity, state (running / finished), staleness and refusal count.
    let mut header = format!(
        "# limits  {}  pid {}  rev {}",
        side_label(doc.side),
        doc.pid,
        doc.revision
    );
    if !doc.kiln.is_empty() {
        let _ = write!(header, "  kiln {}", sanitize_display(&doc.kiln, 40));
    }
    if !doc.written.is_empty() {
        let _ = write!(header, "  written {}", sanitize_display(&doc.written, 40));
    }
    match report.run_state {
        RunState::Running => header.push_str("  [running]"),
        RunState::Finished => header.push_str("  [finished run]"),
        RunState::Unknown => {}
    }
    let _ = writeln!(out, "{header}");
    if let Some(msg) = &report.message {
        let _ = writeln!(out, "# note: {}", sanitize_display(msg, MAX_TEXT_LEN));
    }

    if doc.omitted_limits > 0 {
        let _ = writeln!(out, "# {} more limits did not fit in this file.", doc.omitted_limits);
    }
    // A first refusal can precede any observation, or belong to a previous generation.
    // Keep its original key and contributor, and show it ahead of ordinary measurements.
    for r in &doc.refusals {
        if doc.limits.iter().any(|e| refusal_matches(r, e)) {
            continue;
        }
        let lane = r.world.as_deref().unwrap_or_else(|| side_label(doc.side));
        let mut parts = vec![lane.to_string(), r.key.clone()];
        if r.instance != 0 {
            parts.push(format!("instance {}", r.instance));
        }
        if r.generation != 0 {
            parts.push(format!("generation {}", r.generation));
        }
        append_refusals(&mut parts, &[r]);
        let _ = writeln!(out, "{}", parts.join("  "));
    }
    for entry in &doc.limits {
        let refs = doc.refusals.iter().filter(|r| refusal_matches(r, entry)).collect::<Vec<_>>();
        let _ = writeln!(out, "{}", format_entry_line(doc.side, entry, &refs));
    }

    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::state::{BootPaths, BootProfile, ExeInfo, ProfileMode};

    struct Tmp(PathBuf);
    impl Tmp {
        fn new(tag: &str) -> Self {
            let p = std::env::temp_dir().join(format!(
                "km-limits-{tag}-{}-{}",
                std::process::id(),
                std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)
                    .map(|d| d.as_nanos())
                    .unwrap_or(0)
            ));
            let _ = std::fs::remove_dir_all(&p);
            std::fs::create_dir_all(p.join("kiln/state")).unwrap();
            Tmp(p)
        }
        fn write(&self, rel: &str, body: &str) {
            let p = self.0.join(rel);
            if let Some(parent) = p.parent() {
                std::fs::create_dir_all(parent).unwrap();
            }
            std::fs::write(p, body).unwrap();
        }
    }
    impl Drop for Tmp {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.0);
        }
    }

    const SHA: &str = "189a2b130a91ebcd87a5735c48e54ec6f6e29f8c91db6d49c3fece672add8478";
    const BOOT_ID: &str = "0123456789abcdef0123456789abcdef";

    fn sample_boot(pid: u32, side: RunSide, boot_id: &str) -> BootJson {
        BootJson {
            format: 1,
            kiln: "0.2.0-dev.33.45".into(),
            abi: Some(1),
            pid,
            started: Some("2026-12-30T10:00:00Z".into()),
            written: "2026-12-30T10:00:01Z".into(),
            boot_ms: Some(120.0),
            boot_id: Some(boot_id.into()),
            boot_started: Some("2026-12-30T10:00:00.100Z".into()),
            side,
            exe: Some(ExeInfo {
                name: Some("enshrouded.exe".into()),
                sha256: Some(SHA.into()),
                verified: Some(true),
            }),
            policy: None,
            unverified_allowed: None,
            hooks: true,
            safe_idle: None,
            play_once: None,
            profile: BootProfile {
                mode: ProfileMode::Active,
                id: None,
                name: None,
                generation: 1,
                file: None,
                error: None,
                config_dir: None,
                data_dir: None,
                counts: None,
            },
            paths: BootPaths::default(),
            chain: vec![],
            services: vec![],
            plugins: vec![],
            native: None,
            clr: None,
            errors: vec![],
        }
    }

    fn design_fixture_json(boot_id: &str, pid: u32, closed: bool) -> String {
        serde_json::json!({
            "format": 1,
            "kiln": "0.2.0-dev.33.45",
            "pid": pid,
            "written": "2026-12-30T10:05:00Z",
            "bootId": boot_id,
            "bootStarted": "2026-12-30T10:00:00.100Z",
            "side": "client",
            "exe": {"sha256": SHA, "verified": true},
            "hooks": true,
            "closed": closed,
            "revision": 7,
            "limits": [
                {
                    "key": "vfx.mesh.bytes",
                    "displayName": "VFX mesh bytes",
                    "owner": "vfx",
                    "unit": "bytes",
                    "scope": "instance",
                    "generation": 0,
                    "instance": 0,
                    "ended": false,
                    "revision": 1,
                    "readiness": "not_ready",
                    "expanded": false,
                    "peakOnly": false,
                    "unknownUsage": true,
                    "stockCapacity": 17825792,
                    "effectiveCapacity": 17825792,
                    "gameUsed": 0,
                    "kilnUsed": 0,
                    "reserved": 16384,
                    "room": null,
                    "phase": "waiting for final resources",
                    "contributors": []
                },
                {
                    "key": "body.gradients",
                    "displayName": "Hair and beard gradient lookup",
                    "owner": "characters",
                    "unit": "colours",
                    "scope": "instance",
                    "generation": 1,
                    "instance": 0,
                    "ended": false,
                    "revision": 3,
                    "readiness": "ready",
                    "expanded": true,
                    "peakOnly": false,
                    "unknownUsage": false,
                    "stockCapacity": 32,
                    "effectiveCapacity": 64,
                    "gameUsed": 23,
                    "kilnUsed": 10,
                    "reserved": 0,
                    "room": 31,
                    "contributors": [
                        {"name": "Indigo", "quantity": 7},
                        {"name": "Ochre", "quantity": 3}
                    ]
                },
                {
                    "key": "recipes.workshop.42",
                    "displayName": "Recipes per workshop",
                    "owner": "content",
                    "unit": "entries",
                    "scope": "world",
                    "world": "server",
                    "generation": 1,
                    "instance": 42,
                    "ended": false,
                    "revision": 5,
                    "readiness": "ready",
                    "expanded": false,
                    "peakOnly": false,
                    "unknownUsage": false,
                    "stockCapacity": 512,
                    "effectiveCapacity": 512,
                    "gameUsed": 498,
                    "kilnUsed": 14,
                    "reserved": 0,
                    "room": 0,
                    "contributors": [
                        {"name": "Pantry", "quantity": 14}
                    ]
                }
            ],
            "refusals": [
                {
                    "key": "recipes.workshop.42",
                    "owner": "content",
                    "scope": "world",
                    "world": "server",
                    "generation": 1,
                    "instance": 42,
                    "code": "unqualified_peer",
                    "reason": "client list size unverified",
                    "requestedAdd": 1,
                    "occurrences": 1,
                    "contributors": [
                        {"name": "Feast", "quantity": 1}
                    ]
                }
            ]
        })
        .to_string()
    }

    #[test]
    fn formats_design_lines_with_refusals_first_and_finished_label() {
        let g = Tmp::new("design");
        let boot = sample_boot(4242, RunSide::Client, BOOT_ID);
        g.write("kiln/state/limits.json", &design_fixture_json(BOOT_ID, 4242, true));

        let rep = inspect_with(&g.0, Some(&boot), Some(false));
        assert_eq!(rep.status, SnapshotStatus::Current);
        assert_eq!(rep.run_state, RunState::Finished);
        assert!(rep.boot_paired);

        let text = format_text(&rep);
        let lines: Vec<&str> = text.lines().collect();
        assert!(lines[0].contains("[finished run]"), "{}", lines[0]);
        assert_eq!(
            lines[1],
            "server  recipes.workshop.42  used 512 of 512  room 0  unchanged  game 498  Pantry +14  refused Feast +1  client list size unverified"
        );
        assert_eq!(
            lines[2],
            "client  body.gradients  used 33 of 64 colours  room 31  extended 32 → 64  game 23  Indigo +7  Ochre +3"
        );
        assert_eq!(
            lines[3],
            "client  vfx.mesh.bytes  used ? of 17825792 B  room ?  unchanged  waiting for final resources"
        );
    }

    #[test]
    fn rejects_unpaired_runs_and_inconsistent_or_incomplete_counts() {
        let g = Tmp::new("unpaired");
        let mut boot = sample_boot(42, RunSide::Client, BOOT_ID);
        let original = design_fixture_json(BOOT_ID, 42, false);
        g.write("kiln/state/limits.json", &original);
        let unpaired = inspect_with(&g.0, None, Some(true));
        assert!(!unpaired.is_ok() && unpaired.snapshot.is_none());
        g.write("kiln/state/boot.json", "{");
        assert!(!inspect(&g.0).is_ok());
        boot.boot_started = Some("2026-12-30T10:00:00.200Z".into());
        assert_eq!(inspect_with(&g.0, Some(&boot), None).status, SnapshotStatus::Stale);
        boot.boot_started = Some("2026-12-30T10:00:00.100Z".into());
        for (field, wrong) in [
            ("room", serde_json::json!(999)),
            ("reserved", serde_json::json!(u64::MAX)),
            ("world", serde_json::json!("server\nFake")),
            ("readiness", serde_json::json!("invalid")),
        ] {
            let mut doc = serde_json::from_str::<serde_json::Value>(&original).unwrap();
            doc["limits"][1][field] = wrong;
            g.write("kiln/state/limits.json", &doc.to_string());
            assert_eq!(inspect_with(&g.0, Some(&boot), None).status, SnapshotStatus::Malformed);
        }
        g.write("kiln/state/limits.json", r#"{"format":1,"side":"client"}"#);
        assert_eq!(inspect_with(&g.0, Some(&boot), None).status, SnapshotStatus::Malformed);
        g.write("kiln/state/limits.json", &" ".repeat(LIMITS_JSON_MAX as usize + 1));
        assert_eq!(inspect_with(&g.0, Some(&boot), None).status, SnapshotStatus::Malformed);
    }

    #[test]
    fn shows_refusals_before_measurements_and_keeps_instance_out_of_the_key() {
        let g = Tmp::new("first-refusal");
        let boot = sample_boot(42, RunSide::Client, BOOT_ID);
        let mut doc = serde_json::from_str::<serde_json::Value>(&design_fixture_json(BOOT_ID, 42, false)).unwrap();
        doc["refusals"][0]["generation"] = serde_json::json!(5);
        doc["limits"][1]["instance"] = serde_json::json!(2);
        g.write("kiln/state/limits.json", &doc.to_string());
        let text = format_text(&inspect_with(&g.0, Some(&boot), None));
        let first = text.lines().find(|s| !s.starts_with('#')).unwrap();
        assert!(first.contains("refused Feast +1") && first.contains("generation 5"), "{text}");
        assert!(text.contains("body.gradients  instance 2"), "{text}");
    }

    #[test]
    fn detects_stale_boot_explicitly() {
        let g = Tmp::new("stale");
        let boot = sample_boot(9999, RunSide::Client, "fedcba9876543210fedcba9876543210");
        g.write("kiln/state/limits.json", &design_fixture_json(BOOT_ID, 4242, false));

        let rep = inspect_with(&g.0, Some(&boot), Some(true));
        assert_eq!(rep.status, SnapshotStatus::Stale);
        assert_eq!(rep.run_state, RunState::Finished);
        assert!(!rep.boot_paired);
        let text = format_text(&rep);
        assert!(text.contains("[STALE]"), "{text}");
        assert!(text.contains("stale:"), "{text}");
    }

    #[test]
    fn separates_two_worlds_and_labels_ended_world() {
        let g = Tmp::new("two-worlds");
        let boot = sample_boot(77, RunSide::Client, BOOT_ID);
        let doc = serde_json::json!({
            "format": 1, "kiln": "0.2.0-dev.33.45", "pid": 77, "written": "2026-12-30T10:10:00Z",
            "bootId": BOOT_ID, "bootStarted": "2026-12-30T10:00:00.100Z", "side": "client",
            "exe": {"sha256": SHA, "verified": true}, "hooks": true, "closed": false, "revision": 4,
            "limits": [
                {
                    "key": "world.programs", "unit": "entries", "scope": "world", "world": "client",
                    "generation": 2, "instance": 0, "ended": true, "revision": 2, "readiness": "world_ended",
                    "expanded": false, "peakOnly": false, "unknownUsage": false,
                    "stockCapacity": 896, "effectiveCapacity": 896, "gameUsed": 816, "kilnUsed": 4, "reserved": 0,
                    "room": null, "contributors": [{"name": "UiMod", "quantity": 4}]
                },
                {
                    "key": "world.programs", "unit": "entries", "scope": "world", "world": "server",
                    "generation": 2, "instance": 0, "ended": false, "revision": 3, "readiness": "ready",
                    "expanded": false, "peakOnly": false, "unknownUsage": false,
                    "stockCapacity": 896, "effectiveCapacity": 896, "gameUsed": 817, "kilnUsed": 13, "reserved": 8,
                    "room": 58, "contributors": [{"name": "CoreMod", "quantity": 13}]
                }
            ],
            "refusals": []
        });
        g.write("kiln/state/limits.json", &doc.to_string());

        let rep = inspect_with(&g.0, Some(&boot), Some(true));
        assert_eq!(rep.status, SnapshotStatus::Current);
        assert_eq!(rep.run_state, RunState::Running);
        let text = format_text(&rep);
        assert!(text.contains("[running]"), "{text}");
        // Server (838/896 = 93.5% pressure!) sorts ahead of ended client world; both are kept distinct.
        let data_lines: Vec<&str> = text.lines().filter(|l| !l.starts_with('#')).collect();
        assert_eq!(data_lines.len(), 2, "{text}");
        assert!(data_lines[0].starts_with("server  world.programs  used 838 of 896  room 58"), "{}", data_lines[0]);
        assert!(data_lines[0].contains("reserved 8"), "{}", data_lines[0]);
        assert!(data_lines[1].starts_with("client  world.programs  used 820 of 896  room -  unchanged  world ended (gen 2)"), "{}", data_lines[1]);
    }

    #[test]
    fn sanitizes_and_bounds_excessive_contributors_preserving_totals() {
        let g = Tmp::new("excessive");
        let boot = sample_boot(88, RunSide::Client, BOOT_ID);
        let mut contribs = Vec::new();
        for i in 0..24 {
            let name = if i == 0 {
                "C:\\Users\\Secret\\Mods\\\x1b[31mBad\u{202e}Mod\nEvil".to_string()
            } else if i == 1 {
                format!("VeryLongModName_{}", "x".repeat(120))
            } else {
                format!("Mod{i:02}")
            };
            contribs.push(serde_json::json!({"name": name, "quantity": 2}));
        }
        let doc = serde_json::json!({
            "format": 1, "kiln": "0.2.0-dev.33.45", "pid": 88, "written": "2026-12-30T10:12:00Z",
            "bootId": BOOT_ID, "bootStarted": "2026-12-30T10:00:00.100Z", "side": "client",
            "exe": {"sha256": SHA, "verified": true}, "hooks": true, "closed": false, "revision": 2,
            "limits": [{
                "key": "body.gradients", "unit": "colours", "scope": "instance",
                "generation": 1, "instance": 0, "ended": false, "revision": 2, "readiness": "ready",
                "expanded": true, "peakOnly": false, "unknownUsage": false,
                "stockCapacity": 32, "effectiveCapacity": 128, "gameUsed": 23, "kilnUsed": 48, "reserved": 0,
                "room": 57, "contributors": contribs
            }],
            "refusals": []
        });
        g.write("kiln/state/limits.json", &doc.to_string());

        let rep = inspect_with(&g.0, Some(&boot), Some(true));
        let text = format_text(&rep);
        let line = text.lines().find(|l| l.contains("body.gradients")).unwrap();
        let json = serde_json::to_string(&rep).unwrap();
        assert!(!json.contains("Secret") && !json.contains("km-limits-"));
        assert_eq!(rep.snapshot.as_ref().unwrap().limits[0].contributors.len(), MAX_CONTRIBUTORS_SHOWN);
        assert!(!line.contains("C:\\Users"), "path leaked: {line}");
        assert!(!line.contains('\x1b'), "ANSI escape leaked: {line}");
        assert!(!line.contains('\u{202e}'), "bidi override leaked: {line}");
        assert!(!line.contains('\n'), "newline leaked: {line}");
        assert!(line.contains("+8 more (+16)"), "omitted totals must be preserved: {line}");
        assert!(line.contains("used 71 of 128 colours  room 57"), "{line}");
    }

    #[test]
    fn reports_missing_partial_and_unknown_count_explicitly() {
        let g = Tmp::new("errors");
        let missing = inspect_with(&g.0, None, None);
        assert_eq!(missing.status, SnapshotStatus::Missing);
        assert!(format_text(&missing).contains("limits: missing"), "{}", format_text(&missing));

        g.write("kiln/state/limits.json", "");
        let empty = inspect_with(&g.0, None, None);
        assert_eq!(empty.status, SnapshotStatus::Malformed);
        assert!(format_text(&empty).contains("empty"), "{}", format_text(&empty));

        g.write("kiln/state/limits.json", r#"{"format": 1, "side": "client", "limits": [{"key": "body.grad"#);
        let partial = inspect_with(&g.0, None, None);
        assert_eq!(partial.status, SnapshotStatus::Malformed);
        assert!(format_text(&partial).contains("partial or malformed"), "{}", format_text(&partial));

        // Unknown external count + peak-only entry
        let boot = sample_boot(55, RunSide::Client, BOOT_ID);
        let doc = serde_json::json!({
            "format": 1, "kiln": "0.2.0-dev.33.45", "pid": 55, "written": "2026-12-30T10:15:00Z",
            "bootId": BOOT_ID, "bootStarted": "2026-12-30T10:00:00.100Z", "side": "client",
            "exe": {"sha256": SHA, "verified": true}, "hooks": true, "closed": false, "revision": 1,
            "limits": [
                {
                    "key": "creator.options", "unit": "entries", "scope": "instance",
                    "generation": 1, "instance": 0, "ended": false, "revision": 1, "readiness": "not_ready",
                    "expanded": true, "peakOnly": true, "unknownUsage": false,
                    "stockCapacity": 64, "effectiveCapacity": 128, "gameUsed": 25, "kilnUsed": 40, "reserved": 0,
                    "room": null, "peakUsed": 65, "contributors": [{"name": "HairPack", "quantity": 40}]
                },
                {
                    "key": "vfx.mesh.bytes", "unit": "bytes", "scope": "instance",
                    "generation": 0, "instance": 0, "ended": false, "revision": 0, "readiness": "unknown_external",
                    "expanded": false, "peakOnly": false, "unknownUsage": true,
                    "stockCapacity": 17825792, "effectiveCapacity": 17825792, "gameUsed": 0, "kilnUsed": 0, "reserved": 0,
                    "room": null, "contributors": []
                }
            ],
            "refusals": []
        });
        g.write("kiln/state/limits.json", &doc.to_string());
        let rep = inspect_with(&g.0, Some(&boot), Some(true));
        let text = format_text(&rep);
        assert!(text.contains("client  creator.options  peak 65 of 128  room ?  extended 64 → 128"), "{text}");
        assert!(text.contains("client  vfx.mesh.bytes  used ? of 17825792 B  room ?  unchanged  unknown external usage"), "{text}");
    }
}
