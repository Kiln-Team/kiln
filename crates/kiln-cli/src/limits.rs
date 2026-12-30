// SPDX-License-Identifier: MIT
//! `kiln limits [--game DIR] [--json]`: inspect the latest committed limit snapshot (`kiln/state/limits.json`)
//! offline, paired against `boot.json`, with no game launch or process attachment.

use crate::out::{self, CliError};
use anyhow::Result;
use kiln_manage::limits::{self, LimitsReport};
use std::path::PathBuf;

#[derive(clap::Args)]
pub struct LimitsArgs {
    /// Game or dedicated server folder (default: $KILN_GAME, $KILN_SERVER, or Steam-detected install).
    #[arg(long, value_name = "DIR")]
    pub game: Option<PathBuf>,
}

fn resolve_game_dir(explicit: Option<PathBuf>) -> Result<PathBuf> {
    if let Some(g) = explicit {
        return Ok(std::path::absolute(&g).unwrap_or(g));
    }
    if let Some(g) = std::env::var_os("KILN_GAME").filter(|v| !v.is_empty()) {
        return Ok(PathBuf::from(g));
    }
    if let Some(s) = std::env::var_os("KILN_SERVER").filter(|v| !v.is_empty()) {
        let p = PathBuf::from(s);
        if p.is_dir() {
            return Ok(p);
        }
    }
    if let Some(g) = crate::tools::client_dir() {
        return Ok(g);
    }
    if let Ok(found) = kiln_manage::game::detect()
        && let Some(first) = found.into_iter().next()
    {
        return Ok(first.path);
    }
    Err(CliError::new(
        "not_found",
        "no game folder found: pass --game <DIR>, set KILN_GAME, or install Enshrouded via Steam",
    )
    .into())
}

/// Builds the `--json` document for `kiln limits`.
pub fn json_document(report: &LimitsReport) -> serde_json::Value {
    let mut v = serde_json::to_value(report).unwrap_or_default();
    if let Some(o) = v.as_object_mut() {
        o.insert("ok".into(), serde_json::Value::Bool(report.is_ok()));
    }
    v
}

pub fn run(a: LimitsArgs, json: bool) -> Result<i32> {
    let dir = resolve_game_dir(a.game)?;
    let report = limits::inspect(&dir);
    if json {
        out::print_json(&json_document(&report));
    } else {
        print!("{}", limits::format_text(&report));
    }
    Ok(if report.is_ok() { 0 } else { 1 })
}

#[cfg(test)]
mod tests {
    use super::*;
    use kiln_manage::limits::{RunState, SnapshotStatus};

    struct Tmp(PathBuf);
    impl Tmp {
        fn new(tag: &str) -> Self {
            let p = std::env::temp_dir().join(format!(
                "kiln-cli-limits-{tag}-{}-{}",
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

    fn write_boot(t: &Tmp, pid: u32, boot_id: &str) {
        t.write(
            "kiln/state/boot.json",
            &serde_json::json!({
                "format": 1, "kiln": "0.2.0-dev.33.45", "pid": pid,
                "written": "2026-12-30T10:00:01Z", "bootId": boot_id,
                "bootStarted": "2026-12-30T10:00:00.100Z", "side": "client",
                "exe": {"name": "enshrouded.exe", "sha256": SHA, "verified": true},
                "hooks": true, "profile": {"mode": "active", "generation": 1}
            })
            .to_string(),
        );
    }

    #[test]
    fn cli_reads_current_stale_missing_and_malformed_offline() {
        let g = Tmp::new("offline");
        // Missing -> exit 1, ok=false
        let rep_missing = limits::inspect(&g.0);
        assert_eq!(rep_missing.status, SnapshotStatus::Missing);
        assert_eq!(json_document(&rep_missing)["ok"], serde_json::json!(false));

        // Partial -> exit 1, status=malformed
        g.write("kiln/state/limits.json", r#"{"format": 1, "side": "client""#);
        let rep_bad = limits::inspect(&g.0);
        assert_eq!(rep_bad.status, SnapshotStatus::Malformed);
        assert_eq!(json_document(&rep_bad)["status"], serde_json::json!("malformed"));

        // Matching boot -> exit 0, ok=true, finished run
        write_boot(&g, 1234, BOOT_ID);
        g.write(
            "kiln/state/limits.json",
            &serde_json::json!({
                "format": 1, "kiln": "0.2.0-dev.33.45", "pid": 1234,
                "written": "2026-12-30T10:05:00Z", "bootId": BOOT_ID,
                "bootStarted": "2026-12-30T10:00:00.100Z", "side": "client",
                "exe": {"sha256": SHA, "verified": true}, "hooks": true, "closed": true, "revision": 2,
                "limits": [{
                    "key": "body.gradients", "unit": "colours", "scope": "instance", "generation": 1,
                    "readiness": "ready", "expanded": true, "stockCapacity": 32, "effectiveCapacity": 64,
                    "gameUsed": 23, "kilnUsed": 10, "reserved": 0, "room": 31,
                    "contributors": [{"name": "Indigo", "quantity": 7}, {"name": "Ochre", "quantity": 3}]
                }],
                "refusals": []
            })
            .to_string(),
        );
        let rep_ok = limits::inspect(&g.0);
        assert_eq!(rep_ok.status, SnapshotStatus::Current);
        assert_eq!(rep_ok.run_state, RunState::Finished);
        let doc = json_document(&rep_ok);
        assert_eq!(doc["ok"], serde_json::json!(true));
        assert_eq!(doc["snapshot"]["limits"][0]["key"], serde_json::json!("body.gradients"));
        assert_eq!(run(LimitsArgs { game: Some(g.0.clone()) }, true).unwrap(), 0);

        // Stale boot -> exit 1, ok=false, status=stale
        write_boot(&g, 5678, "fedcba9876543210fedcba9876543210");
        assert_eq!(run(LimitsArgs { game: Some(g.0.clone()) }, false).unwrap(), 1);
    }
}
