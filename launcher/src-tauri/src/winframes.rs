//! Windows WebView2 frame-stall detection, one-shot controller nudge, and guarded `--disable-gpu` fallback.
//!
//! On Windows (e.g. AMD RX 9070 XT at 180 Hz), WebView2's GPU drawing can stop 3-6 s after startup: the window goes
//! black (`#080504`) and `requestAnimationFrame` stops firing while JavaScript, timers, and Tauri IPC keep running.
//! Starting with `--disable-gpu` avoids it.
//!
//! - **Startup/show sync** ([`sync_webview_after_show`]): wry 0.57 creates the WebView2 controller while `window.rs`'s
//!   `defer_show` parent HWND is hidden, and wry's parent subclass ignores `WM_SHOWWINDOW`; we sync controller
//!   visibility, bounds, and parent position right after `w.show()` in `window.rs` and `tray.rs`.
//! - **Detector**: the Windows frontend runs a light timer watch (`launcher/src/shell/frameWatch.ts`) that asks for
//!   one animation frame every few seconds during the first minute after start and after the window is shown again,
//!   and immediately when `GpuProcessExited` fires (`kiln://render-probe`). When frames stop (or never arrive), the
//!   timer calls `app_render_stall` (`report_stall`).
//! - **Probe & log**: on the UI thread, checks Win32 visibility (`IsWindowVisible`, `IsIconic`, `IsZoomed`,
//!   `DWMWA_CLOAKED`, Z-order occlusion, tray state) and WebView2 controller `IsVisible` + `Bounds`. Hidden, minimised,
//!   cloaked (another virtual desktop), tray-hidden, or fully covered windows are ignored without consuming recovery.
//!   Otherwise logs ONE sanitized `render:` line (zero paths, user names, or window titles).
//! - **Recovery**: nudges the WebView2 controller once (`SetIsVisible(false)` then `SetIsVisible(true)`, re-syncs
//!   bounds and `NotifyParentWindowPositionChanged`), waits for the page's confirmation. If frames do not come back
//!   (or stall again later, or `GpuProcessExited` repeats after the nudge), writes `<data>/state/software-render.json`
//!   tied to the current WebView2 runtime version and active GPU driver version and performs a single guarded restart
//!   with `KILN_LAUNCHER_RENDER_RESTARTED=<pid>` (which adds `--disable-gpu` while keeping wry's default arguments and
//!   any user `WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS`). Unsaved edits, running tasks, file writes, cooks, supervised
//!   servers, game starts, data-folder moves, and update handoffs all guard the automatic restart, showing a native
//!   Windows question when they forbid it. Never loops; Linux and macOS are untouched.

use crate::render::{Choice, Mode, Why};
use crate::webproc::RunningWork;
use serde::{Deserialize, Serialize};
use std::time::{Duration, Instant};

/// Window within which repeated `GpuProcessExited` events count as a GPU crash loop.
pub const GPU_EXIT_WINDOW: Duration = Duration::from_secs(60);

/// Integer screen or client rectangle (Win32 `RECT` equivalent, usable in cross-platform tests).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct RectI {
    pub left: i32,
    pub top: i32,
    pub right: i32,
    pub bottom: i32,
}

impl RectI {
    pub const fn new(left: i32, top: i32, right: i32, bottom: i32) -> Self {
        Self { left, top, right, bottom }
    }

    pub const fn width(self) -> i64 {
        (self.right as i64) - (self.left as i64)
    }

    pub const fn height(self) -> i64 {
        (self.bottom as i64) - (self.top as i64)
    }

    pub const fn is_empty(self) -> bool {
        self.right <= self.left || self.bottom <= self.top
    }

    pub fn intersect(self, other: RectI) -> Option<RectI> {
        let r = RectI::new(
            self.left.max(other.left),
            self.top.max(other.top),
            self.right.min(other.right),
            self.bottom.min(other.bottom),
        );
        (!r.is_empty()).then_some(r)
    }
}

/// Subtracts `cut` from `r`, returning 0 to 4 non-overlapping rectangles covering `r \ cut`.
pub fn subtract_rect(r: RectI, cut: RectI) -> Vec<RectI> {
    let Some(ix) = r.intersect(cut) else {
        return vec![r];
    };
    let mut out = Vec::with_capacity(4);
    if ix.top > r.top {
        out.push(RectI::new(r.left, r.top, r.right, ix.top));
    }
    if ix.bottom < r.bottom {
        out.push(RectI::new(r.left, ix.bottom, r.right, r.bottom));
    }
    if ix.left > r.left {
        out.push(RectI::new(r.left, ix.top, ix.left, ix.bottom));
    }
    if ix.right < r.right {
        out.push(RectI::new(ix.right, ix.top, r.right, ix.bottom));
    }
    out
}

/// True when `target` (non-empty) is 100% covered by the union of `covering` rectangles.
/// Bounds intermediate fragment count so pathological overlapping Z-order stacks can never blow up memory.
pub fn is_rect_occluded(target: RectI, covering: &[RectI]) -> bool {
    const MAX_FRAGMENTS: usize = 256;
    if target.is_empty() {
        return false;
    }
    let mut uncovered = vec![target];
    for &c in covering {
        if c.is_empty() {
            continue;
        }
        let mut next = Vec::with_capacity(uncovered.len());
        for u in uncovered {
            next.extend(subtract_rect(u, c));
            if next.len() > MAX_FRAGMENTS {
                return false;
            }
        }
        uncovered = next;
        if uncovered.is_empty() {
            return true;
        }
    }
    uncovered.is_empty()
}

// ---------------------------------------------------------------- GPU driver version sanitization (pure)

/// Validates a registry `DriverVersion` string: 2 to 4 dotted ASCII digit groups, <= 48 chars (e.g. `"32.0.13031.3015"`).
pub fn sanitize_driver_version(raw: &str) -> Option<String> {
    let s = raw.trim();
    if s.is_empty() || s.len() > 48 {
        return None;
    }
    let parts: Vec<&str> = s.split('.').collect();
    if !(2..=4).contains(&parts.len()) {
        return None;
    }
    parts
        .iter()
        .all(|p| !p.is_empty() && p.len() <= 10 && p.bytes().all(|b| b.is_ascii_digit()))
        .then(|| s.to_string())
}

/// Extracts a normalized lowercase `"vvvv:dddd"` PCI vendor/device id from a PnP `DeviceID` or `MatchingDeviceId`
/// (e.g. `"PCI\\VEN_1002&DEV_7550&SUBSYS_..."` -> `Some("1002:7550")`). Never keeps arbitrary text.
pub fn extract_pci_id(raw: &str) -> Option<String> {
    let lower = raw.to_ascii_lowercase();
    let hex4 = |prefix: &str| -> Option<&str> {
        let pos = lower.find(prefix)?;
        let val = lower.get(pos + prefix.len()..pos + prefix.len() + 4)?;
        val.bytes().all(|b| b.is_ascii_hexdigit()).then_some(val)
    };
    let ven = hex4("ven_")?;
    let dev = hex4("dev_")?;
    Some(format!("{ven}:{dev}"))
}

/// Selects a deterministic, privacy-safe driver signature from active display PCI ids and registry class entries
/// `(pci_id, driver_version)`. Prefers entries matching active displays; falls back to all valid entries.
pub fn select_gpu_driver_signature(
    active_pci: &[String],
    entries: &[(Option<String>, String)],
) -> Option<String> {
    let fmt = |(pci, ver): &(Option<String>, String)| match pci {
        Some(id) => format!("{id}={ver}"),
        None => ver.clone(),
    };
    let mut matched: Vec<String> = if active_pci.is_empty() {
        Vec::new()
    } else {
        entries
            .iter()
            .filter(|(pci, _)| pci.as_deref().is_some_and(|p| active_pci.iter().any(|a| a == p)))
            .map(fmt)
            .collect()
    };
    if matched.is_empty() {
        matched = entries.iter().map(fmt).collect();
    }
    matched.sort();
    matched.dedup();
    matched.truncate(4);
    (!matched.is_empty()).then(|| matched.join(", "))
}

// ---------------------------------------------------------------- IPC contract & pure state machine

#[derive(Debug, Clone, Copy, PartialEq, Eq, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum StallStage {
    Stalled,
    AfterNudge,
}

/// What the Windows page's light frame-stall watcher reports via `app_render_stall`.
#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct FrameStallReport {
    pub stage: StallStage,
    #[serde(default)]
    pub visibility_state: String,
    #[serde(default)]
    pub page_hidden: bool,
    #[serde(default)]
    pub any_frame: bool,
    #[serde(default)]
    pub frames_seen: u32,
    #[serde(default)]
    pub resumed: Option<bool>,
}

/// What the backend tells the frontend's frame watcher to do next.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum StallAction {
    /// Window is hidden, minimised, in tray, cloaked, or covered: do not consume recovery; back off and keep watching.
    Skip,
    /// Controller was nudged once: wait for one animation frame and report back with `afterNudge`.
    Check,
    /// Frames came back after the nudge: keep normal light watch for the rest of the active window.
    Watch,
    /// Done for this start (non-Windows, restarting, native dialog shown, already without GPU, or quitting).
    Stop,
}

/// Native Windows + WebView2 controller snapshot captured on the UI thread.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct WinProbe {
    pub in_tray: bool,
    pub visible: bool,
    pub minimized: bool,
    pub maximized: bool,
    /// `Some(0)` = not cloaked; `Some(bits != 0)` = cloaked (e.g. another virtual desktop); `None` = query failed.
    pub cloaked: Option<u32>,
    pub occluded: Option<bool>,
    pub inner_size: Option<(u32, u32)>,
    pub controller_visible: Option<bool>,
    pub controller_bounds: Option<RectI>,
    pub gpu_exits: u32,
}

impl WinProbe {
    /// True when the window is genuinely not on screen for the player (hidden, tray, minimised, another virtual
    /// desktop, or fully covered by opaque windows above it).
    pub fn is_hidden_or_covered(&self) -> bool {
        self.in_tray
            || !self.visible
            || self.minimized
            || self.cloaked.is_some_and(|bits| bits != 0)
            || self.occluded == Some(true)
    }
}

/// Outcome of handling a `StallStage::Stalled` report.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum StallStep {
    Ignore(StallAction),
    /// First real stall while visible and uncovered: log ONE `render:` line and nudge controller once.
    Nudge,
    /// Frames stalled again after a nudge already ran this start: log and run guarded `--disable-gpu` fallback.
    Fallback,
}

/// Outcome of handling a `StallStage::AfterNudge` report.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum AfterNudgeStep {
    Ignore(StallAction),
    /// A frame arrived after the controller nudge: log recovery and keep watching in case it blacks out again.
    Resumed,
    /// The window became hidden/minimised/cloaked/occluded/in-tray during the 5 s check: do not fall back.
    HiddenDuringCheck,
    /// No frame arrived after the nudge while still visible and uncovered: run guarded `--disable-gpu` fallback.
    Fallback,
}

/// Outcome of a `GpuProcessExited` event as the second signal.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum GpuExitStep {
    /// Already done or page dead/quitting: nothing more.
    None,
    /// Wake the frontend watcher to probe a frame right away (even past the first 60 s).
    Probe,
    /// Repeated `GpuProcessExited` within [`GPU_EXIT_WINDOW`] while visible & uncovered, not yet nudged:
    /// nudge once and ask the frontend to confirm a frame (`afterNudge: true`).
    NudgeAndProbe,
    /// Repeated `GpuProcessExited` within [`GPU_EXIT_WINDOW`] after a nudge already ran while visible & uncovered:
    /// proceed to guarded `--disable-gpu` fallback.
    Fallback,
}

/// Per-start state machine keeping nudge and fallback strictly bounded (never a loop).
#[derive(Debug, Default)]
pub struct FrameWatch {
    pub nudged: bool,
    pub waiting_after_nudge: bool,
    pub fell_back: bool,
    pub gpu_exits_total: u32,
    recent_gpu_exits: Vec<Instant>,
}

impl FrameWatch {
    pub const fn new() -> Self {
        Self {
            nudged: false,
            waiting_after_nudge: false,
            fell_back: false,
            gpu_exits_total: 0,
            recent_gpu_exits: Vec::new(),
        }
    }

    pub fn on_stall(&mut self, probe: &WinProbe, page_dead_or_quitting: bool) -> StallStep {
        if page_dead_or_quitting || self.fell_back {
            return StallStep::Ignore(StallAction::Stop);
        }
        if self.waiting_after_nudge {
            return StallStep::Ignore(StallAction::Check);
        }
        if probe.is_hidden_or_covered() {
            return StallStep::Ignore(StallAction::Skip);
        }
        if !self.nudged {
            self.nudged = true;
            self.waiting_after_nudge = true;
            StallStep::Nudge
        } else {
            self.fell_back = true;
            StallStep::Fallback
        }
    }

    pub fn on_after_nudge(&mut self, resumed: bool, probe: &WinProbe, page_dead_or_quitting: bool) -> AfterNudgeStep {
        if page_dead_or_quitting || self.fell_back {
            self.waiting_after_nudge = false;
            return AfterNudgeStep::Ignore(StallAction::Stop);
        }
        if !self.waiting_after_nudge {
            return AfterNudgeStep::Ignore(StallAction::Watch);
        }
        self.waiting_after_nudge = false;
        if resumed {
            return AfterNudgeStep::Resumed;
        }
        if probe.is_hidden_or_covered() {
            return AfterNudgeStep::HiddenDuringCheck;
        }
        self.fell_back = true;
        AfterNudgeStep::Fallback
    }

    pub fn on_gpu_exit(&mut self, now: Instant, probe: Option<&WinProbe>, page_dead_or_quitting: bool) -> GpuExitStep {
        self.gpu_exits_total = self.gpu_exits_total.saturating_add(1);
        self.recent_gpu_exits.retain(|&t| now.saturating_duration_since(t) < GPU_EXIT_WINDOW);
        self.recent_gpu_exits.push(now);

        if page_dead_or_quitting || self.fell_back {
            return GpuExitStep::None;
        }
        if self.recent_gpu_exits.len() < 2 {
            return GpuExitStep::Probe;
        }
        if probe.is_none_or(WinProbe::is_hidden_or_covered) {
            return GpuExitStep::Probe;
        }
        if !self.nudged {
            self.nudged = true;
            self.waiting_after_nudge = true;
            GpuExitStep::NudgeAndProbe
        } else {
            self.waiting_after_nudge = false;
            self.fell_back = true;
            GpuExitStep::Fallback
        }
    }
}

/// Decision once frames did not recover (or `GpuProcessExited` repeated after nudge).
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum GpuFallback {
    /// Another exit, restart, update installer handoff, or fallback dialog already owns the window.
    Nothing,
    /// Already drawing without the GPU or already restarted once for this: log only, never loop.
    AlreadySoftware,
    /// The user explicitly forced GPU drawing (`--gpu-render` or `KILN_LAUNCHER_RENDER=gpu`): log only.
    UserAskedGpu,
    /// Safe to persist the version-tied marker and restart once without the GPU.
    Restart,
    /// Unsaved edits or active backend work forbid an automatic restart: persist marker and ask via native dialog.
    Ask { unsaved: bool, work_desc: String },
}

pub fn decide_gpu_fallback(
    choice: Option<&Choice>,
    already_restarted: bool,
    page_dead_or_quitting: bool,
    updating: bool,
    dialog_open: bool,
    unsaved: bool,
    work: &RunningWork,
) -> GpuFallback {
    if page_dead_or_quitting || updating || dialog_open {
        return GpuFallback::Nothing;
    }
    if already_restarted || choice.is_some_and(|c| c.mode == Mode::Software) {
        return GpuFallback::AlreadySoftware;
    }
    if choice.is_some_and(|c| c.mode == Mode::Gpu && c.why != Why::Default) {
        return GpuFallback::UserAskedGpu;
    }
    if unsaved || work.blocks_auto_restart() {
        return GpuFallback::Ask { unsaved, work_desc: work.describe() };
    }
    GpuFallback::Restart
}

// ---------------------------------------------------------------- sanitized one-line render: logs (zero paths/names)

/// Strict allowlist for `document.visibilityState` so arbitrary strings can never reach `launcher.log`.
pub fn sanitize_visibility_state(raw: &str) -> &'static str {
    match raw {
        "visible" => "visible",
        "hidden" => "hidden",
        "prerender" => "prerender",
        _ => "other",
    }
}

fn yn(b: bool) -> &'static str {
    if b { "yes" } else { "no" }
}

fn fmt_opt_yn(v: Option<bool>) -> &'static str {
    match v {
        Some(true) => "yes",
        Some(false) => "no",
        None => "not known",
    }
}

fn fmt_probe(p: &WinProbe) -> String {
    let bounds = match p.controller_bounds {
        Some(b) => format!("{},{} {}x{}", b.left, b.top, b.width(), b.height()),
        None => "not known".into(),
    };
    let inner = match p.inner_size {
        Some((w, h)) => format!("{w}x{h}"),
        None => "not known".into(),
    };
    let cloaked = match p.cloaked {
        Some(0) => "no".into(),
        Some(bits) => format!("yes (0x{bits:x})"),
        None => "not known".into(),
    };
    format!(
        "controller visible={}, bounds={}; window inner={}, visible={}, minimized={}, maximized={}, cloaked={}, occluded={}, tray={}; gpu exits={}",
        fmt_opt_yn(p.controller_visible),
        bounds,
        inner,
        yn(p.visible),
        yn(p.minimized),
        yn(p.maximized),
        cloaked,
        fmt_opt_yn(p.occluded),
        yn(p.in_tray),
        p.gpu_exits,
    )
}

/// One `render:` log line when animation frames stopped (or never arrived) on a shown Windows window.
/// Contains zero file paths, user names, or window titles.
pub fn says_stall(report: &FrameStallReport, probe: &WinProbe, next: &str) -> String {
    let vis = sanitize_visibility_state(&report.visibility_state);
    let head = if report.any_frame {
        "PROBLEM: animation frames stopped while the window is shown"
    } else {
        "PROBLEM: no animation frame arrived while the window is shown"
    };
    format!(
        "{head} (visibilityState={vis}, pageHidden={}, anyFrame={}, framesSeen={}; {}): {next}",
        yn(report.page_hidden),
        yn(report.any_frame),
        report.frames_seen,
        fmt_probe(probe),
    )
}

/// One `render:` log line for the post-nudge check result.
pub fn says_after_nudge(resumed: bool, report: &FrameStallReport, probe: &WinProbe, next: &str) -> String {
    let vis = sanitize_visibility_state(&report.visibility_state);
    let what = if resumed {
        "animation frames came back after nudging WebView2"
    } else {
        "PROBLEM: animation frames did not come back after nudging WebView2"
    };
    format!(
        "{what} (visibilityState={vis}, pageHidden={}; {}): {next}",
        yn(report.page_hidden),
        fmt_probe(probe),
    )
}

/// One `render:` log line when repeated `GpuProcessExited` events trigger recovery.
pub fn says_gpu_exit_recovery(probe: &WinProbe, next: &str) -> String {
    format!("PROBLEM: WebView2's GPU process exited repeatedly while the window is shown ({}): {next}", fmt_probe(probe))
}

/// One `render:` log line for the GPU-fallback outcome.
pub fn says_gpu_fallback(fb: &GpuFallback, marker_written: bool) -> String {
    match fb {
        GpuFallback::Nothing => "GPU fallback skipped (exit, update, or dialog already active)".into(),
        GpuFallback::AlreadySoftware => "already drawing without the GPU: not restarting again".into(),
        GpuFallback::UserAskedGpu => "not falling back without the GPU: GPU drawing was explicitly requested".into(),
        GpuFallback::Restart => {
            if marker_written {
                "remembered software mode for this WebView2 and GPU driver; restarting once without the GPU (--disable-gpu)".into()
            } else {
                "restarting once without the GPU (--disable-gpu; marker will be written once the data folder opens)".into()
            }
        }
        GpuFallback::Ask { unsaved, work_desc } => {
            let mut reasons = Vec::new();
            if *unsaved {
                reasons.push("unsaved changes");
            }
            if !work_desc.is_empty() {
                reasons.push(work_desc.as_str());
            }
            let why = if reasons.is_empty() { "active work".into() } else { reasons.join("; ") };
            let saved = if marker_written { "; next start will draw without the GPU" } else { "" };
            format!("not restarting automatically ({why}): asking the player to restart without the GPU{saved}")
        }
    }
}

// ---------------------------------------------------------------- Windows implementation

#[cfg(windows)]
mod win_impl {
    use super::*;
    use std::sync::atomic::{AtomicBool, Ordering};
    use std::sync::Mutex;
    use tauri::{Emitter, Manager};
    use windows::Win32::Foundation::{COLORREF, HWND, POINT, RECT};
    use windows::Win32::Graphics::Dwm::{DwmGetWindowAttribute, DWMWA_CLOAKED, DWMWA_EXTENDED_FRAME_BOUNDS};
    use windows::Win32::Graphics::Gdi::{
        ClientToScreen, EnumDisplayDevicesW, DISPLAY_DEVICEW, DISPLAY_DEVICE_ACTIVE, DISPLAY_DEVICE_MIRRORING_DRIVER,
    };
    use windows::Win32::UI::Controls::{
        TaskDialogIndirect, TASKDIALOGCONFIG, TASKDIALOGCONFIG_0, TASKDIALOG_BUTTON, TDF_ALLOW_DIALOG_CANCELLATION,
        TD_WARNING_ICON,
    };
    use windows::Win32::UI::WindowsAndMessaging::{
        GetClientRect, GetLayeredWindowAttributes, GetWindow, GetWindowLongW, GetWindowRect, IsIconic, IsWindowVisible,
        IsZoomed, MessageBoxW, SetWindowPos, GWL_EXSTYLE, GW_HWNDPREV, IDYES, LAYERED_WINDOW_ATTRIBUTES_FLAGS,
        LWA_ALPHA, LWA_COLORKEY, MB_DEFBUTTON2, MB_ICONWARNING, MB_YESNO, SWP_ASYNCWINDOWPOS, SWP_NOACTIVATE,
        SWP_NOZORDER, WS_EX_LAYERED, WS_EX_TRANSPARENT,
    };
    use windows_core::{BOOL, PCWSTR};

    static WATCH: Mutex<FrameWatch> = Mutex::new(FrameWatch::new());
    static ASK_OPEN: AtomicBool = AtomicBool::new(false);

    fn log(msg: &str) {
        crate::commands::app::launcher_log("render", msg);
    }

    fn wide(s: &str) -> Vec<u16> {
        s.encode_utf16().chain([0]).collect()
    }

    fn rect_to_i(r: RECT) -> RectI {
        RectI::new(r.left, r.top, r.right, r.bottom)
    }

    // ---- cheap read-only GPU driver version via EnumDisplayDevicesW + HKLM display class registry ----

    type Hkey = *mut core::ffi::c_void;
    // winreg.h: `((HKEY)(ULONG_PTR)((LONG)0x80000002))` — sign-extended from 32-bit LONG to 64-bit handle!
    const HKEY_LOCAL_MACHINE: Hkey = (0x8000_0002u32 as i32 as isize) as Hkey;
    const KEY_READ: u32 = 0x0002_0019;
    const KEY_WOW64_64KEY: u32 = 0x0100;
    const REG_SZ: u32 = 1;
    const REG_EXPAND_SZ: u32 = 2;

    #[link(name = "advapi32")]
    unsafe extern "system" {
        fn RegOpenKeyExW(hkey: Hkey, subkey: *const u16, options: u32, sam: u32, result: *mut Hkey) -> i32;
        fn RegEnumKeyExW(
            hkey: Hkey,
            index: u32,
            name: *mut u16,
            name_len: *mut u32,
            reserved: *mut u32,
            class: *mut u16,
            class_len: *mut u32,
            last_write: *mut core::ffi::c_void,
        ) -> i32;
        fn RegQueryValueExW(
            hkey: Hkey,
            value_name: *const u16,
            reserved: *mut u32,
            kind: *mut u32,
            data: *mut u8,
            data_len: *mut u32,
        ) -> i32;
        fn RegCloseKey(hkey: Hkey) -> i32;
    }

    pub(super) struct RegKey(Hkey);
    impl Drop for RegKey {
        fn drop(&mut self) {
            if !self.0.is_null() {
                // SAFETY: handle opened by RegOpenKeyExW and closed once here.
                unsafe { RegCloseKey(self.0) };
            }
        }
    }

    pub(super) fn open_hklm(subkey: &str) -> Option<RegKey> {
        let w = wide(subkey);
        let mut h: Hkey = core::ptr::null_mut();
        // SAFETY: NUL-terminated UTF-16 path; read-only access.
        let rc = unsafe { RegOpenKeyExW(HKEY_LOCAL_MACHINE, w.as_ptr(), 0, KEY_READ | KEY_WOW64_64KEY, &mut h) };
        (rc == 0 && !h.is_null()).then_some(RegKey(h))
    }

    fn open_subkey(parent: &RegKey, subkey: &str) -> Option<RegKey> {
        let w = wide(subkey);
        let mut h: Hkey = core::ptr::null_mut();
        // SAFETY: parent handle is valid; w is NUL-terminated UTF-16.
        let rc = unsafe { RegOpenKeyExW(parent.0, w.as_ptr(), 0, KEY_READ | KEY_WOW64_64KEY, &mut h) };
        (rc == 0 && !h.is_null()).then_some(RegKey(h))
    }

    fn read_reg_string(key: &RegKey, name: &str) -> Option<String> {
        let w = wide(name);
        let mut kind = 0u32;
        let mut buf = [0u16; 256];
        let mut bytes = (buf.len() * 2) as u32;
        // SAFETY: buf is valid for `bytes` bytes; RegQueryValueExW writes at most `bytes`.
        let rc = unsafe {
            RegQueryValueExW(key.0, w.as_ptr(), core::ptr::null_mut(), &mut kind, buf.as_mut_ptr().cast(), &mut bytes)
        };
        if rc != 0 || (kind != REG_SZ && kind != REG_EXPAND_SZ) {
            return None;
        }
        let units = (bytes as usize) / 2;
        let slice = &buf[..units.min(buf.len())];
        let end = slice.iter().position(|&c| c == 0).unwrap_or(slice.len());
        Some(String::from_utf16_lossy(&slice[..end]))
    }

    fn active_display_pci_ids() -> Vec<String> {
        let mut ids = Vec::new();
        for i in 0..32u32 {
            let mut dev = DISPLAY_DEVICEW { cb: core::mem::size_of::<DISPLAY_DEVICEW>() as u32, ..Default::default() };
            // SAFETY: `cb` initialized to struct size.
            if !unsafe { EnumDisplayDevicesW(PCWSTR::null(), i, &mut dev, 0) }.as_bool() {
                break;
            }
            let flags = dev.StateFlags;
            if (flags & DISPLAY_DEVICE_ACTIVE).0 == 0 || (flags & DISPLAY_DEVICE_MIRRORING_DRIVER).0 != 0 {
                continue;
            }
            let end = dev.DeviceID.iter().position(|&c| c == 0).unwrap_or(dev.DeviceID.len());
            let dev_id = String::from_utf16_lossy(&dev.DeviceID[..end]);
            if let Some(pci) = extract_pci_id(&dev_id)
                && !ids.contains(&pci)
            {
                ids.push(pci);
            }
        }
        ids
    }

    /// Reads the active display adapter driver version(s) cheaply from the Windows registry without initializing DXGI,
    /// D3D, or the GPU driver. Returns a sanitized `"ven:dev=ver"` string or `None` if unavailable (e.g. under Wine).
    pub fn read_gpu_driver() -> Option<String> {
        const DISPLAY_CLASS: &str = r"SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}";
        let root = open_hklm(DISPLAY_CLASS)?;
        let active_pci = active_display_pci_ids();
        let mut entries = Vec::new();
        for idx in 0..64u32 {
            let mut name_buf = [0u16; 64];
            let mut name_len = name_buf.len() as u32;
            // SAFETY: valid open key and buffer of `name_len` UTF-16 units.
            let rc = unsafe {
                RegEnumKeyExW(
                    root.0,
                    idx,
                    name_buf.as_mut_ptr(),
                    &mut name_len,
                    core::ptr::null_mut(),
                    core::ptr::null_mut(),
                    core::ptr::null_mut(),
                    core::ptr::null_mut(),
                )
            };
            if rc != 0 {
                break;
            }
            let sub_name = String::from_utf16_lossy(&name_buf[..(name_len as usize).min(name_buf.len())]);
            if sub_name.len() != 4 || !sub_name.bytes().all(|b| b.is_ascii_digit()) {
                continue;
            }
            let Some(sub) = open_subkey(&root, &sub_name) else { continue };
            let Some(ver) = read_reg_string(&sub, "DriverVersion").and_then(|v| sanitize_driver_version(&v)) else {
                continue;
            };
            let pci = read_reg_string(&sub, "MatchingDeviceId").and_then(|m| extract_pci_id(&m));
            entries.push((pci, ver));
        }
        select_gpu_driver_signature(&active_pci, &entries)
    }

    // ---- WebView2 controller sync & nudge (UI thread) ----

    fn window_hwnd_raw<R: tauri::Runtime>(w: &tauri::WebviewWindow<R>) -> Option<usize> {
        w.hwnd().ok().map(|h| h.0 as usize)
    }

    /// Syncs the WebView2 controller's visibility, bounds, container HWND size, and parent position right after
    /// `w.show()` (fixes wry 0.57 creating the controller while `defer_show`'s parent HWND is hidden and ignoring
    /// `WM_SHOWWINDOW`).
    pub fn sync_webview_after_show<R: tauri::Runtime>(w: &tauri::WebviewWindow<R>) {
        let Some(parent_raw) = window_hwnd_raw(w) else { return };
        let _ = w.with_webview(move |pw| {
            let parent_hwnd = HWND(parent_raw as *mut core::ffi::c_void);
            let controller = pw.controller();
            let mut client = RECT::default();
            // SAFETY: UI thread; valid top-level HWND and COM controller.
            unsafe {
                let _ = controller.SetIsVisible(true);
                if GetClientRect(parent_hwnd, &mut client).is_ok() {
                    let width = (client.right - client.left).max(0);
                    let height = (client.bottom - client.top).max(0);
                    let target = RECT { left: 0, top: 0, right: width, bottom: height };
                    let _ = controller.SetBounds(target);
                    let mut container = HWND::default();
                    if controller.ParentWindow(&mut container).is_ok() && !container.0.is_null() {
                        let _ = SetWindowPos(
                            container,
                            None,
                            0,
                            0,
                            width,
                            height,
                            SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE | SWP_NOZORDER,
                        );
                    }
                }
                let _ = controller.NotifyParentWindowPositionChanged();
            }
        });
    }

    /// One-shot WebView2 controller nudge on the UI thread: toggles `SetIsVisible(false)` -> `SetIsVisible(true)`,
    /// re-applies bounds to the parent client rect + container HWND, and calls `NotifyParentWindowPositionChanged`.
    fn nudge_webview(w: &tauri::WebviewWindow) -> bool {
        let Some(parent_raw) = window_hwnd_raw(w) else { return false };
        let (tx, rx) = std::sync::mpsc::sync_channel(1);
        if w.with_webview(move |pw| {
            let parent_hwnd = HWND(parent_raw as *mut core::ffi::c_void);
            let controller = pw.controller();
            let mut client = RECT::default();
            // SAFETY: Tauri runs this closure on WebView2's UI thread.
            unsafe {
                let _ = controller.SetIsVisible(false);
                let _ = controller.SetIsVisible(true);
                if GetClientRect(parent_hwnd, &mut client).is_ok() {
                    let width = (client.right - client.left).max(0);
                    let height = (client.bottom - client.top).max(0);
                    let target = RECT { left: 0, top: 0, right: width, bottom: height };
                    let _ = controller.SetBounds(target);
                    let mut container = HWND::default();
                    if controller.ParentWindow(&mut container).is_ok() && !container.0.is_null() {
                        let _ = SetWindowPos(
                            container,
                            None,
                            0,
                            0,
                            width,
                            height,
                            SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE | SWP_NOZORDER,
                        );
                    }
                }
                let _ = controller.NotifyParentWindowPositionChanged();
            }
            let _ = tx.send(true);
        })
        .is_err()
        {
            return false;
        }
        rx.recv_timeout(Duration::from_secs(2)).unwrap_or(false)
    }

    // ---- Win32 window + WebView2 controller probe ----

    fn dwm_cloaked(hwnd: HWND) -> Option<u32> {
        let mut cloaked = 0u32;
        // SAFETY: `cloaked` is a valid u32 buffer matching DWMWA_CLOAKED.
        unsafe {
            DwmGetWindowAttribute(
                hwnd,
                DWMWA_CLOAKED,
                (&mut cloaked as *mut u32).cast(),
                core::mem::size_of::<u32>() as u32,
            )
            .ok()
            .map(|()| cloaked)
        }
    }

    fn window_frame_rect(hwnd: HWND) -> Option<RectI> {
        let mut rect = RECT::default();
        // SAFETY: `rect` matches DWMWA_EXTENDED_FRAME_BOUNDS / GetWindowRect.
        if unsafe {
            DwmGetWindowAttribute(
                hwnd,
                DWMWA_EXTENDED_FRAME_BOUNDS,
                (&mut rect as *mut RECT).cast(),
                core::mem::size_of::<RECT>() as u32,
            )
        }
        .is_ok()
        {
            return Some(rect_to_i(rect));
        }
        unsafe { GetWindowRect(hwnd, &mut rect) }.ok().map(|()| rect_to_i(rect))
    }

    fn client_screen_rect(hwnd: HWND) -> Option<RectI> {
        let mut client = RECT::default();
        // SAFETY: valid HWND and RECT/POINT buffers.
        unsafe { GetClientRect(hwnd, &mut client) }.ok()?;
        let mut tl = POINT { x: client.left, y: client.top };
        let mut br = POINT { x: client.right, y: client.bottom };
        if !unsafe { ClientToScreen(hwnd, &mut tl) }.as_bool() || !unsafe { ClientToScreen(hwnd, &mut br) }.as_bool() {
            return None;
        }
        Some(RectI::new(tl.x, tl.y, br.x, br.y))
    }

    fn is_opaque_occluder(hwnd: HWND) -> bool {
        // SAFETY: read-only Win32 queries on an enumerated top-level HWND; never reads titles or process names.
        unsafe {
            if !IsWindowVisible(hwnd).as_bool() || IsIconic(hwnd).as_bool() {
                return false;
            }
            if dwm_cloaked(hwnd).is_some_and(|c| c != 0) {
                return false;
            }
            let ex = GetWindowLongW(hwnd, GWL_EXSTYLE) as u32;
            if (ex & WS_EX_TRANSPARENT.0) != 0 {
                return false;
            }
            if (ex & WS_EX_LAYERED.0) != 0 {
                let mut key = COLORREF::default();
                let mut alpha = 0u8;
                let mut flags = LAYERED_WINDOW_ATTRIBUTES_FLAGS::default();
                // Per-pixel alpha windows (UpdateLayeredWindow: overlays, widgets) fail GetLayeredWindowAttributes:
                // skip them so translucent overlays never falsely mark Kiln occluded.
                if GetLayeredWindowAttributes(hwnd, Some(&mut key), Some(&mut alpha), Some(&mut flags)).is_err() {
                    return false;
                }
                if (flags.0 & LWA_COLORKEY.0) != 0 {
                    return false;
                }
                if (flags.0 & LWA_ALPHA.0) != 0 && alpha < 255 {
                    return false;
                }
            }
            true
        }
    }

    fn compute_occluded(hwnd: HWND) -> Option<bool> {
        let target = client_screen_rect(hwnd)?;
        if target.is_empty() {
            return Some(false);
        }
        let mut covering = Vec::new();
        let mut cur = hwnd;
        for _ in 0..256 {
            // SAFETY: Z-order walk bounded to 256 windows.
            let Ok(prev) = (unsafe { GetWindow(cur, GW_HWNDPREV) }) else {
                break;
            };
            if prev.0.is_null() || prev == cur {
                break;
            }
            cur = prev;
            if is_opaque_occluder(cur)
                && let Some(r) = window_frame_rect(cur)
                && !r.is_empty()
            {
                covering.push(r);
            }
        }
        Some(is_rect_occluded(target, &covering))
    }

    fn probe_window_and_webview(app: &tauri::AppHandle, w: &tauri::WebviewWindow) -> Option<WinProbe> {
        let hwnd_raw = window_hwnd_raw(w)?;
        let in_tray = crate::tray::hidden(app);
        let gpu_exits = WATCH.lock().unwrap_or_else(|e| e.into_inner()).gpu_exits_total;
        let (tx, rx) = std::sync::mpsc::sync_channel(1);
        if w.with_webview(move |pw| {
            let hwnd = HWND(hwnd_raw as *mut core::ffi::c_void);
            let controller = pw.controller();
            // SAFETY: Tauri runs this closure on the UI thread; all queries are read-only and read zero titles/paths.
            let (visible, minimized, maximized, inner_size, cloaked, occluded, controller_visible, controller_bounds) =
                unsafe {
                    let visible = IsWindowVisible(hwnd).as_bool();
                    let minimized = IsIconic(hwnd).as_bool();
                    let maximized = IsZoomed(hwnd).as_bool();
                    let mut client = RECT::default();
                    let inner_size = GetClientRect(hwnd, &mut client)
                        .ok()
                        .map(|()| ((client.right - client.left).max(0) as u32, (client.bottom - client.top).max(0) as u32));
                    let cloaked = dwm_cloaked(hwnd);
                    let occluded = if visible && !minimized && cloaked.unwrap_or(0) == 0 {
                        compute_occluded(hwnd)
                    } else {
                        None
                    };
                    let mut ctrl_vis = BOOL(0);
                    let controller_visible = controller.IsVisible(&mut ctrl_vis).ok().map(|()| ctrl_vis.as_bool());
                    let mut bounds = RECT::default();
                    let controller_bounds = controller.Bounds(&mut bounds).ok().map(|()| rect_to_i(bounds));
                    (visible, minimized, maximized, inner_size, cloaked, occluded, controller_visible, controller_bounds)
                };
            let _ = tx.send(WinProbe {
                in_tray,
                visible,
                minimized,
                maximized,
                cloaked,
                occluded,
                inner_size,
                controller_visible,
                controller_bounds,
                gpu_exits,
            });
        })
        .is_err()
        {
            return None;
        }
        rx.recv_timeout(Duration::from_secs(2)).ok()
    }

    // ---- command entry point & GPU-exit second signal ----

    pub fn report_stall(app: &tauri::AppHandle, w: &tauri::WebviewWindow, report: FrameStallReport) -> StallAction {
        if w.label() != "main" {
            return StallAction::Stop;
        }
        let Some(probe) = probe_window_and_webview(app, w) else {
            return StallAction::Skip;
        };
        let (dead_or_quitting, updating, _) = crate::webproc::lifecycle_flags();
        let blocked = dead_or_quitting || updating;

        match report.stage {
            StallStage::Stalled => {
                let step = WATCH.lock().unwrap_or_else(|e| e.into_inner()).on_stall(&probe, blocked);
                match step {
                    StallStep::Ignore(act) => act,
                    StallStep::Nudge => {
                        log(&says_stall(&report, &probe, "nudging WebView2 controller once"));
                        if nudge_webview(w) {
                            StallAction::Check
                        } else {
                            // If we couldn't even dispatch the nudge, let the post-nudge check or next step handle it.
                            WATCH.lock().unwrap_or_else(|e| e.into_inner()).waiting_after_nudge = false;
                            StallAction::Skip
                        }
                    }
                    StallStep::Fallback => {
                        log(&says_stall(
                            &report,
                            &probe,
                            "frames stopped again after earlier controller nudge; switching to software mode",
                        ));
                        run_gpu_fallback(app);
                        StallAction::Stop
                    }
                }
            }
            StallStage::AfterNudge => {
                let resumed = report.resumed.unwrap_or(false);
                let step = WATCH.lock().unwrap_or_else(|e| e.into_inner()).on_after_nudge(resumed, &probe, blocked);
                match step {
                    AfterNudgeStep::Ignore(act) => act,
                    AfterNudgeStep::Resumed => {
                        log(&says_after_nudge(true, &report, &probe, "continuing with GPU drawing"));
                        StallAction::Watch
                    }
                    AfterNudgeStep::HiddenDuringCheck => StallAction::Skip,
                    AfterNudgeStep::Fallback => {
                        log(&says_after_nudge(false, &report, &probe, "falling back without the GPU"));
                        run_gpu_fallback(app);
                        StallAction::Stop
                    }
                }
            }
        }
    }

    /// Second signal from `webproc.rs` when `ProcessFailed` reports `GpuProcessExited`.
    pub fn on_gpu_process_exited(app: &tauri::AppHandle, now: Instant) {
        let probe = app.get_webview_window("main").and_then(|w| probe_window_and_webview(app, &w));
        let (dead_or_quitting, updating, _) = crate::webproc::lifecycle_flags();
        let step = WATCH
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .on_gpu_exit(now, probe.as_ref(), dead_or_quitting || updating);
        match step {
            GpuExitStep::None => {}
            GpuExitStep::Probe => {
                let _ = app.emit(crate::events::RENDER_PROBE, serde_json::json!({ "afterNudge": false }));
            }
            GpuExitStep::NudgeAndProbe => {
                if let Some(p) = &probe {
                    log(&says_gpu_exit_recovery(p, "nudging WebView2 controller once and checking frames"));
                }
                let nudged = app.get_webview_window("main").is_some_and(|w| nudge_webview(&w));
                if nudged {
                    let _ = app.emit(crate::events::RENDER_PROBE, serde_json::json!({ "afterNudge": true }));
                } else {
                    WATCH.lock().unwrap_or_else(|e| e.into_inner()).waiting_after_nudge = false;
                    let _ = app.emit(crate::events::RENDER_PROBE, serde_json::json!({ "afterNudge": false }));
                }
            }
            GpuExitStep::Fallback => {
                if let Some(p) = &probe {
                    log(&says_gpu_exit_recovery(p, "falling back without the GPU"));
                }
                run_gpu_fallback(app);
            }
        }
    }

    // ---- guarded one-shot --disable-gpu restart & native Windows question ----

    fn persist_auto_marker() -> bool {
        let why = "The launcher turned this on by itself: the window stopped drawing frames with GPU acceleration";
        match crate::render::win_write_auto_marker(why) {
            Ok(written) => written,
            Err(e) => {
                log(&format!("could not write software-render marker: {}", e.message));
                false
            }
        }
    }

    fn run_gpu_fallback(app: &tauri::AppHandle) {
        let work = crate::webproc::current_running_work();
        let (dead_or_quitting, updating, webproc_dialog) = crate::webproc::lifecycle_flags();
        let dialog_open = webproc_dialog || ASK_OPEN.load(Ordering::SeqCst);
        let unsaved = crate::webproc::unsaved();
        let fb = decide_gpu_fallback(
            crate::render::choice(),
            crate::render::win_restarted(),
            dead_or_quitting,
            updating,
            dialog_open,
            unsaved,
            &work,
        );
        match &fb {
            GpuFallback::Nothing => {}
            GpuFallback::AlreadySoftware | GpuFallback::UserAskedGpu => {
                log(&says_gpu_fallback(&fb, false));
            }
            GpuFallback::Restart => {
                let written = persist_auto_marker();
                log(&says_gpu_fallback(&fb, written));
                let app = app.clone();
                let _ = std::thread::Builder::new().name("kiln-gpu-restart".into()).spawn(move || {
                    restart_without_gpu(&app, false, false, written);
                });
            }
            GpuFallback::Ask { unsaved, work_desc } => {
                let written = persist_auto_marker();
                log(&says_gpu_fallback(&fb, written));
                ask_restart_without_gpu(app, *unsaved, work_desc.clone(), written, None);
            }
        }
    }

    fn restart_without_gpu(app: &tauri::AppHandle, manual: bool, allow_unsaved: bool, marker_written: bool) {
        let args = crate::webproc::restart_args(&std::env::args_os().skip(1).collect::<Vec<_>>());
        let work = crate::webproc::current_running_work();
        if !crate::webproc::reserve_gpu_fallback_exit(manual, &work, allow_unsaved) {
            let (dead_or_quitting, updating, _) = crate::webproc::lifecycle_flags();
            if dead_or_quitting || updating {
                return;
            }
            let note = if manual {
                Some("Kiln is still working. Wait for it to finish, then choose Restart without GPU again.".to_string())
            } else {
                None
            };
            log("the launcher has unsaved changes or active work. Asking the player before restarting without the GPU.");
            ask_restart_without_gpu(app, crate::webproc::unsaved(), work.describe(), marker_written, note);
            return;
        }
        let child = std::env::current_exe().and_then(|exe| {
            let mut cmd = std::process::Command::new(exe);
            cmd.args(args).env(crate::render::RESTARTED, std::process::id().to_string());
            if let Some(user_args) = crate::render::win_user_browser_args() {
                cmd.env(crate::render::WEBVIEW2_ARGS_ENV, user_args);
            }
            cmd.spawn()
        });
        match child {
            Ok(_) => {
                log("started the replacement launcher without the GPU. It will wait for this launcher to exit.");
                crate::webproc::exit_failsafe();
                app.exit(0);
            }
            Err(e) => {
                crate::webproc::abort_gpu_fallback_exit();
                log(&format!("PROBLEM: could not restart the launcher without the GPU ({:?}).", e.kind()));
                ask_restart_without_gpu(
                    app,
                    crate::webproc::unsaved(),
                    work.describe(),
                    marker_written,
                    Some("Could not restart the launcher automatically. Close and open Kiln again to draw without the GPU.".into()),
                );
            }
        }
    }

    fn ask_body(unsaved: bool, work_desc: &str, marker_written: bool, note: Option<&str>) -> String {
        let mut parts = vec![
            "The launcher's window stopped drawing with GPU acceleration, and nudging the window did not bring the picture back. \
             Restarting without the GPU avoids this."
                .to_string(),
        ];
        if unsaved {
            parts.push("You have unsaved changes. Restarting now will discard them.".into());
        }
        if !work_desc.is_empty() {
            parts.push(format!("Kiln currently has active work ({work_desc}), so it did not restart on its own."));
        }
        if marker_written {
            parts.push("If you keep waiting, the next time you open Kiln it will start without the GPU automatically.".into());
        }
        if let Some(extra) = note
            && !extra.is_empty()
        {
            parts.push(extra.to_string());
        }
        parts.join("\n\n")
    }

    fn ask_restart_without_gpu(
        app: &tauri::AppHandle,
        unsaved: bool,
        work_desc: String,
        marker_written: bool,
        note: Option<String>,
    ) {
        if ASK_OPEN.swap(true, Ordering::SeqCst) {
            return;
        }
        let app = app.clone();
        let spawn = std::thread::Builder::new().name("kiln-gpu-ask".into()).spawn(move || {
            let body = ask_body(unsaved, &work_desc, marker_written, note.as_deref());
            let restart = show_native_question("The launcher's window stopped drawing.", &body);
            ASK_OPEN.store(false, Ordering::SeqCst);
            if restart {
                log("the player chose \"Restart without GPU\"");
                restart_without_gpu(&app, true, true, marker_written);
            } else {
                log("the player chose \"Keep waiting\"");
            }
        });
        if spawn.is_err() {
            ASK_OPEN.store(false, Ordering::SeqCst);
        }
    }

    /// Shows a native Windows question off the UI thread. Default button is always "Keep waiting" so an accidental
    /// Enter never discards unsaved edits or interrupts running work.
    fn show_native_question(instruction: &str, body: &str) -> bool {
        const ID_RESTART: i32 = 200;
        const ID_WAIT: i32 = 201;
        let app_title_w = wide("Kiln Launcher");
        let title_w = wide(instruction);
        let body_w = wide(body);
        let restart_w = wide("Restart without GPU");
        let wait_w = wide("Keep waiting");
        let buttons = [
            TASKDIALOG_BUTTON { nButtonID: ID_RESTART, pszButtonText: PCWSTR(restart_w.as_ptr()) },
            TASKDIALOG_BUTTON { nButtonID: ID_WAIT, pszButtonText: PCWSTR(wait_w.as_ptr()) },
        ];
        let mut cfg = TASKDIALOGCONFIG::default();
        cfg.cbSize = core::mem::size_of::<TASKDIALOGCONFIG>() as u32;
        cfg.hwndParent = HWND::default();
        cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION;
        cfg.pszWindowTitle = PCWSTR(app_title_w.as_ptr());
        cfg.Anonymous1 = TASKDIALOGCONFIG_0 { pszMainIcon: TD_WARNING_ICON };
        cfg.pszMainInstruction = PCWSTR(title_w.as_ptr());
        cfg.pszContent = PCWSTR(body_w.as_ptr());
        cfg.cButtons = buttons.len() as u32;
        cfg.pButtons = buttons.as_ptr();
        cfg.nDefaultButton = ID_WAIT;
        let mut clicked = 0i32;
        // SAFETY: all wide buffers and `buttons` live across TaskDialogIndirect.
        if unsafe { TaskDialogIndirect(&cfg, Some(&mut clicked), None, None) }.is_ok() {
            return clicked == ID_RESTART;
        }
        let msg = wide(&format!("{instruction}\n\n{body}\n\nChoose Yes to restart without the GPU, or No to keep waiting."));
        // SAFETY: both wide buffers are NUL-terminated and live across MessageBoxW.
        let r = unsafe {
            MessageBoxW(None, PCWSTR(msg.as_ptr()), PCWSTR(app_title_w.as_ptr()), MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2)
        };
        r == IDYES
    }
}

#[cfg(windows)]
pub use win_impl::{on_gpu_process_exited, read_gpu_driver, report_stall, sync_webview_after_show};

#[cfg(not(windows))]
pub fn sync_webview_after_show<R: tauri::Runtime>(_w: &tauri::WebviewWindow<R>) {}

#[cfg(not(windows))]
pub fn report_stall(_app: &tauri::AppHandle, _w: &tauri::WebviewWindow, _report: FrameStallReport) -> StallAction {
    StallAction::Stop
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn occlusion_geometry_handles_uncovered_partial_single_and_tiled_covers() {
        let target = RectI::new(100, 100, 900, 700);
        // Empty target or no covers
        assert!(!is_rect_occluded(RectI::new(10, 10, 10, 10), &[RectI::new(0, 0, 100, 100)]));
        assert!(!is_rect_occluded(target, &[]));
        // Disjoint cover
        assert!(!is_rect_occluded(target, &[RectI::new(0, 0, 50, 50)]));
        // Single full cover
        assert!(is_rect_occluded(target, &[RectI::new(0, 0, 1920, 1080)]));
        // Partial cover leaves pixels exposed
        assert!(!is_rect_occluded(target, &[RectI::new(100, 100, 500, 700)]));
        // Two tiled halves cover 100%
        assert!(is_rect_occluded(
            target,
            &[RectI::new(100, 100, 500, 700), RectI::new(500, 100, 900, 700)]
        ));
        // Four quadrants cover 100%, missing 1 px strip does not
        assert!(is_rect_occluded(
            target,
            &[
                RectI::new(100, 100, 500, 400),
                RectI::new(500, 100, 900, 400),
                RectI::new(100, 400, 500, 700),
                RectI::new(500, 400, 900, 700),
            ]
        ));
        assert!(!is_rect_occluded(
            target,
            &[
                RectI::new(100, 100, 500, 400),
                RectI::new(501, 100, 900, 400),
                RectI::new(100, 400, 500, 700),
                RectI::new(500, 400, 900, 700),
            ]
        ));
    }

    #[test]
    fn driver_version_and_pci_sanitization_rejects_arbitrary_strings() {
        assert_eq!(sanitize_driver_version("32.0.13031.3015").as_deref(), Some("32.0.13031.3015"));
        assert_eq!(sanitize_driver_version(" 31.0.24002.92 ").as_deref(), Some("31.0.24002.92"));
        assert_eq!(sanitize_driver_version("1.2").as_deref(), Some("1.2"));
        assert_eq!(sanitize_driver_version("1"), None);
        assert_eq!(sanitize_driver_version("32.0.13031.3015 Alice"), None);
        assert_eq!(sanitize_driver_version(r"C:\Users\Alice\driver"), None);

        assert_eq!(extract_pci_id(r"PCI\VEN_1002&DEV_7550&SUBSYS_00001002&REV_C0").as_deref(), Some("1002:7550"));
        assert_eq!(extract_pci_id(r"pci\ven_10de&dev_2684").as_deref(), Some("10de:2684"));
        assert_eq!(extract_pci_id("VEN_ZZZZ&DEV_1234"), None);
        assert_eq!(extract_pci_id("Alice's GPU"), None);

        let entries = vec![
            (Some("1002:7550".into()), "32.0.13031.3015".into()),
            (Some("1002:164e".into()), "31.0.24002.92".into()),
        ];
        assert_eq!(
            select_gpu_driver_signature(&["1002:7550".into()], &entries).as_deref(),
            Some("1002:7550=32.0.13031.3015")
        );
        // Falls back to all entries when no active PCI matches
        assert_eq!(
            select_gpu_driver_signature(&[], &entries).as_deref(),
            Some("1002:164e=31.0.24002.92, 1002:7550=32.0.13031.3015")
        );
    }

    fn shown_probe() -> WinProbe {
        WinProbe {
            in_tray: false,
            visible: true,
            minimized: false,
            maximized: false,
            cloaked: Some(0),
            occluded: Some(false),
            inner_size: Some((1280, 800)),
            controller_visible: Some(true),
            controller_bounds: Some(RectI::new(0, 0, 1280, 800)),
            gpu_exits: 0,
        }
    }

    #[test]
    fn frame_watch_ignores_hidden_minimized_tray_cloaked_and_occluded_windows() {
        for (name, probe) in [
            ("in tray", WinProbe { in_tray: true, ..shown_probe() }),
            ("not visible", WinProbe { visible: false, ..shown_probe() }),
            ("minimized", WinProbe { minimized: true, ..shown_probe() }),
            ("cloaked virtual desktop", WinProbe { cloaked: Some(2), ..shown_probe() }),
            ("occluded", WinProbe { occluded: Some(true), ..shown_probe() }),
        ] {
            let mut w = FrameWatch::new();
            assert_eq!(w.on_stall(&probe, false), StallStep::Ignore(StallAction::Skip), "{name}");
            assert!(!w.nudged && !w.fell_back, "{name} must not consume nudge or fallback");
        }
    }

    #[test]
    fn frame_watch_nudges_once_then_falls_back_if_frames_do_not_return() {
        let mut w = FrameWatch::new();
        let p = shown_probe();
        assert_eq!(w.on_stall(&p, false), StallStep::Nudge);
        assert!(w.nudged && w.waiting_after_nudge);
        // Duplicate stall while checking stays in Check without re-nudging
        assert_eq!(w.on_stall(&p, false), StallStep::Ignore(StallAction::Check));
        // Frames did not return -> fallback
        assert_eq!(w.on_after_nudge(false, &p, false), AfterNudgeStep::Fallback);
        assert!(w.fell_back && !w.waiting_after_nudge);
        // Further stalls never loop
        assert_eq!(w.on_stall(&p, false), StallStep::Ignore(StallAction::Stop));
    }

    #[test]
    fn frame_watch_handles_temporary_nudge_recovery_and_hidden_during_check() {
        // Case 1: Nudge works temporarily, then window blacks out again -> falls back without nudging twice
        let mut w = FrameWatch::new();
        let p = shown_probe();
        assert_eq!(w.on_stall(&p, false), StallStep::Nudge);
        assert_eq!(w.on_after_nudge(true, &p, false), AfterNudgeStep::Resumed);
        assert!(w.nudged && !w.fell_back);
        assert_eq!(w.on_stall(&p, false), StallStep::Fallback);
        assert!(w.fell_back);

        // Case 2: User minimizes during the 5 s post-nudge check -> must NOT falsely fall back
        let mut w = FrameWatch::new();
        assert_eq!(w.on_stall(&p, false), StallStep::Nudge);
        let minimized = WinProbe { minimized: true, ..p };
        assert_eq!(w.on_after_nudge(false, &minimized, false), AfterNudgeStep::HiddenDuringCheck);
        assert!(!w.fell_back && !w.waiting_after_nudge);
    }

    #[test]
    fn gpu_process_exited_acts_as_second_signal_without_looping() {
        let t = Instant::now();
        let p = shown_probe();
        let mut w = FrameWatch::new();
        // First exit: immediately probes frontend (even past minute 1)
        assert_eq!(w.on_gpu_exit(t, Some(&p), false), GpuExitStep::Probe);
        assert_eq!(w.gpu_exits_total, 1);
        // Second exit within 60 s while visible: nudges once and asks frontend for post-nudge check
        assert_eq!(w.on_gpu_exit(t + Duration::from_secs(5), Some(&p), false), GpuExitStep::NudgeAndProbe);
        assert!(w.nudged && w.waiting_after_nudge);
        // Third exit within 60 s after nudge: falls back
        assert_eq!(w.on_gpu_exit(t + Duration::from_secs(10), Some(&p), false), GpuExitStep::Fallback);
        assert!(w.fell_back);
        // Subsequent exits do nothing
        assert_eq!(w.on_gpu_exit(t + Duration::from_secs(12), Some(&p), false), GpuExitStep::None);

        // Repeated exits while minimized never nudge or fall back
        let mut w2 = FrameWatch::new();
        let min = WinProbe { minimized: true, ..p };
        assert_eq!(w2.on_gpu_exit(t, Some(&min), false), GpuExitStep::Probe);
        assert_eq!(w2.on_gpu_exit(t + Duration::from_secs(3), Some(&min), false), GpuExitStep::Probe);
        assert!(!w2.nudged && !w2.fell_back);
    }

    #[test]
    fn gpu_fallback_respects_all_guards_user_choices_and_loop_prevention() {
        let default_gpu = Choice { mode: Mode::Gpu, why: Why::Default, ignored: None };
        let user_gpu = Choice { mode: Mode::Gpu, why: Why::Argument, ignored: None };
        let sw = Choice { mode: Mode::Software, why: Why::Restart, ignored: None };
        let idle = RunningWork::default();

        // Clean default GPU start: auto-restarts once
        assert_eq!(decide_gpu_fallback(Some(&default_gpu), false, false, false, false, false, &idle), GpuFallback::Restart);
        // Already restarted or already in software mode: never loops
        assert_eq!(decide_gpu_fallback(Some(&default_gpu), true, false, false, false, false, &idle), GpuFallback::AlreadySoftware);
        assert_eq!(decide_gpu_fallback(Some(&sw), false, false, false, false, false, &idle), GpuFallback::AlreadySoftware);
        // User explicitly asked for GPU: do not override
        assert_eq!(decide_gpu_fallback(Some(&user_gpu), false, false, false, false, false, &idle), GpuFallback::UserAskedGpu);
        // Quitting, updating, or dialog already up: nothing
        assert_eq!(decide_gpu_fallback(Some(&default_gpu), false, true, false, false, false, &idle), GpuFallback::Nothing);
        assert_eq!(decide_gpu_fallback(Some(&default_gpu), false, false, true, false, false, &idle), GpuFallback::Nothing);
        assert_eq!(decide_gpu_fallback(Some(&default_gpu), false, false, false, true, false, &idle), GpuFallback::Nothing);
        // Unsaved edits forbid auto-restart -> native question
        assert_eq!(
            decide_gpu_fallback(Some(&default_gpu), false, false, false, false, true, &idle),
            GpuFallback::Ask { unsaved: true, work_desc: String::new() }
        );
        // Running tasks / servers / cooks / writes / moves / game starting forbid auto-restart -> native question
        for (work, expected) in [
            (RunningWork { tasks: vec!["runtime_install".into()], ..Default::default() }, "tasks: 1"),
            (RunningWork { writing: true, ..Default::default() }, "file operations"),
            (RunningWork { cooking: true, ..Default::default() }, "background cook"),
            (RunningWork { servers: vec!["Alice-Server".into()], ..Default::default() }, "servers: 1"),
            (RunningWork { server_restart: true, ..Default::default() }, "server restart"),
            (RunningWork { game_starting: true, ..Default::default() }, "game starting"),
            (RunningWork { folder_held: true, ..Default::default() }, "data folder move"),
        ] {
            assert_eq!(
                decide_gpu_fallback(Some(&default_gpu), false, false, false, false, false, &work),
                GpuFallback::Ask { unsaved: false, work_desc: expected.into() }
            );
        }
    }

    #[test]
    fn stall_log_lines_are_single_line_complete_and_never_leak_names_or_paths() {
        let rep = FrameStallReport {
            stage: StallStage::Stalled,
            visibility_state: r"C:\Users\Alice\secret".into(),
            page_hidden: false,
            any_frame: true,
            frames_seen: 12,
            resumed: None,
        };
        let p = WinProbe { gpu_exits: 1, ..shown_probe() };
        let line = says_stall(&rep, &p, "nudging WebView2 controller once");
        assert!(!line.contains('\n'));
        assert!(!line.contains("Alice") && !line.contains("Users") && !line.contains("secret"));
        for part in [
            "animation frames stopped while the window is shown",
            "visibilityState=other",
            "pageHidden=no",
            "anyFrame=yes",
            "framesSeen=12",
            "controller visible=yes",
            "bounds=0,0 1280x800",
            "window inner=1280x800",
            "visible=yes",
            "minimized=no",
            "maximized=no",
            "cloaked=no",
            "occluded=no",
            "tray=no",
            "gpu exits=1",
            "nudging WebView2 controller once",
        ] {
            assert!(line.contains(part), "{part:?} in {line}");
        }

        // First-frame never arrived phrasing
        let never = FrameStallReport { any_frame: false, frames_seen: 0, visibility_state: "visible".into(), ..rep };
        let line2 = says_stall(&never, &p, "nudging WebView2 controller once");
        assert!(line2.contains("no animation frame arrived") && line2.contains("visibilityState=visible"));
    }

    #[cfg(windows)]
    #[test]
    fn win_gpu_driver_probe_never_panics_and_returns_sanitized_output() {
        // Proves our 64-bit sign-extended HKEY_LOCAL_MACHINE and advapi32 FFI open real HKLM keys under Wine/Windows.
        assert!(win_impl::open_hklm(r"SYSTEM\CurrentControlSet\Control").is_some(), "HKLM open failed");
        if let Some(sig) = read_gpu_driver() {
            assert!(!sig.is_empty() && !sig.contains('\\') && !sig.contains('\n'), "sig={sig:?}");
        }
    }
}
