//! Shared progress feed (`kiln://mod-browse-bytes`) and timing summary log for every mod install and update task.
//!
//! Used by `browse.rs` (`mod_browse_install`), `mod_install.rs` (`mod_install`, `mod_install_fetch`), and
//! `mod_updates.rs` (`mod_updates_update`). Keeps one event shape for every install kind and writes one summary line to
//! `launcher.log` when the task ends (size, stage durations, average download speed; no file paths).

use super::mod_install::Target;
use kiln_launcher_lib::commands::TaskId;
use kiln_launcher_lib::commands::app::{Sink, launcher_log};
use kiln_manage::task::Progress;
use serde::Serialize;
use std::time::{Duration, Instant};

/// Shared progress event emitted for every mod install / update task.
pub(crate) const BYTES_EVENT: &str = "kiln://mod-browse-bytes";

/// Live transfer and stage state of an install or update task.
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Bytes {
    /// Empty only for the brief moment before a Browse press gets its task id.
    pub task: TaskId,
    pub project: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub target: Option<Target>,
    pub done: u64,
    pub total: u64,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub resumed: Option<u64>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub stage: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub item: Option<u32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub items: Option<u32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub item_name: Option<String>,
}

impl Bytes {
    pub(crate) fn new(task: TaskId, project: String, target: Option<Target>, total: u64) -> Self {
        Bytes {
            task,
            project,
            target,
            done: 0,
            total,
            resumed: None,
            stage: None,
            item: None,
            items: None,
            item_name: None,
        }
    }
}

#[derive(Debug, Default, Clone, Copy)]
pub(crate) struct Timings {
    pub download: Duration,
    pub check: Duration,
    pub unpack: Duration,
    pub place: Duration,
}

/// Wraps a task's `Progress`: emits `kiln://mod-browse-bytes` with stage/bytes/resume/item info and logs one timing
/// summary line to `launcher.log` when dropped.
pub(crate) struct InstallProgress<'a> {
    inner: &'a mut dyn Progress,
    sink: Sink,
    kind: &'static str,
    bytes: Bytes,
    on_emit: Option<Box<dyn Fn(&Bytes) + Send + 'a>>,
    started: Instant,
    stage_started: Instant,
    active_stage: Option<String>,
    timings: Timings,
    /// Bytes actually transferred over the network (excluding resumed prefixes on disk).
    wire_bytes: u64,
    /// Total file size seen across all transfers in this task.
    size_bytes: u64,
    /// Highest `done` seen for the current file transfer.
    file_done: u64,
    /// Highest `total` seen for the current file transfer.
    file_total: u64,
    /// True once `transfer()` has been called for the current file (disables fraction-based byte estimation).
    saw_transfer: bool,
    told: Option<Instant>,
    log_on_drop: bool,
}

impl<'a> InstallProgress<'a> {
    pub(crate) fn new(
        inner: &'a mut dyn Progress,
        sink: Sink,
        kind: &'static str,
        task: TaskId,
        project: String,
        target: Option<Target>,
        total_hint: u64,
    ) -> Self {
        let now = Instant::now();
        InstallProgress {
            inner,
            sink,
            kind,
            bytes: Bytes::new(task, project, target, total_hint),
            on_emit: None,
            started: now,
            stage_started: now,
            active_stage: None,
            timings: Timings::default(),
            wire_bytes: 0,
            size_bytes: total_hint,
            file_done: 0,
            file_total: 0,
            saw_transfer: false,
            told: None,
            log_on_drop: true,
        }
    }

    pub(crate) fn with_observer(mut self, f: impl Fn(&Bytes) + Send + 'a) -> Self {
        self.on_emit = Some(Box::new(f));
        self
    }

    #[cfg(test)]
    pub(crate) fn quiet_log(mut self) -> Self {
        self.log_on_drop = false;
        self
    }

    fn flush_stage_time(&mut self, now: Instant) {
        let elapsed = now.saturating_duration_since(self.stage_started);
        self.stage_started = now;
        match self.active_stage.as_deref() {
            Some("download") => self.timings.download += elapsed,
            Some("check") => self.timings.check += elapsed,
            Some("import") => self.timings.unpack += elapsed,
            Some("switch") => self.timings.place += elapsed,
            _ => {}
        }
    }

    fn emit_bytes(&mut self, force: bool) {
        let now = Instant::now();
        if !force && self.told.is_some_and(|t| now.saturating_duration_since(t) < Duration::from_millis(100)) {
            return;
        }
        self.told = Some(now);
        if let Some(obs) = &self.on_emit {
            obs(&self.bytes);
        }
        self.sink.emit(BYTES_EVENT, self.bytes.clone());
    }

    pub(crate) fn summary_line(&self, now: Instant) -> String {
        let mut timings = self.timings;
        let tail = now.saturating_duration_since(self.stage_started);
        match self.active_stage.as_deref() {
            Some("download") => timings.download += tail,
            Some("check") => timings.check += tail,
            Some("import") => timings.unpack += tail,
            Some("switch") => timings.place += tail,
            _ => {}
        }
        let size = self.size_bytes.max(self.bytes.total).max(self.bytes.done);
        format_summary(self.kind, size, self.wire_bytes, now.saturating_duration_since(self.started), timings)
    }
}

impl Drop for InstallProgress<'_> {
    fn drop(&mut self) {
        if self.log_on_drop {
            let line = self.summary_line(Instant::now());
            launcher_log("install", &line);
        }
    }
}

impl Progress for InstallProgress<'_> {
    fn report(&mut self, fraction: Option<f32>, message: &str) {
        self.inner.report(fraction, message);
        // Fallback for callers (e.g. Nexus or legacy progress) that report a fraction without calling `transfer()`.
        let in_download = self.active_stage.as_deref().is_none_or(|s| s == "download");
        if let Some(fraction) = fraction.filter(|_| !self.saw_transfer && in_download && self.bytes.total > 0) {
            let done = (f64::from(fraction.clamp(0.0, 1.0)) * self.bytes.total as f64) as u64;
            if done > self.bytes.done {
                self.wire_bytes += done - self.bytes.done;
                self.bytes.done = done;
                self.emit_bytes(false);
            }
        }
    }

    fn stage(&mut self, id: &str) {
        if self.active_stage.as_deref() == Some(id) {
            return;
        }
        let now = Instant::now();
        // If a fraction-only download just transitioned to import, flush final bytes first.
        if id == "import"
            && !self.saw_transfer
            && self.active_stage.as_deref().is_none_or(|s| s == "download")
            && self.bytes.total > 0
            && self.bytes.done < self.bytes.total
        {
            self.wire_bytes += self.bytes.total - self.bytes.done;
            self.bytes.done = self.bytes.total;
            self.emit_bytes(true);
        }
        self.flush_stage_time(now);
        self.active_stage = Some(id.to_owned());
        self.bytes.stage = Some(id.to_owned());
        if id == "download" {
            self.saw_transfer = false;
            self.file_done = 0;
            self.file_total = 0;
        }
        self.inner.stage(id);
        self.emit_bytes(true);
    }

    fn transfer(&mut self, done: u64, total: u64, resumed: u64) {
        let first_for_file = !self.saw_transfer || done < self.file_done || (total > 0 && total != self.file_total);
        if first_for_file {
            self.saw_transfer = true;
            if self.file_total > 0 && total > 0 && total != self.file_total {
                self.size_bytes = self.size_bytes.saturating_add(total);
            } else if total > self.size_bytes {
                self.size_bytes = total;
            }
            self.file_total = total;
            self.file_done = resumed.min(done);
        }
        if done > self.file_done {
            self.wire_bytes = self.wire_bytes.saturating_add(done - self.file_done);
            self.file_done = done;
        }
        self.bytes.done = done;
        self.bytes.total = total;
        self.bytes.resumed = (resumed > 0).then_some(resumed);
        let force = first_for_file || (total > 0 && done >= total);
        self.emit_bytes(force);
    }

    fn item(&mut self, index: u32, total: u32, name: &str) {
        self.bytes.item = Some(index);
        self.bytes.items = Some(total);
        self.bytes.item_name = Some(name.to_owned());
        self.bytes.done = 0;
        self.bytes.resumed = None;
        self.saw_transfer = false;
        self.file_done = 0;
        self.file_total = 0;
        self.inner.item(index, total, name);
        self.emit_bytes(true);
    }

    fn canceled(&self) -> bool {
        self.inner.canceled()
    }
}

/// Formats one timing line for `launcher.log`. Never contains file paths or URLs.
pub(crate) fn format_summary(kind: &str, size_bytes: u64, wire_bytes: u64, total: Duration, t: Timings) -> String {
    let size = kiln_manage::util::human_size(size_bytes);
    let secs = |d: Duration| d.as_secs_f64();
    let dl = secs(t.download);
    let dl_part = if wire_bytes > 0 && dl > 0.001 {
        let bps = (wire_bytes as f64 / dl).round() as u64;
        format!("download {dl:.1}s at {}/s", kiln_manage::util::human_size(bps))
    } else {
        format!("download {dl:.1}s")
    };
    format!(
        "{kind}: {size} in {:.1}s ({dl_part}, check {:.1}s, unpack {:.1}s, place {:.1}s)",
        secs(total),
        secs(t.check),
        secs(t.unpack),
        secs(t.place),
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::Value;
    use std::sync::{Arc, Mutex, mpsc::channel};

    struct Quiet;
    impl Progress for Quiet {
        fn report(&mut self, _: Option<f32>, _: &str) {}
    }

    #[test]
    fn summary_line_lists_size_timings_and_average_speed_without_paths() {
        let line = format_summary(
            "mod_install",
            157 * 1024 * 1024,
            117 * 1024 * 1024,
            Duration::from_millis(16_500),
            Timings {
                download: Duration::from_secs(14),
                check: Duration::from_millis(400),
                unpack: Duration::from_millis(1_500),
                place: Duration::from_millis(600),
            },
        );
        assert!(line.contains("mod_install:"), "{line}");
        assert!(line.contains("157.0 MB"), "{line}");
        assert!(line.contains("download 14.0s at "), "{line}");
        assert!(line.contains("MB/s"), "{line}");
        assert!(line.contains("check 0.4s"), "{line}");
        assert!(line.contains("unpack 1.5s"), "{line}");
        assert!(line.contains("place 0.6s"), "{line}");
        assert!(!line.contains('\\') && !line.contains("C:") && !line.contains("/home") && !line.contains("/mnt"), "{line}");

        // Library copy (0 wire bytes): no fake speed.
        let lib = format_summary(
            "mod_install",
            10 * 1024 * 1024,
            0,
            Duration::from_millis(300),
            Timings { download: Duration::ZERO, check: Duration::ZERO, unpack: Duration::ZERO, place: Duration::from_millis(300) },
        );
        assert!(lib.contains("download 0.0s, check 0.0s, unpack 0.0s, place 0.3s"), "{lib}");
        assert!(!lib.contains(" at "), "{lib}");
    }

    #[test]
    fn emits_stages_resume_offset_and_items_over_bytes_event() {
        let (tx, rx) = channel();
        let tx = Mutex::new(tx);
        let sink = Sink::Fn(Arc::new(move |event, value| tx.lock().unwrap().send((event.to_string(), value)).unwrap()));
        let mut inner = Quiet;
        {
            let mut p = InstallProgress::new(
                &mut inner,
                sink,
                "mod_install",
                "task-1".into(),
                String::new(),
                Some(Target::Profile { id: "ember-run".into() }),
                0,
            )
            .quiet_log();
            p.stage("waiting");
            p.item(1, 2, "Night Lamp");
            p.stage("check");
            p.stage("download");
            p.transfer(40_000_000, 100_000_000, 40_000_000);
            p.transfer(100_000_000, 100_000_000, 40_000_000);
            p.stage("import");
            p.stage("switch");
            // Resumed 40 MB of 100 MB -> only 60 MB wire bytes counted.
            assert_eq!(p.wire_bytes, 60_000_000);
        }
        let events: Vec<(String, Value)> = std::iter::from_fn(|| rx.try_recv().ok()).collect();
        assert!(events.iter().all(|(e, v)| e == BYTES_EVENT && v["task"] == "task-1"));
        let stages: Vec<&str> = events.iter().filter_map(|(_, v)| v["stage"].as_str()).collect();
        assert!(stages.contains(&"waiting") && stages.contains(&"check") && stages.contains(&"download") && stages.contains(&"import") && stages.contains(&"switch"), "{stages:?}");
        let resumed = events.iter().find(|(_, v)| v["resumed"] == 40_000_000).expect("resumed event");
        assert_eq!(resumed.1["item"], 1);
        assert_eq!(resumed.1["items"], 2);
        assert_eq!(resumed.1["itemName"], "Night Lamp");
    }
}
