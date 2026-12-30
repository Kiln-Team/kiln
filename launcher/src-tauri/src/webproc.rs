//! The page's web process and the window's close (0.2.0-dev.31.13; Windows WebView2 added later).
//!
//! On Linux the page runs in WebKitGTK's own process (`WebKitWebProcess`); on Windows it runs in WebView2's processes
//! (a browser process and a render process, `msedgewebview2.exe`). When the page's web process ends (WebKit's
//! `web-process-terminated`, or WebView2's `ProcessFailed`), the window stayed plain `#080504` and could not be closed:
//! the page's close guard (launcher/src/shell/closeGuard.ts) listens to `tauri://close-requested`, so Tauri holds every
//! close for the page, and a dead or hung page never answers. So:
//! - **recover**:
//!   - Linux (`web-process-terminated`) and Windows (`RenderProcessExited`): the first end reloads the page once
//!     ([`Recovery`]); a second end within [`RETRY_WINDOW`] of that reload shows a native fallback instead (Linux: a GTK
//!     screen in the window; Windows: a native TaskDialog / message box; both "The launcher's page crashed.", Reload and
//!     Quit), never a loop;
//!   - Windows `RenderProcessUnresponsive`: logged only; a page that may only be busy is never reloaded, and the close
//!     rule covers a truly hung page;
//!   - Windows `BrowserProcessExited`: WebView2's controller and environment are gone and `Reload` cannot work. Tauri 2
//!     / wry cannot safely recreate a webview inside the existing `WebviewWindow`, so the launcher starts itself again
//!     once (guarded by [`WEBVIEW_RESTARTED`] against a loop), NEVER while the backend has a running install, download,
//!     cook, game start, data-folder move, or a server it started: then it shows the native fallback instead;
//!   - Windows GPU / utility / frame / sandbox / plugin / unknown process exited: WebView2 recovers those by itself, so
//!     Kiln logs the exit. A GPU exit also wakes the frame watch without triggering recovery itself;
//! - **always close** (Linux and Windows, [`FORCES_CLOSE`]; macOS closes through Tauri as before): a close while the page
//!   is dead quits at once; else the page has [`CLOSE_ANSWER_WITHIN`] to say it took the close (`app_close_seen`), a
//!   second close before it answered quits at once, and a page that said it closes the window but did not quits too
//!   ([`Life`]). A page asking about unsaved work keeps the window (the player's choice), and a slow page with unsaved
//!   work (`app_close_unsaved`) gets [`CLOSE_UNSAVED_WITHIN`]. Windows checks backend work before forcing a close
//!   and asks before discarding unsaved changes. Closing the window quits the launcher, unless "Keep
//!   running in the tray when closed" is on and a tray is there (crate::tray, 0.2.0-dev.32.9): then the window only
//!   hides, before any of this, and the tray's Quit comes back through here;
//! - **diagnostics**: one line in launcher.log per end ([`says_end`], [`says_win_end`]): the reason/kind/exit code,
//!   process description and WebView2 runtime version on Windows, the web process's last memory use (sampled every
//!   [`SAMPLE_EVERY`]), uptimes, system load (Linux) and free memory, what happens next; plus one line at each Windows
//!   start with the WebView2 runtime version ([`says_win_start`]);
//! - **running state**: on a reload only the page is reloaded; the backend (its tasks, downloads, installs, a dedicated
//!   server it started, watchers) never stops, and the new page reads its state back through the same commands as at a
//!   start.
//!
//! docs/kiln/launcher/app.md, "When the page's web process ends".

use std::sync::Mutex;
use std::time::{Duration, Instant};

/// A second end this soon after the automatic reload shows the fallback screen instead of reloading again.
pub const RETRY_WINDOW: Duration = Duration::from_secs(60);
/// How long the page has to say it took a close request (`app_close_seen`), or to close the window after saying so.
/// Under heavy load the page's answer can take a moment; past this the window closes without it.
pub const CLOSE_ANSWER_WITHIN: Duration = Duration::from_secs(5);
/// How long a page that said it has unsaved work (`app_close_unsaved`) has to answer a close: a live page on a box at
/// load 54 may need more than [`CLOSE_ANSWER_WITHIN`], and quitting then would throw the work away. A hung page still
/// lets the window go after this (on Windows only after explicit confirmation).
pub const CLOSE_UNSAVED_WITHIN: Duration = Duration::from_secs(30);
/// Whether a close is taken away from a dead or silent page: Linux and Windows, where the page's web process is
/// watched (`linux::watch`, `windows::watch_window`). On macOS Tauri and the page's close guard close the window
/// exactly as before 31.13.
pub const FORCES_CLOSE: bool = cfg!(any(target_os = "linux", target_os = "windows"));
/// Commands of the close path, open behind every gate of the data folder (lib.rs `gated`): closing never waits for it.
pub const CLOSE_COMMANDS: &[&str] = &["app_close_seen", "app_close_unsaved", "tray_hidden"];
/// How often the web process's memory is sampled (Linux and Windows).
#[cfg_attr(not(any(target_os = "linux", windows)), allow(dead_code))]
pub const SAMPLE_EVERY: Duration = Duration::from_secs(10);
/// Environment variable set only for the start launched after a Windows WebView2 `BrowserProcessExited` crash,
/// preventing a restart loop (cleared in `main` before threads exist, like `render.rs`).
pub const WEBVIEW_RESTARTED: &str = "KILN_LAUNCHER_WEBVIEW_RESTARTED";

/// Why WebKit says the page's web process ended.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Ended {
    Crashed,
    ExceededMemoryLimit,
    TerminatedByApi,
    Other(i32),
}

impl Ended {
    /// What launcher.log says after "the page's web process ended (…)", as before 31.13 (WebKit's own names).
    pub fn name(self) -> String {
        match self {
            Ended::Crashed => "Crashed".into(),
            Ended::ExceededMemoryLimit => "ExceededMemoryLimit".into(),
            Ended::TerminatedByApi => "TerminatedByApi".into(),
            Ended::Other(n) => format!("unknown reason {n}"),
        }
    }
}

/// What to do about an end.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Step {
    /// Load the page again (a new web process).
    Reload,
    /// The native fallback screen: the player reloads or quits.
    Fallback,
}

/// The page's ends this start and the one automatic reload.
#[derive(Debug, Default, Clone)]
pub struct Recovery {
    /// Ends this start.
    pub ends: u32,
    /// When the page was last loaded again (automatically or with the fallback's Reload).
    reloaded: Option<Instant>,
    /// The fallback screen is up.
    pub fallback: bool,
}

impl Recovery {
    pub const fn new() -> Recovery {
        Recovery { ends: 0, reloaded: None, fallback: false }
    }

    /// The web process ended at `now`.
    pub fn ended(&mut self, now: Instant) -> Step {
        self.ends += 1;
        if self.fallback {
            return Step::Fallback;
        }
        let soon = self.reloaded.is_some_and(|t| now.saturating_duration_since(t) < RETRY_WINDOW);
        if soon {
            self.fallback = true;
            Step::Fallback
        } else {
            self.reloaded = Some(now);
            Step::Reload
        }
    }

    /// The fallback's Reload: the page loads again; another end within [`RETRY_WINDOW`] shows the fallback again.
    pub fn reload_clicked(&mut self, now: Instant) {
        self.fallback = false;
        self.reloaded = Some(now);
    }
}

/// What a close request does now.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Close {
    /// Nothing here: Tauri and the page's close guard close the window as before 31.13 (macOS, where the page's web
    /// process is never watched, or the launcher already quits).
    Tauri,
    /// Quit without the page (why, for launcher.log).
    Now(&'static str),
    /// The page gets the request (its close guard); this request's number, for [`Life::after_wait`].
    Page(u64),
    /// The page has unsaved work and has not answered the last request yet: that request's wait goes on and decides.
    Waiting,
}

/// [`Life::after_wait`]: what the wait for a close request ends with.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum AfterWait {
    /// Nothing (the page answered and asks the player, a newer request decides, or the launcher quits already).
    Done,
    /// Quit without the page (why, for launcher.log).
    Quit(&'static str),
    /// Wait this much longer: the page said it has unsaved work and is not dead, so it gets [`CLOSE_UNSAVED_WITHIN`].
    Again(Duration),
}

/// A Windows timeout cannot authorize losing unsaved changes.
#[cfg(any(windows, test))]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum ForceClose { Keep, Confirm, Quit }

/// The page as the close path sees it.
#[derive(Debug, Default, Clone)]
pub struct Life {
    /// The web process ended and no new page has said it started since.
    pub dead: bool,
    /// The page's last word on its work (`app_close_unsaved`): closing now would lose some. A page that ended lost it.
    unsaved: bool,
    /// The last close request handed to the page, and when.
    asked: u64,
    asked_at: Option<Instant>,
    /// The last request the page answered, and whether it asks the player (unsaved work) or closes the window.
    answered: u64,
    asking: bool,
    /// Windows' update installer owns the exit until it fails or replaces this process.
    updating: bool,
    /// The launcher quits (a forced close, the fallback's Quit, or any exit): never a second quit.
    quitting: bool,
}

impl Life {
    pub const fn new() -> Life {
        Life { dead: false, unsaved: false, asked: 0, asked_at: None, answered: 0, asking: false, updating: false, quitting: false }
    }

    /// The web process ended (its unsaved work went with it).
    pub fn page_ended(&mut self) {
        self.dead = true;
        self.unsaved = false;
    }

    /// A page said it started (`app_started`).
    pub fn page_started(&mut self) {
        self.dead = false;
    }

    /// The page says whether closing now would lose work (`app_close_unsaved`, sent whenever that changes).
    pub fn page_unsaved(&mut self, unsaved: bool) {
        if !self.dead {
            self.unsaved = unsaved;
        }
    }

    /// The window's close button (or the desktop's close). `forces`: this platform takes the close away from a dead or
    /// silent page ([`FORCES_CLOSE`]: Linux and Windows).
    pub fn close_requested(&mut self, now: Instant, fallback: bool, forces: bool) -> Close {
        if !forces || self.quitting {
            return Close::Tauri;
        }
        if fallback {
            return Close::Now("the fallback screen is up");
        }
        if self.dead {
            return Close::Now("the page's web process has ended");
        }
        let open = self.answered < self.asked;
        if open && self.unsaved {
            // a slow page with unsaved work: more clicks neither force the close nor make the wait longer
            return Close::Waiting;
        }
        if open && self.asked_at.is_some_and(|t| now.saturating_duration_since(t) < CLOSE_ANSWER_WITHIN) {
            return Close::Now("closed again before the page answered");
        }
        self.asked += 1;
        self.asked_at = Some(now);
        Close::Page(self.asked)
    }

    /// The page took the close request (`app_close_seen`): `asking` the player about unsaved work, or closing.
    pub fn page_answered(&mut self, asking: bool) {
        self.answered = self.asked;
        self.asking = asking;
    }

    /// The wait for request `id` is over at `now`, the window still there: quit without the page, wait more, or nothing.
    /// A newer request's own wait decides, a page asking the player keeps the window, and a page that said it has
    /// unsaved work (and has not ended) gets [`CLOSE_UNSAVED_WITHIN`] to answer before the launcher quits without it.
    pub fn after_wait(&self, id: u64, now: Instant) -> AfterWait {
        if id != self.asked || self.quitting {
            return AfterWait::Done;
        }
        if self.answered < id {
            let waited = self.asked_at.map_or(CLOSE_UNSAVED_WITHIN, |t| now.saturating_duration_since(t));
            if self.unsaved && !self.dead && waited < CLOSE_UNSAVED_WITHIN {
                return AfterWait::Again(CLOSE_UNSAVED_WITHIN - waited);
            }
            return AfterWait::Quit("the page did not answer the close");
        }
        if self.asking { AfterWait::Done } else { AfterWait::Quit("the page said it closes the window, and the window is still there") }
    }

    /// A tray hide or a replacement page cancels any close belonging to the previous view.
    #[cfg(any(windows, test))]
    fn cancel_close(&mut self) {
        self.answered = self.asked;
        self.asking = true;
        self.asked_at = None;
    }

    /// Recheck the exact request after the worker looked at the backend or asked for confirmation.
    #[cfg(any(windows, test))]
    fn force_close(&mut self, id: u64, second: bool, work: &RunningWork, confirmed: bool) -> ForceClose {
        if self.quitting || self.updating || self.asked != id || self.asked_at.is_none()
            || (self.answered == id && (second || self.asking))
        {
            return ForceClose::Keep;
        }
        if work.blocks_auto_restart() {
            if !second { self.cancel_close(); }
            return ForceClose::Keep;
        }
        if self.unsaved && !confirmed {
            if second || self.answered == id { return ForceClose::Keep; }
            return ForceClose::Confirm;
        }
        self.begin_quit();
        ForceClose::Quit
    }

    /// The launcher begins to quit: true the first time only.
    pub fn begin_quit(&mut self) -> bool {
        !std::mem::replace(&mut self.quitting, true)
    }
}

#[cfg_attr(not(any(target_os = "linux", windows)), allow(dead_code))]
struct State {
    recovery: Recovery,
    life: Life,
    /// When the window was made and when the page was last loaded again.
    window: Option<Instant>,
    loaded: Option<Instant>,
    /// The web process's last memory sample.
    sample: Option<Sample>,
    /// Windows: the WebView2 runtime version (logged at start and on each ProcessFailed event).
    #[cfg_attr(not(windows), allow(dead_code))]
    webview_version: Option<String>,
    /// Windows: cached WebView2 renderer PIDs (updated on the UI thread via `ProcessInfosChanged`) and browser PID.
    #[cfg_attr(not(windows), allow(dead_code))]
    renderer_pids: Vec<u32>,
    #[cfg_attr(not(windows), allow(dead_code))]
    browser_pid: Option<u32>,
    /// Windows: `BrowserProcessExited` happened this start (Reload on the fallback must restart instead of reloading).
    #[cfg_attr(not(windows), allow(dead_code))]
    browser_exited: bool,
    /// Windows: a browser-crash restart is already under way in this process.
    #[cfg_attr(not(windows), allow(dead_code))]
    restarting: bool,
}

static STATE: Mutex<State> = Mutex::new(State {
    recovery: Recovery::new(),
    life: Life::new(),
    window: None,
    loaded: None,
    sample: None,
    webview_version: None,
    renderer_pids: Vec::new(),
    browser_pid: None,
    browser_exited: false,
    restarting: false,
});

fn state() -> std::sync::MutexGuard<'static, State> {
    STATE.lock().unwrap_or_else(|e| e.into_inner())
}

#[cfg_attr(not(any(target_os = "linux", windows)), allow(dead_code))]
fn log(msg: &str) {
    crate::commands::app::launcher_log("render", msg);
}

/// A page said it started (`app_started`, after each load).
pub fn page_started() {
    {
        let mut s = state();
        #[cfg(windows)]
        if s.life.dead {
            s.life.cancel_close();
        }
        s.life.page_started();
    }
    #[cfg(all(target_os = "linux", any(debug_assertions, feature = "dev-eval")))]
    linux::test_kill_after_start();
    #[cfg(all(windows, debug_assertions))]
    windows::test_kill_after_start();
}

/// `RunEvent::ExitRequested` and `RunEvent::Exit`: the launcher quits, the close path quits nothing more.
pub fn leaving() {
    state().life.begin_quit();
}

#[cfg(windows)]
pub(crate) fn hidden_in_tray() {
    state().life.cancel_close();
}

/// The installer can replace this process without a Tauri exit event. Keep crash recovery and close timers out of
/// that handoff, but let them work again if installation fails.
#[cfg(windows)]
pub(crate) fn update_restart(start: impl FnOnce() -> Result<(), kiln_manage::Error>) -> Result<(), kiln_manage::Error> {
    {
        let mut s = state();
        if s.restarting || s.life.quitting || s.life.updating {
            return Err(kiln_manage::Error::new(kiln_manage::ErrorCode::Busy, "The launcher is already closing."));
        }
        s.life.cancel_close();
        s.life.updating = true;
    }
    let result = start();
    state().life.updating = false;
    result
}

/// Checked under the task table lock, paired with the final decision in force_close and restart_launcher.
#[cfg(windows)]
pub(crate) fn closing() -> bool {
    state().life.quitting
}

#[cfg(windows)]
pub(crate) fn tray_quit(app: &tauri::AppHandle) {
    if page_gone() {
        quit(app, "the player chose Quit in the tray");
        return;
    }
    {
        let mut s = state();
        if s.life.updating || !s.life.begin_quit() { return; }
    }
    app.exit(0);
}

/// The page says whether closing now would lose work (`app_close_unsaved`).
pub fn page_unsaved(unsaved: bool) {
    state().life.page_unsaved(unsaved);
}

/// The page answered a close request (`app_close_seen`).
pub fn page_answered(asking: bool) {
    state().life.page_answered(asking);
}

/// The page's last word: closing now would lose work (`app_close_unsaved`). The tray's Quit asks in the window then
/// (crate::tray).
pub fn unsaved() -> bool {
    state().life.unsaved
}

/// The page's web process ended, or the fallback screen is up: a close quits, never hides into the tray (crate::tray).
pub fn page_gone() -> bool {
    let s = state();
    s.life.dead || s.recovery.fallback
}

/// The main window's `CloseRequested` (after Tauri's own handler, which holds the close for the page's listener).
/// Nothing on macOS ([`FORCES_CLOSE`]).
pub fn close_requested<R: tauri::Runtime>(app: &tauri::AppHandle<R>) {
    let (step, _request) = {
        let mut s = state();
        let fallback = s.recovery.fallback;
        let step = s.life.close_requested(Instant::now(), fallback, FORCES_CLOSE);
        (step, s.life.asked)
    };
    match step {
        Close::Tauri | Close::Waiting => {}
        Close::Now(why) => {
            #[cfg(windows)]
            if !page_gone() {
                // A double click on a slow page is still a forced close. Check for work off the UI thread.
                let app = app.clone();
                let _ = std::thread::Builder::new().name("kiln-close".into())
                    .spawn(move || windows::force_close(&app, _request, true, why));
                return;
            }
            quit(app, why);
        }
        Close::Page(id) => {
            let app = app.clone();
            let _ = std::thread::Builder::new().name("kiln-close".into()).spawn(move || {
                let mut wait = CLOSE_ANSWER_WITHIN;
                loop {
                    std::thread::sleep(wait);
                    let next = state().life.after_wait(id, Instant::now());
                    match next {
                        AfterWait::Done => return,
                        AfterWait::Again(more) => wait = more,
                        AfterWait::Quit(why) => {
                            use tauri::Manager;
                            if app.get_webview_window("main").is_some() {
                                #[cfg(windows)]
                                windows::force_close(&app, id, false, why);
                                #[cfg(not(windows))]
                                quit(&app, why);
                            }
                            return;
                        }
                    }
                }
            });
        }
    }
}

/// Quits the launcher without the page, once (a second forced close, or one after another exit began, does nothing):
/// as Deck's Quit, `RunEvent::Exit` runs as at every exit.
fn quit<R: tauri::Runtime>(app: &tauri::AppHandle<R>, why: &str) {
    {
        let mut s = state();
        if s.life.updating || !s.life.begin_quit() {
            return;
        }
    }
    exit_without_page(app, why);
}

fn exit_without_page<R: tauri::Runtime>(app: &tauri::AppHandle<R>, why: &str) {
    crate::commands::app::launcher_log("close", &format!("the window closes without the page ({why}): the launcher quits"));
    #[cfg(windows)]
    windows::exit_failsafe();
    app.exit(0);
}

/// What only the page used goes with it (it never says it is done with them); the backend's own work stays.
#[cfg_attr(not(any(target_os = "linux", windows)), allow(dead_code))]
fn release_page_resources() -> String {
    let follows = crate::watch::unfollow_all();
    let consoles = crate::commands::server::close_all_consoles();
    let mut said = Vec::new();
    if follows > 0 {
        said.push(format!("{follows} log follow{}", if follows == 1 { "" } else { "s" }));
    }
    if consoles > 0 {
        said.push(format!("{consoles} server console{}", if consoles == 1 { "" } else { "s" }));
    }
    said.join(" and ")
}

/// Native fallback texts (English only, as on GTK: the page and its translations are what crashed).
#[cfg_attr(not(any(target_os = "linux", windows)), allow(dead_code))]
const APP_TITLE: &str = "Kiln Launcher";
#[cfg_attr(not(any(target_os = "linux", windows)), allow(dead_code))]
const TITLE: &str = "The launcher's page crashed.";
#[cfg_attr(not(any(target_os = "linux", windows)), allow(dead_code))]
const RELOAD_LABEL: &str = "Reload";
#[cfg_attr(not(any(target_os = "linux", windows)), allow(dead_code))]
const QUIT_LABEL: &str = "Quit";

#[cfg_attr(not(any(target_os = "linux", windows)), allow(dead_code))]
fn fallback_body(browser_exited: bool, note: Option<&str>) -> String {
    let logs = crate::state::dirs().ok().or_else(crate::folder::found_dirs)
        .map(|d| d.logs().join("launcher.log").display().to_string()).unwrap_or_else(|| "launcher.log".into());
    let lead = if browser_exited {
        "WebView2's browser process ended, so the launcher's page cannot be reloaded in place. The launcher itself is still \
            running: a server it started, downloads and installs go on."
    } else {
        "Its web process ended again soon after the launcher loaded it once more. The launcher itself is still \
            running: a server it started, downloads and installs go on."
    };
    match note {
        Some(extra) if !extra.is_empty() => format!("{lead}\n\n{extra}\n\nlauncher.log says more: {logs}"),
        _ => format!("{lead}\n\nlauncher.log says more: {logs}"),
    }
}

// ---------------------------------------------------------------- what launcher.log says

/// The web process's memory, as last sampled.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Sample {
    pub at: Instant,
    pub pid: u32,
    /// Resident memory of the largest web process, and the largest seen this start (kB).
    pub rss_kb: u64,
    pub peak_kb: u64,
    /// How many web processes there were.
    pub count: usize,
}

/// The system at the end: /proc/loadavg's three averages, the CPUs, MemAvailable and MemTotal (kB).
#[derive(Debug, Clone, Default, PartialEq)]
pub struct System {
    pub load: Option<[f64; 3]>,
    pub cpus: Option<usize>,
    pub available_kb: Option<u64>,
    pub total_kb: Option<u64>,
}

/// Shared one-line formatter for Linux [`says_end`] and Windows [`says_win_end`].
fn says_end_line(
    head: &str,
    sample: Option<&Sample>,
    now: Instant,
    up: (Option<Duration>, Option<Duration>),
    sys: &System,
    show_load: bool,
    ends: Option<u32>,
    next: &str,
) -> String {
    let memory = match sample {
        Some(s) => format!("the web process (pid {}) used {} {} (largest this start {}; {} web process{})",
            s.pid, mb(s.rss_kb), ago(now.saturating_duration_since(s.at)), mb(s.peak_kb), s.count, if s.count == 1 { "" } else { "es" }),
        None => "its memory was never sampled".into(),
    };
    let (launcher_up, page_up) = up;
    let up = |d: Option<Duration>| d.map_or("?".to_string(), span);
    let load = if show_load {
        match (sys.load, sys.cpus) {
            (Some([a, b, c]), cpus) => format!("; load {a:.2} {b:.2} {c:.2}{}", cpus.map(|n| format!(" on {n} CPUs")).unwrap_or_default()),
            (None, _) => "; load not known".into(),
        }
    } else {
        String::new()
    };
    let memory_free = match (sys.available_kb, sys.total_kb) {
        (Some(a), Some(t)) => format!("memory available {} of {}", gb(a), gb(t)),
        _ => "memory available not known".into(),
    };
    let count = match ends {
        Some(n) => format!("; end {n} this start"),
        None => String::new(),
    };
    format!("{head}; {memory}; the launcher up {}, this page {}{load}; {memory_free}{count}: {next}",
        up(launcher_up), up(page_up))
}

/// What launcher.log says about an end, in one line: the reason, the last memory sample, uptimes, the system's load
/// and memory, and the next step. `up`: since the window was made and since the page last loaded.
pub fn says_end(ended: Ended, sample: Option<&Sample>, now: Instant, up: (Option<Duration>, Option<Duration>), sys: &System,
    ends: u32, step: Step) -> String {
    let next = match step {
        Step::Reload => "loading the page again (the backend keeps running)",
        Step::Fallback => "again soon after a reload: showing the fallback screen (Reload, Quit)",
    };
    let limit = if ended == Ended::ExceededMemoryLimit { " (over WebKit's memory limit)" } else { "" };
    let head = format!("PROBLEM: the page's web process ended ({}){limit}", ended.name());
    says_end_line(&head, sample, now, up, sys, true, Some(ends), next)
}

// ---------------------------------------------------------------- Windows WebView2 rules (pure)

/// Why WebView2 raised `ProcessFailed` (`COREWEBVIEW2_PROCESS_FAILED_KIND`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum WinKind {
    BrowserProcessExited,
    RenderProcessExited,
    RenderProcessUnresponsive,
    FrameRenderProcessExited,
    UtilityProcessExited,
    SandboxHelperProcessExited,
    GpuProcessExited,
    PpapiPluginProcessExited,
    PpapiBrokerProcessExited,
    UnknownProcessExited,
    Other(i32),
}

impl WinKind {
    /// Converts `COREWEBVIEW2_PROCESS_FAILED_KIND.0` to [`WinKind`].
    pub const fn from_raw(raw: i32) -> WinKind {
        match raw {
            0 => WinKind::BrowserProcessExited,
            1 => WinKind::RenderProcessExited,
            2 => WinKind::RenderProcessUnresponsive,
            3 => WinKind::FrameRenderProcessExited,
            4 => WinKind::UtilityProcessExited,
            5 => WinKind::SandboxHelperProcessExited,
            6 => WinKind::GpuProcessExited,
            7 => WinKind::PpapiPluginProcessExited,
            8 => WinKind::PpapiBrokerProcessExited,
            9 => WinKind::UnknownProcessExited,
            n => WinKind::Other(n),
        }
    }

    pub fn name(self) -> String {
        match self {
            WinKind::BrowserProcessExited => "BrowserProcessExited".into(),
            WinKind::RenderProcessExited => "RenderProcessExited".into(),
            WinKind::RenderProcessUnresponsive => "RenderProcessUnresponsive".into(),
            WinKind::FrameRenderProcessExited => "FrameRenderProcessExited".into(),
            WinKind::UtilityProcessExited => "UtilityProcessExited".into(),
            WinKind::SandboxHelperProcessExited => "SandboxHelperProcessExited".into(),
            WinKind::GpuProcessExited => "GpuProcessExited".into(),
            WinKind::PpapiPluginProcessExited => "PpapiPluginProcessExited".into(),
            WinKind::PpapiBrokerProcessExited => "PpapiBrokerProcessExited".into(),
            WinKind::UnknownProcessExited => "UnknownProcessExited".into(),
            WinKind::Other(n) => format!("unknown kind {n}"),
        }
    }
}

/// Why a WebView2 process failed (`ICoreWebView2ProcessFailedEventArgs2::Reason`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum WinReason {
    Unexpected,
    Unresponsive,
    Terminated,
    Crashed,
    LaunchFailed,
    OutOfMemory,
    ProfileDeleted,
    Other(i32),
}

impl WinReason {
    /// Converts `COREWEBVIEW2_PROCESS_FAILED_REASON.0` to [`WinReason`].
    pub const fn from_raw(raw: i32) -> WinReason {
        match raw {
            0 => WinReason::Unexpected,
            1 => WinReason::Unresponsive,
            2 => WinReason::Terminated,
            3 => WinReason::Crashed,
            4 => WinReason::LaunchFailed,
            5 => WinReason::OutOfMemory,
            6 => WinReason::ProfileDeleted,
            n => WinReason::Other(n),
        }
    }

    pub fn name(self) -> String {
        match self {
            WinReason::Unexpected => "Unexpected".into(),
            WinReason::Unresponsive => "Unresponsive".into(),
            WinReason::Terminated => "Terminated".into(),
            WinReason::Crashed => "Crashed".into(),
            WinReason::LaunchFailed => "LaunchFailed".into(),
            WinReason::OutOfMemory => "OutOfMemory".into(),
            WinReason::ProfileDeleted => "ProfileDeleted".into(),
            WinReason::Other(n) => format!("unknown reason {n}"),
        }
    }
}

/// One WebView2 `ProcessFailed` event, as extracted from its COM arguments.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct WinFailure {
    pub kind: WinKind,
    pub reason: Option<WinReason>,
    pub exit_code: Option<i32>,
    pub description: Option<String>,
    pub runtime_version: Option<String>,
}

/// Backend work running right now that must not be interrupted by an automatic restart of the launcher.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct RunningWork {
    /// Kinds of queued or running launcher tasks (installs, downloads, cooks, moves, ...).
    pub tasks: Vec<String>,
    /// Blocking work (including settings and save writes) is counted separately from tasks.
    pub writing: bool,
    /// The Windows installer can exit without a Tauri exit event.
    pub updating: bool,
    /// Whether a background cook round is active.
    pub cooking: bool,
    /// Ids of local servers this launcher started (or adopted) that are running or waiting to restart.
    pub servers: Vec<String>,
    /// A waiting server has no process for a new launcher to adopt.
    pub server_restart: bool,
    /// A game start of this launcher is under way (Play pressed, game process not seen yet).
    pub game_starting: bool,
    /// The data folder is held (a move or unfinished-move recovery).
    pub folder_held: bool,
}

impl RunningWork {
    /// Any running install, download, cook, game start, move, or server this launcher started: never auto-restart.
    pub fn blocks_auto_restart(&self) -> bool {
        self.blocks_manual_restart() || !self.servers.is_empty()
    }

    /// Work inside this process that a player-clicked restart on the fallback would interrupt (a supervised server
    /// keeps running across a launcher restart via `supervise::leaving`, whereas tasks/cooks/starts/moves do not).
    pub fn blocks_manual_restart(&self) -> bool {
        !self.tasks.is_empty() || self.cooking || self.game_starting || self.folder_held || self.writing || self.updating || self.server_restart
    }

    /// Only counts and fixed words go into launcher.log. Server ids can be chosen by the player.
    pub fn describe(&self) -> String {
        let mut parts = Vec::new();
        if !self.tasks.is_empty() {
            parts.push(format!("tasks: {}", self.tasks.len()));
        } else if self.writing {
            parts.push("file operations".into());
        }
        if self.updating {
            parts.push("launcher update".into());
        }
        if self.cooking && !self.tasks.iter().any(|t| t == kiln_manage::cook_ahead::TASK_KIND) {
            parts.push("background cook".into());
        }
        if self.server_restart {
            parts.push("server restart".into());
        } else if !self.servers.is_empty() {
            parts.push(format!("servers: {}", self.servers.len()));
        }
        if self.game_starting {
            parts.push("game starting".into());
        }
        if self.folder_held {
            parts.push("data folder move".into());
        }
        parts.join("; ")
    }
}

/// Why `BrowserProcessExited` showed the fallback instead of starting the launcher again.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum BrowserNoRestart {
    /// This start already came from a WebView2 browser-crash restart (loop guard).
    AlreadyRestarted,
    /// Another page failure just used the single recovery attempt.
    RecentlyReloaded,
    /// The fallback is already up for this start.
    AlreadyInFallback,
    /// Running backend work (install, download, cook, server, ...) must not be interrupted.
    WorkRunning(String),
}

/// What a Windows WebView2 `ProcessFailed` event does next.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum WinAction {
    /// GPU, utility, frame, sandbox helper, plugin, broker, or unknown process: WebView2 recovers it by itself.
    LogOnly,
    /// `RenderProcessUnresponsive`: log only; do not reload a page that may only be busy (the close rule covers it).
    Unresponsive,
    /// `RenderProcessExited`: reload the page once (`Recovery::ended` -> `Step::Reload`).
    Reload,
    /// `RenderProcessExited` again within `RETRY_WINDOW`: show the native fallback (`Recovery::ended` -> `Step::Fallback`).
    FallbackRender,
    /// `BrowserProcessExited` (first time, no running work): start the launcher again once with [`WEBVIEW_RESTARTED`].
    Restart,
    /// A browser-crash restart is already under way in this process: log only.
    AlreadyRestarting,
    /// `BrowserProcessExited` while already restarted, already on the fallback, or while backend work runs: fallback.
    FallbackBrowser(BrowserNoRestart),
}

/// Decides what to do for a WebView2 `ProcessFailed` event, updating `recovery` and `life`.
pub fn win_step(
    kind: WinKind,
    now: Instant,
    recovery: &mut Recovery,
    life: &mut Life,
    already_restarted: bool,
    restarting: bool,
    work: &RunningWork,
) -> WinAction {
    match kind {
        WinKind::RenderProcessExited => {
            life.page_ended();
            if restarting {
                recovery.ends += 1;
                return WinAction::AlreadyRestarting;
            }
            match recovery.ended(now) {
                Step::Reload => WinAction::Reload,
                Step::Fallback => WinAction::FallbackRender,
            }
        }
        WinKind::RenderProcessUnresponsive => WinAction::Unresponsive,
        WinKind::BrowserProcessExited => {
            life.page_ended();
            recovery.ends += 1;
            if restarting {
                return WinAction::AlreadyRestarting;
            }
            if recovery.fallback {
                return WinAction::FallbackBrowser(BrowserNoRestart::AlreadyInFallback);
            }
            if already_restarted {
                recovery.fallback = true;
                return WinAction::FallbackBrowser(BrowserNoRestart::AlreadyRestarted);
            }
            if recovery.reloaded.is_some_and(|t| now.saturating_duration_since(t) < RETRY_WINDOW) {
                recovery.fallback = true;
                return WinAction::FallbackBrowser(BrowserNoRestart::RecentlyReloaded);
            }
            if work.blocks_auto_restart() {
                recovery.fallback = true;
                return WinAction::FallbackBrowser(BrowserNoRestart::WorkRunning(work.describe()));
            }
            WinAction::Restart
        }
        WinKind::FrameRenderProcessExited
        | WinKind::UtilityProcessExited
        | WinKind::SandboxHelperProcessExited
        | WinKind::GpuProcessExited
        | WinKind::PpapiPluginProcessExited
        | WinKind::PpapiBrokerProcessExited
        | WinKind::UnknownProcessExited
        | WinKind::Other(_) => WinAction::LogOnly,
    }
}

/// Only fixed process labels are safe to include. A basename, command line or arbitrary description can itself
/// contain a player's name or data.
pub fn sanitize_description(s: &str) -> Option<String> {
    let label = s.split_whitespace().collect::<Vec<_>>().join(" ");
    match label.as_str() {
        "Renderer Process" | "Browser Process" | "GPU Process" | "Network Service" | "Audio Service"
        | "Storage Service" | "Video Capture" | "msedgewebview2.exe" => Some(label),
        _ => None,
    }
}

/// BrowserVersionString is a dotted version and can have a preview channel suffix.
pub(crate) fn runtime_version(s: &str) -> Option<String> {
    let s = s.trim();
    let (version, channel) = s.split_once(' ').unwrap_or((s, ""));
    (s.len() <= 64 && matches!(channel, "" | "beta" | "dev" | "canary")
        && version.split('.').count() == 4
        && version.split('.').all(|n| !n.is_empty() && n.bytes().all(|b| b.is_ascii_digit())))
        .then(|| s.to_string())
}

/// Formats a Windows process exit code, adding hex for NTSTATUS / exception codes (`>= 0x8000_0000`).
pub fn format_exit_code(code: i32) -> String {
    let u = code as u32;
    if u >= 0x8000_0000 {
        format!("{code} (0x{u:08x})")
    } else {
        format!("{code}")
    }
}

/// One line in launcher.log at each Windows start with the WebView2 runtime version.
pub fn says_win_start(version: Option<&str>, watch_err: Option<&str>) -> String {
    let ver = version.and_then(runtime_version).unwrap_or_else(|| "not known".into());
    match watch_err {
        None => format!("WebView2 {ver}"),
        Some(stage @ ("worker" | "CoreWebView2" | "with_webview" | "add_ProcessFailed")) =>
            format!("WebView2 {ver} (could not watch ProcessFailed at {stage})"),
        Some(_) => format!("WebView2 {ver} (could not watch ProcessFailed)"),
    }
}

/// What launcher.log says about a Windows WebView2 `ProcessFailed` event, in one line (reusing [`says_end_line`]).
pub fn says_win_end(
    failure: &WinFailure,
    sample: Option<&Sample>,
    now: Instant,
    up: (Option<Duration>, Option<Duration>),
    sys: &System,
    ends: Option<u32>,
    action: &WinAction,
) -> String {
    let mut details = vec![failure.kind.name()];
    if let Some(reason) = failure.reason {
        details.push(format!("reason {}", reason.name()));
    }
    if let Some(code) = failure.exit_code {
        details.push(format!("exit code {}", format_exit_code(code)));
    }
    if let Some(desc) = failure.description.as_deref().and_then(sanitize_description) {
        details.push(format!("process \"{desc}\""));
    }
    let ver = failure.runtime_version.as_deref().and_then(runtime_version).unwrap_or_else(|| "not known".into());
    details.push(format!("WebView2 {ver}"));
    let verb = match failure.kind {
        WinKind::RenderProcessUnresponsive => "the page's web process is unresponsive",
        WinKind::RenderProcessExited | WinKind::BrowserProcessExited => "the page's web process ended",
        _ => "a WebView2 process ended",
    };
    let head = format!("PROBLEM: {verb} ({})", details.join("; "));
    let next = match action {
        WinAction::LogOnly => "WebView2 recovers this process by itself (no reload)".to_string(),
        WinAction::Unresponsive => "not reloading (the page may only be busy; closing the window still works)".to_string(),
        WinAction::Reload => "loading the page again (the backend keeps running)".to_string(),
        WinAction::FallbackRender => "again soon after a reload: showing the fallback (Reload, Quit)".to_string(),
        WinAction::Restart => "starting the launcher again once (WebView2's browser process ended)".to_string(),
        WinAction::AlreadyRestarting => "a restart is already under way".to_string(),
        WinAction::FallbackBrowser(BrowserNoRestart::AlreadyRestarted) => {
            "WebView2's browser process ended again after a restart: showing the fallback (Reload, Quit)".to_string()
        }
        WinAction::FallbackBrowser(BrowserNoRestart::RecentlyReloaded) => {
            "WebView2's browser process ended soon after a reload: showing the fallback (Reload, Quit)".to_string()
        }
        WinAction::FallbackBrowser(BrowserNoRestart::AlreadyInFallback) => {
            "WebView2's browser process ended while the fallback is already up".to_string()
        }
        WinAction::FallbackBrowser(BrowserNoRestart::WorkRunning(why)) => {
            format!("WebView2's browser process ended while work is running ({why}): not restarting, showing the fallback (Reload, Quit)")
        }
    };
    says_end_line(&head, sample, now, up, sys, false, ends, &next)
}

/// Arguments to keep when restarting the launcher on Windows after `BrowserProcessExited`: drops one-shot link and
/// file invocations (`--nxm <url>`, `--link <url>`, bare URLs and mod files) while keeping mode flags (`--deck`,
/// `--desktop` and the explicit render mode).
pub fn restart_args(args: &[std::ffi::OsString]) -> Vec<std::ffi::OsString> {
    args.iter().filter(|a| *a == "--deck" || *a == "--desktop"
        || *a == crate::render::ARG_GPU || *a == crate::render::ARG_SOFTWARE).cloned().collect()
}

#[cfg(any(test, all(windows, debug_assertions)))]
/// Parses `KILN_LAUNCHER_TEST_KILL_PAGE` on Windows: `<seconds>` (or `<seconds>:render`) kills the render process;
/// `<seconds>:browser` kills the WebView2 browser process.
pub fn parse_test_kill(raw: &str) -> Option<(u64, bool)> {
    let raw = raw.trim();
    match raw.split_once(':') {
        None => Some((raw.parse::<u64>().ok()?, false)),
        Some((secs, "render")) => Some((secs.parse::<u64>().ok()?, false)),
        Some((secs, "browser")) => Some((secs.parse::<u64>().ok()?, true)),
        _ => None,
    }
}

fn mb(kb: u64) -> String {
    format!("{} MB", kb.div_ceil(1024))
}

fn gb(kb: u64) -> String {
    format!("{:.1} GB", kb as f64 / (1024.0 * 1024.0))
}

/// "7 s", "3 min 4 s", "2 h 13 min".
pub fn span(d: Duration) -> String {
    let s = d.as_secs();
    match s {
        0..60 => format!("{s} s"),
        60..3600 => format!("{} min {} s", s / 60, s % 60),
        _ => format!("{} h {} min", s / 3600, (s % 3600) / 60),
    }
}

fn ago(d: Duration) -> String {
    format!("{} ago", span(d))
}

// ---------------------------------------------------------------- /proc

/// `/proc/<pid>/stat`: the command's name and the parent's pid (the name is in parentheses and may hold anything).
pub fn parse_stat(text: &str) -> Option<(String, u32)> {
    let open = text.find('(')?;
    let close = text.rfind(')')?;
    let comm = text.get(open + 1..close)?.to_string();
    let mut rest = text.get(close + 1..)?.split_whitespace();
    let _state = rest.next()?;
    let ppid = rest.next()?.parse().ok()?;
    Some((comm, ppid))
}

/// A `Key:   1234 kB` line of /proc/<pid>/status or /proc/meminfo, in kB.
pub fn kb_of(text: &str, key: &str) -> Option<u64> {
    text.lines().find_map(|l| l.strip_prefix(key)?.strip_prefix(':')?.split_whitespace().next()?.parse().ok())
}

/// /proc/loadavg's three averages.
pub fn parse_loadavg(text: &str) -> Option<[f64; 3]> {
    let mut it = text.split_whitespace().map(|v| v.parse::<f64>().ok());
    Some([it.next()??, it.next()??, it.next()??])
}

/// Every process below `root` in a (pid, parent) list: WebKit's processes are the launcher's children, or bwrap's
/// children when WebKit's sandbox runs.
pub fn descendants(procs: &[(u32, u32)], root: u32) -> Vec<u32> {
    let mut out = Vec::new();
    let mut todo = vec![root];
    while let Some(p) = todo.pop() {
        for &(pid, parent) in procs {
            if parent == p && pid != root && !out.contains(&pid) {
                out.push(pid);
                todo.push(pid);
            }
        }
    }
    out
}

/// WebKitGTK's web process as /proc names it (the kernel keeps 15 bytes of the name).
pub fn is_web_process(comm: &str) -> bool {
    comm.starts_with("WebKitWebProces")
}

#[cfg(target_os = "linux")]
mod linux {
    use super::*;
    use std::path::Path;

    /// The web processes below this one, with their resident memory (kB); also crate::fonthang's probe.
    pub(crate) fn web_processes() -> Vec<(u32, u64)> {
        let procs: Vec<(u32, String, u32)> = std::fs::read_dir("/proc").into_iter().flatten().flatten()
            .filter_map(|e| e.file_name().to_str()?.parse::<u32>().ok())
            .filter_map(|pid| {
                let (comm, ppid) = parse_stat(&std::fs::read_to_string(format!("/proc/{pid}/stat")).ok()?)?;
                Some((pid, comm, ppid))
            })
            .collect();
        let tree: Vec<(u32, u32)> = procs.iter().map(|(p, _, pp)| (*p, *pp)).collect();
        let below = descendants(&tree, std::process::id());
        procs.iter()
            .filter(|(pid, comm, _)| below.contains(pid) && is_web_process(comm))
            .map(|(pid, _, _)| (*pid, std::fs::read_to_string(format!("/proc/{pid}/status")).ok()
                .and_then(|s| kb_of(&s, "VmRSS")).unwrap_or(0)))
            .collect()
    }

    fn sample_now() {
        let found = web_processes();
        let Some(&(pid, rss)) = found.iter().max_by_key(|(_, rss)| *rss) else { return };
        let mut s = state();
        let peak = s.sample.map_or(0, |p| p.peak_kb).max(rss);
        s.sample = Some(Sample { at: Instant::now(), pid, rss_kb: rss, peak_kb: peak, count: found.len() });
    }

    pub(super) fn system() -> System {
        let read = |p: &str| std::fs::read_to_string(Path::new(p)).ok();
        let mem = read("/proc/meminfo");
        System {
            load: read("/proc/loadavg").as_deref().and_then(parse_loadavg),
            cpus: std::thread::available_parallelism().ok().map(|n| n.get()),
            available_kb: mem.as_deref().and_then(|m| kb_of(m, "MemAvailable")),
            total_kb: mem.as_deref().and_then(|m| kb_of(m, "MemTotal")),
        }
    }

    /// The window's webview exists (crate::render::window_created, on the main thread): the sampler and the handler.
    pub fn watch(app: tauri::AppHandle, wv: &webkit2gtk::WebView) {
        use webkit2gtk::WebViewExt;
        {
            let mut s = state();
            let now = Instant::now();
            s.window.get_or_insert(now);
            s.loaded.get_or_insert(now);
        }
        let _ = std::thread::Builder::new().name("kiln-webproc".into()).spawn(|| loop {
            sample_now();
            std::thread::sleep(SAMPLE_EVERY);
        });
        wv.connect_web_process_terminated(move |wv, reason| ended(&app, wv, reason));
    }

    fn ended(app: &tauri::AppHandle, wv: &webkit2gtk::WebView, reason: webkit2gtk::WebProcessTerminationReason) {
        use webkit2gtk::WebProcessTerminationReason as R;
        let why = match reason {
            R::Crashed => Ended::Crashed,
            R::ExceededMemoryLimit => Ended::ExceededMemoryLimit,
            R::TerminatedByApi => Ended::TerminatedByApi,
            other => Ended::Other(gtk::glib::translate::IntoGlib::into_glib(other)),
        };
        let now = Instant::now();
        let sys = system();
        let released = release_page_resources();
        let line = {
            let mut s = state();
            s.life.page_ended();
            let step = s.recovery.ended(now);
            let since = |t: Option<Instant>| t.map(|t| now.saturating_duration_since(t));
            let line = says_end(why, s.sample.as_ref(), now, (since(s.window), since(s.loaded)), &sys, s.recovery.ends, step);
            if step == Step::Reload {
                s.loaded = Some(now);
            }
            (line, step)
        };
        log(&line.0);
        if !released.is_empty() {
            log(&format!("the ended page's {released} stopped (the backend's work goes on)"));
        }
        eprintln!("Kiln Launcher: the page's web process ended ({})", why.name());
        let (wv, app) = (wv.clone(), app.clone());
        // not inside WebKit's own signal: a moment later on the main loop
        gtk::glib::idle_add_local_once(move || match line.1 {
            Step::Reload => {
                use webkit2gtk::WebViewExt;
                wv.reload();
            }
            Step::Fallback => fallback(&app, &wv),
        });
    }

    const FALLBACK_NAME: &str = "kiln-page-crashed";
    const FALLBACK_CSS: &str = "#kiln-page-crashed { background-color: #080504; } \
        #kiln-page-crashed label { color: #f2e6d8; } #kiln-page-crashed .kiln-dim { color: #b9a898; }";

    fn body() -> String {
        fallback_body(false, None)
    }

    /// The fallback screen in the window, in place of the webview (GTK: the window's box holds the webview); a message
    /// over the window when the webview is not in a box.
    fn fallback(app: &tauri::AppHandle, wv: &webkit2gtk::WebView) {
        use gtk::prelude::*;
        log("the fallback screen is up: Reload or Quit");
        let Some(parent) = wv.parent().and_then(|p| p.downcast::<gtk::Box>().ok()) else {
            return fallback_message(app, wv);
        };
        if let Some(screen) = gtk::gdk::Screen::default() {
            let css = gtk::CssProvider::new();
            if css.load_from_data(FALLBACK_CSS.as_bytes()).is_ok() {
                gtk::StyleContext::add_provider_for_screen(&screen, &css, gtk::STYLE_PROVIDER_PRIORITY_APPLICATION);
            }
        }
        let outer = gtk::Box::new(gtk::Orientation::Vertical, 0);
        outer.set_widget_name(FALLBACK_NAME);
        let inner = gtk::Box::new(gtk::Orientation::Vertical, 14);
        inner.set_valign(gtk::Align::Center);
        inner.set_halign(gtk::Align::Center);
        let title = gtk::Label::new(None);
        title.set_markup(&format!("<span size='x-large' weight='bold'>{}</span>", gtk::glib::markup_escape_text(TITLE)));
        let text = gtk::Label::new(Some(&body()));
        text.set_line_wrap(true);
        text.set_max_width_chars(70);
        text.set_justify(gtk::Justification::Center);
        text.set_selectable(true);
        text.style_context().add_class("kiln-dim");
        let buttons = gtk::Box::new(gtk::Orientation::Horizontal, 10);
        buttons.set_halign(gtk::Align::Center);
        let reload = gtk::Button::with_label(RELOAD_LABEL);
        let quit_b = gtk::Button::with_label(QUIT_LABEL);
        buttons.pack_start(&reload, false, false, 0);
        buttons.pack_start(&quit_b, false, false, 0);
        inner.pack_start(&title, false, false, 0);
        inner.pack_start(&text, false, false, 0);
        inner.pack_start(&buttons, false, false, 0);
        outer.pack_start(&inner, true, true, 0);
        parent.pack_start(&outer, true, true, 0);
        wv.hide();
        outer.show_all();
        text.select_region(0, 0);
        reload.grab_focus();
        {
            let (wv, outer, parent) = (wv.clone(), outer.clone(), parent.clone());
            reload.connect_clicked(move |_| {
                log("the player chose \"Reload\" on the fallback screen");
                parent.remove(&outer);
                wv.show();
                reload_page(&wv);
            });
        }
        let app = app.clone();
        quit_b.connect_clicked(move |_| {
            if state().life.begin_quit() {
                crate::commands::app::launcher_log("close", "the player chose \"Quit\" on the fallback screen");
                app.exit(0);
            }
        });
    }

    /// The fallback as a message over the window (the webview not in a box: never seen with wry 0.57).
    fn fallback_message(app: &tauri::AppHandle, wv: &webkit2gtk::WebView) {
        use gtk::prelude::*;
        use tauri::Manager;
        let parent = app.get_webview_window("main").and_then(|w| w.gtk_window().ok());
        let d = gtk::MessageDialog::new(parent.as_ref(), gtk::DialogFlags::empty(), gtk::MessageType::Warning,
            gtk::ButtonsType::None, TITLE);
        d.set_title(APP_TITLE);
        d.set_secondary_text(Some(&body()));
        d.add_button(RELOAD_LABEL, gtk::ResponseType::Other(0));
        d.add_button(QUIT_LABEL, gtk::ResponseType::Other(1));
        d.set_default_response(gtk::ResponseType::Other(0));
        let (wv, app) = (wv.clone(), app.clone());
        d.connect_response(move |d, r| match r {
            gtk::ResponseType::Other(1) => {
                if state().life.begin_quit() {
                    crate::commands::app::launcher_log("close", "the player chose \"Quit\" on the fallback message");
                    app.exit(0);
                }
            }
            gtk::ResponseType::Other(0) => {
                log("the player chose \"Reload\" on the fallback message");
                d.hide();
                reload_page(&wv);
            }
            // closed without a button: the window stays as it is, its close quits (the page is dead)
            _ => d.hide(),
        });
        d.show_all();
    }

    fn reload_page(wv: &webkit2gtk::WebView) {
        use webkit2gtk::WebViewExt;
        {
            let mut s = state();
            let now = Instant::now();
            s.recovery.reload_clicked(now);
            s.loaded = Some(now);
        }
        wv.reload();
    }

    /// Debug and QA builds (`dev-eval`): `KILN_LAUNCHER_TEST_KILL_PAGE=<seconds>` ends the page's web process (SIGKILL:
    /// WebKit says Crashed) that long after each page start: the first end reloads, the second shows the fallback.
    #[cfg(any(debug_assertions, feature = "dev-eval"))]
    pub(super) fn test_kill_after_start() {
        let Some(secs) = std::env::var("KILN_LAUNCHER_TEST_KILL_PAGE").ok().and_then(|v| v.parse::<u64>().ok()) else { return };
        log(&format!("test: the page's web process is ended in {secs} s (KILN_LAUNCHER_TEST_KILL_PAGE)"));
        std::thread::spawn(move || {
            std::thread::sleep(Duration::from_secs(secs));
            sample_now();
            if let Some((pid, _)) = web_processes().into_iter().max_by_key(|(_, rss)| *rss) {
                // SAFETY: kill only sends a signal to the launcher's own child process
                unsafe { libc::kill(pid as i32, libc::SIGKILL) };
            }
        });
    }
}

#[cfg(target_os = "linux")]
pub use linux::watch;
#[cfg(target_os = "linux")]
pub(crate) use linux::web_processes;

#[cfg(windows)]
mod windows {
    use super::*;
    use std::sync::Once;
    use std::sync::atomic::{AtomicBool, Ordering};
    use tauri::Manager;
    use webview2_com::Microsoft::Web::WebView2::Win32::{
        COREWEBVIEW2_PROCESS_FAILED_KIND, COREWEBVIEW2_PROCESS_FAILED_REASON, COREWEBVIEW2_PROCESS_KIND,
        COREWEBVIEW2_PROCESS_KIND_BROWSER, COREWEBVIEW2_PROCESS_KIND_RENDERER, ICoreWebView2Environment8,
        ICoreWebView2ProcessFailedEventArgs, ICoreWebView2ProcessFailedEventArgs2,
    };
    use ::windows::Win32::Foundation::{CloseHandle, HWND, WAIT_OBJECT_0};
    use ::windows::Win32::System::SystemInformation::{GlobalMemoryStatusEx, MEMORYSTATUSEX};
    use ::windows::Win32::System::Threading::{OpenProcess, PROCESS_QUERY_LIMITED_INFORMATION, PROCESS_SYNCHRONIZE, WaitForSingleObject};
    use ::windows::Win32::UI::Controls::{
        TASKDIALOG_BUTTON, TASKDIALOGCONFIG, TASKDIALOGCONFIG_0, TD_WARNING_ICON, TDF_ALLOW_DIALOG_CANCELLATION,
        TaskDialogIndirect,
    };
    use ::windows::Win32::UI::WindowsAndMessaging::{IDNO, IDYES, MB_DEFBUTTON2, MB_ICONWARNING, MB_YESNO, MessageBoxW};
    use windows_core::{Interface, PCWSTR, PWSTR};

    /// One shared restart budget. Alternating browser crashes and GPU stalls must not bypass either guard.
    static REPLACEMENT: AtomicBool = AtomicBool::new(false);

    pub(crate) fn is_replacement() -> bool {
        REPLACEMENT.load(Ordering::SeqCst)
    }
    /// Ensures at most one native fallback dialog is open at a time.
    static FALLBACK_OPEN: AtomicBool = AtomicBool::new(false);

    /// Called from `main` before any thread exists: reads and clears [`WEBVIEW_RESTARTED`] so only this start sees
    /// the loop guard and child processes (games, servers, later update restarts) never inherit it.
    pub fn prepare() {
        let crash = std::env::var_os(WEBVIEW_RESTARTED).filter(|v| !v.is_empty());
        let gpu = std::env::var_os(crate::render::RESTARTED).filter(|v| !v.is_empty());
        // SAFETY: main calls this before starting threads.
        unsafe {
            std::env::remove_var(WEBVIEW_RESTARTED);
            std::env::remove_var(crate::render::RESTARTED);
        }
        if gpu.is_some() {
            crate::render::mark_win_restart();
        }
        let Some(parent) = crash.or(gpu) else { return };
        REPLACEMENT.store(true, Ordering::SeqCst);
        // Keep the old instance and data-folder locks through RunEvent::Exit, including the final window save and
        // supervisor handoff. Never enter the normal "show the running launcher" path while it is still closing.
        if let Some(pid) = parent.to_str().and_then(|s| s.parse::<u32>().ok())
            && pid != std::process::id()
            && let Ok(handle) = unsafe { OpenProcess(PROCESS_SYNCHRONIZE, false, pid) }
        {
            // SAFETY: our process handle stays open until the wait completes. A stuck parent still owns the folder.
            let ended = unsafe { WaitForSingleObject(handle, 15_000) };
            let _ = unsafe { CloseHandle(handle) };
            if ended != WAIT_OBJECT_0 {
                std::process::exit(1);
            }
        }
        state().recovery.reload_clicked(Instant::now());
    }

    /// If tao/WebView2 teardown stalls after `app.exit(0)` on a dead or hung WebView2, end the process after a few
    /// seconds (matching Unix's `leave_for_sure` in lib.rs).
    pub(crate) fn exit_failsafe() {
        let _ = std::thread::Builder::new().name("kiln-exit".into()).spawn(|| {
            std::thread::sleep(Duration::from_secs(5));
            std::process::exit(0);
        });
    }

    #[repr(C)]
    struct ProcessMemoryCounters {
        cb: u32,
        page_fault_count: u32,
        peak_working_set_size: usize,
        working_set_size: usize,
        quota_peak_paged_pool_usage: usize,
        quota_paged_pool_usage: usize,
        quota_peak_non_paged_pool_usage: usize,
        quota_non_paged_pool_usage: usize,
        pagefile_usage: usize,
        peak_pagefile_usage: usize,
    }
    #[cfg(target_pointer_width = "64")]
    const _: () = assert!(std::mem::size_of::<ProcessMemoryCounters>() == 72);

    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn K32GetProcessMemoryInfo(
            process: *mut core::ffi::c_void,
            ppsmemcounters: *mut ProcessMemoryCounters,
            cb: u32,
        ) -> i32;
    }

    /// Resident working set of `pid` in kB (cheap Win32 query, thread-safe, no COM).
    pub(super) fn process_rss_kb(pid: u32) -> Option<u64> {
        // SAFETY: queries memory counters on a process handle that is always closed before return.
        let handle = unsafe { OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, false, pid) }.ok()?;
        let mut counters: ProcessMemoryCounters = unsafe { std::mem::zeroed() };
        counters.cb = std::mem::size_of::<ProcessMemoryCounters>() as u32;
        let ok = unsafe { K32GetProcessMemoryInfo(handle.0, &mut counters, counters.cb) };
        let _ = unsafe { CloseHandle(handle) };
        (ok != 0).then_some((counters.working_set_size as u64) / 1024)
    }

    /// Samples the cached WebView2 renderer PIDs (updated on the UI thread via `ProcessInfosChanged`).
    fn sample_now() {
        let pids = state().renderer_pids.clone();
        if pids.is_empty() {
            return;
        }
        let found: Vec<(u32, u64)> = pids.into_iter().filter_map(|pid| Some((pid, process_rss_kb(pid)?))).collect();
        let Some(&(pid, rss)) = found.iter().max_by_key(|(_, rss)| *rss) else { return };
        let mut s = state();
        let peak = s.sample.map_or(0, |p| p.peak_kb).max(rss);
        s.sample = Some(Sample { at: Instant::now(), pid, rss_kb: rss, peak_kb: peak, count: found.len() });
    }

    pub(super) fn system() -> System {
        let mut mem = MEMORYSTATUSEX { dwLength: std::mem::size_of::<MEMORYSTATUSEX>() as u32, ..Default::default() };
        // SAFETY: `dwLength` is initialized to the struct size as required by GlobalMemoryStatusEx.
        let (available_kb, total_kb) = if unsafe { GlobalMemoryStatusEx(&mut mem) }.is_ok() {
            (Some(mem.ullAvailPhys / 1024), Some(mem.ullTotalPhys / 1024))
        } else {
            (None, None)
        };
        System {
            load: None,
            cpus: std::thread::available_parallelism().ok().map(|n| n.get()),
            available_kb,
            total_kb,
        }
    }

    /// UI thread only: refreshes the cached renderer and browser PIDs from WebView2's process info collection.
    fn refresh_process_infos(env8: &ICoreWebView2Environment8) {
        let Ok(list) = (unsafe { env8.GetProcessInfos() }) else { return };
        let mut count = 0u32;
        if unsafe { list.Count(&mut count) }.is_err() {
            return;
        }
        let mut renderers = Vec::new();
        let mut browser = None;
        for i in 0..count {
            let Ok(info) = (unsafe { list.GetValueAtIndex(i) }) else { continue };
            let (mut pid, mut kind) = (0i32, COREWEBVIEW2_PROCESS_KIND::default());
            if unsafe { info.ProcessId(&mut pid) }.is_ok() && pid > 0 && unsafe { info.Kind(&mut kind) }.is_ok() {
                if kind == COREWEBVIEW2_PROCESS_KIND_RENDERER {
                    renderers.push(pid as u32);
                } else if kind == COREWEBVIEW2_PROCESS_KIND_BROWSER {
                    browser = Some(pid as u32);
                }
            }
        }
        let mut s = state();
        s.renderer_pids = renderers;
        if let Some(b) = browser {
            s.browser_pid = Some(b);
        }
    }

    /// Hooks WebView2's `ProcessFailed` event on the main window, starts the memory sampler, and logs one start line
    /// with the WebView2 runtime version (called from `lib.rs` setup right after `create_main_window`).
    pub fn watch_window(app: &tauri::AppHandle) {
        crate::winframes::watch_display();
        {
            let mut s = state();
            let now = Instant::now();
            s.window.get_or_insert(now);
            s.loaded.get_or_insert(now);
        }
        static SAMPLER: Once = Once::new();
        SAMPLER.call_once(|| {
            let _ = std::thread::Builder::new().name("kiln-webproc".into()).spawn(|| loop {
                sample_now();
                std::thread::sleep(SAMPLE_EVERY);
            });
        });
        let Some(w) = app.get_webview_window("main") else { return };
        // Serialize failures in the order WebView2 reported them. Only plain values leave the UI thread.
        let (send, receive) = std::sync::mpsc::channel();
        let handle = app.clone();
        if std::thread::Builder::new().name("kiln-recovery".into()).spawn(move || {
            for (now, failure) in receive {
                handle_failure(&handle, now, failure);
            }
        }).is_err() {
            log(&says_win_start(None, Some("worker")));
            return;
        }
        if w.with_webview(move |pw| {
            let env = pw.environment();
            let mut ver_pwstr = PWSTR::null();
            // SAFETY: COM call on the UI thread; `take_pwstr` frees the CoTaskMem buffer.
            let version = unsafe { env.BrowserVersionString(&mut ver_pwstr) }
                .ok()
                .filter(|_| !ver_pwstr.is_null())
                .map(|()| webview2_com::take_pwstr(ver_pwstr))
                .and_then(|v| runtime_version(&v));
            state().webview_version = version.clone();
            let controller = pw.controller();
            // SAFETY: COM calls on the UI thread inside Tauri's `with_webview`.
            let webview = match unsafe { controller.CoreWebView2() } {
                Ok(wv) => wv,
                Err(_) => {
                    log(&says_win_start(version.as_deref(), Some("CoreWebView2")));
                    return;
                }
            };
            let mut bpid = 0u32;
            if unsafe { webview.BrowserProcessId(&mut bpid) }.is_ok() && bpid != 0 {
                state().browser_pid = Some(bpid);
            }
            if let Ok(env8) = env.cast::<ICoreWebView2Environment8>() {
                refresh_process_infos(&env8);
                let mut info_token = 0i64;
                let info_handler = webview2_com::ProcessInfosChangedEventHandler::create(Box::new(|env_opt, _| {
                    if let Some(env) = env_opt
                        && let Ok(env8) = env.cast::<ICoreWebView2Environment8>()
                    {
                        refresh_process_infos(&env8);
                    }
                    Ok(())
                }));
                let _ = unsafe { env8.add_ProcessInfosChanged(&info_handler, &mut info_token) };
            }
            let mut token = 0i64;
            let handler = webview2_com::ProcessFailedEventHandler::create(Box::new(move |_wv, args| {
                if let Some(args) = args {
                    let failure = read_failure(&args);
                    if matches!(failure.kind, WinKind::RenderProcessExited | WinKind::BrowserProcessExited) {
                        // X must work even before the worker has checked for running tasks.
                        let mut s = state();
                        s.life.page_ended();
                        s.browser_exited |= failure.kind == WinKind::BrowserProcessExited;
                    }
                    let _ = send.send((Instant::now(), failure));
                }
                Ok(())
            }));
            let watch_err = unsafe { webview.add_ProcessFailed(&handler, &mut token) }.err().map(|_| "add_ProcessFailed");
            log(&says_win_start(version.as_deref(), watch_err));
        }).is_err() {
            log(&says_win_start(None, Some("with_webview")));
        }
    }

    pub(crate) fn current_running_work() -> RunningWork {
        let (servers, server_restart) = crate::supervise::active_servers();
        let updating = state().life.updating;
        RunningWork {
            tasks: crate::commands::app::running_tasks(),
            cooking: crate::commands::cook_ahead::any_running(),
            servers,
            server_restart,
            writing: crate::state::in_flight() != 0 || crate::snapshot::startup::status().phase == "preparing",
            updating,
            game_starting: crate::commands::launch::start_tracked(),
            folder_held: crate::folder::current().hold() != crate::folder::Hold::Free,
        }
    }

    /// Snapshot of lifecycle flags shared with `crate::winframes` so GPU-fallback recovery never races an active quit,
    /// browser-crash restart, native fallback dialog, or Windows installer handoff.
    pub(crate) fn lifecycle_flags() -> (bool, bool, bool) {
        let s = state();
        let dead_or_quitting = s.life.dead || s.life.quitting || s.restarting || s.recovery.fallback;
        let updating = s.life.updating;
        let dialog_open = FALLBACK_OPEN.load(Ordering::SeqCst);
        (dead_or_quitting, updating, dialog_open)
    }

    /// Reserve under the same task-table and lifecycle locks used by the crash path. A live
    /// page never has a manual bypass for edits, tasks, writes, or supervised servers.
    pub(crate) fn reserve_gpu_fallback_exit(work: &RunningWork) -> bool {
        crate::commands::app::begin_alone(|tasks| {
            let mut s = state();
            if s.life.dead || s.life.quitting || s.restarting || s.life.updating || s.life.unsaved
                || s.recovery.fallback || FALLBACK_OPEN.load(Ordering::SeqCst)
                || is_replacement() || crate::render::win_gpu_requested()
                || work.blocks_auto_restart() || !tasks.is_empty()
                || crate::folder::current().hold() != crate::folder::Hold::Free
                || crate::snapshot::startup::refusal().is_some()
                || crate::state::in_flight() != 0
            {
                return false;
            }
            s.restarting = true;
            s.life.begin_quit()
        })
    }

    /// Rolls back a reserved GPU-fallback exit if spawning the replacement executable failed.
    pub(crate) fn abort_gpu_fallback_exit() {
        let mut s = state();
        s.life.quitting = false;
        s.restarting = false;
    }

    /// Only the silent-page timers and double click come here. Never turn a slow save or a tray hide into a quit.
    pub(super) fn force_close<R: tauri::Runtime>(app: &tauri::AppHandle<R>, id: u64, second: bool, why: &str) {
        let mut confirmed = false;
        loop {
            let mut work = current_running_work();
            // A completed move or another launcher's lock must not trap this window.
            work.folder_held = matches!(crate::folder::current().hold(), crate::folder::Hold::Moving
                | crate::folder::Hold::Undoing | crate::folder::Hold::Leaving);
            let decision = crate::commands::app::begin_alone(|tasks| {
                let mut s = state();
                work.writing |= !tasks.is_empty() || crate::state::in_flight() != 0;
                s.life.force_close(id, second, &work, confirmed)
            });
            match decision {
                ForceClose::Keep => return,
                ForceClose::Quit => return exit_without_page(app, why),
                ForceClose::Confirm => {}
            }
            let body = wide("The launcher's page is not responding and reported unsaved changes. Quit and lose those changes?");
            let title = wide(APP_TITLE);
            // SAFETY: both buffers live through the synchronous dialog. The window's UI thread stays free.
            let answer = unsafe { MessageBoxW(None, PCWSTR(body.as_ptr()), PCWSTR(title.as_ptr()),
                MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) };
            if answer != IDYES {
                let mut s = state();
                if s.life.asked == id { s.life.cancel_close(); }
                return;
            }
            confirmed = true;
        }
    }

    fn read_failure(args: &ICoreWebView2ProcessFailedEventArgs) -> WinFailure {
        let mut raw_kind = COREWEBVIEW2_PROCESS_FAILED_KIND::default();
        // Zero is BrowserProcessExited. A failed property read must never cause a restart.
        let kind = unsafe { args.ProcessFailedKind(&mut raw_kind) }
            .map(|()| WinKind::from_raw(raw_kind.0)).unwrap_or(WinKind::Other(-1));

        let (reason, exit_code, description) = if let Ok(args2) = args.cast::<ICoreWebView2ProcessFailedEventArgs2>() {
            let mut raw_reason = COREWEBVIEW2_PROCESS_FAILED_REASON::default();
            let reason = unsafe { args2.Reason(&mut raw_reason) }.ok().map(|()| WinReason::from_raw(raw_reason.0));
            let mut code = 0i32;
            let exit_code = (kind != WinKind::RenderProcessUnresponsive)
                .then(|| unsafe { args2.ExitCode(&mut code) }.ok().map(|()| code))
                .flatten();
            let mut desc_pwstr = PWSTR::null();
            let desc = unsafe { args2.ProcessDescription(&mut desc_pwstr) }
                .ok()
                .filter(|_| !desc_pwstr.is_null())
                .map(|()| webview2_com::take_pwstr(desc_pwstr))
                .and_then(|d| sanitize_description(&d));
            (reason, exit_code, desc)
        } else {
            (None, None, None)
        };

        WinFailure { kind, reason, exit_code, description, runtime_version: state().webview_version.clone() }
    }

    fn handle_failure(app: &tauri::AppHandle, now: Instant, failure: WinFailure) {
        let kind = failure.kind;
        let sys = system();
        let work = if kind == WinKind::BrowserProcessExited { current_running_work() } else { RunningWork::default() };
        let released = if matches!(kind, WinKind::RenderProcessExited | WinKind::BrowserProcessExited) {
            release_page_resources()
        } else {
            String::new()
        };
        let already_restarted = is_replacement();

        let (line, action) = {
            let mut guard = state();
            let s = &mut *guard;
            let restarting = s.restarting || s.life.quitting;
            let action = win_step(kind, now, &mut s.recovery, &mut s.life, already_restarted, restarting, &work);
            if action == WinAction::Restart {
                s.restarting = true;
            }
            let since = |t: Option<Instant>| t.map(|t| now.saturating_duration_since(t));
            let ends = matches!(kind, WinKind::RenderProcessExited | WinKind::BrowserProcessExited).then_some(s.recovery.ends);
            let line = says_win_end(&failure, s.sample.as_ref(), now, (since(s.window), since(s.loaded)), &sys, ends, &action);
            if action == WinAction::Reload {
                s.loaded = Some(now);
            }
            (line, action)
        };

        log(&line);
        if !released.is_empty() {
            log(&format!("the ended page's {released} stopped (the backend's work goes on)"));
        }
        eprintln!("Kiln Launcher: {line}");

        // All WebView2 calls are dispatched back to the UI thread.
        match action {
            WinAction::LogOnly => {
                if kind == WinKind::GpuProcessExited {
                    crate::winframes::on_gpu_process_exited(app);
                }
            }
            WinAction::Unresponsive
            | WinAction::AlreadyRestarting
            | WinAction::FallbackBrowser(BrowserNoRestart::AlreadyInFallback) => {}
            WinAction::Reload => reload_page(app),
            WinAction::FallbackRender => show_fallback(app, false, None),
            WinAction::FallbackBrowser(_) => show_fallback(app, true, None),
            WinAction::Restart => restart_launcher(app, false),
        }
    }

    /// Called from a worker, so with_webview posts to the UI thread outside ProcessFailed. Tauri's window.reload()
    /// only returns the dispatch result. Check the actual COM result so a failed reload still offers a way out.
    fn reload_page(app: &tauri::AppHandle) {
        let Some(w) = app.get_webview_window("main") else { return };
        let handle = app.clone();
        if w.with_webview(move |pw| {
            {
                let s = state();
                if s.life.quitting || s.browser_exited || s.recovery.fallback { return; }
            }
            // SAFETY: Tauri runs the closure on WebView2's UI thread. No COM object escapes it.
            if unsafe { pw.controller().CoreWebView2().and_then(|wv| wv.Reload()) }.is_err() {
                reload_failed(&handle);
            }
        }).is_err() {
            reload_failed(app);
        }
    }

    fn reload_failed(app: &tauri::AppHandle) {
        state().recovery.fallback = true;
        log("PROBLEM: WebView2 could not reload the page. Showing the fallback.");
        show_fallback(app, false, None);
    }

    /// Only the replacement process waits. The current launcher keeps its locks through normal exit cleanup.
    fn restart_launcher(app: &tauri::AppHandle, manual: bool) {
        let args = restart_args(&std::env::args_os().skip(1).collect::<Vec<_>>());
        let work = current_running_work();
        // A task or an update may have begun since the event. Reserve the exit under the task table's lock.
        let reserved = crate::commands::app::begin_alone(|tasks| {
            let mut s = state();
            if s.life.quitting { return false; }
            let blocked = if manual { work.blocks_manual_restart() } else { work.blocks_auto_restart() };
            if blocked || !tasks.is_empty() || crate::folder::current().hold() != crate::folder::Hold::Free
                || crate::state::in_flight() != 0 || s.life.updating
            {
                s.restarting = false;
                s.recovery.fallback = true;
                return false;
            }
            s.life.begin_quit()
        });
        if !reserved {
            if !state().life.quitting {
                log("the launcher is still working. Waiting for the player to reload.");
                show_fallback(app, true, Some("Kiln is still working. Wait for it to finish, then choose Reload again.".into()));
            }
            return;
        }
        let child = std::env::current_exe().and_then(|exe| {
            std::process::Command::new(exe).args(args).env(WEBVIEW_RESTARTED, std::process::id().to_string()).spawn()
        });
        match child {
            Ok(_) => {
                log("started the replacement launcher. It will wait for this launcher to exit.");
                exit_failsafe();
                app.exit(0);
            }
            Err(e) => {
                {
                    let mut s = state();
                    s.life.quitting = false;
                    s.restarting = false;
                    s.recovery.fallback = true;
                }
                log(&format!("PROBLEM: could not restart the launcher ({:?}). Showing the fallback.", e.kind()));
                show_fallback(app, true, None);
            }
        }
    }

    #[derive(Clone, Copy, PartialEq, Eq)]
    enum FallbackChoice {
        Reload,
        Quit,
        Closed,
    }

    fn wide(s: &str) -> Vec<u16> {
        s.encode_utf16().chain([0]).collect()
    }

    /// Shows the native Windows fallback dialog on its own thread (never blocking Tauri's UI thread, so the main
    /// window's close button stays responsive at all times).
    fn show_fallback(app: &tauri::AppHandle, browser_exited: bool, note: Option<String>) {
        if FALLBACK_OPEN.swap(true, Ordering::SeqCst) {
            return;
        }
        log("the fallback message is up: Reload or Quit");
        let app = app.clone();
        let spawn = std::thread::Builder::new().name("kiln-fallback".into()).spawn(move || {
            let body = fallback_body(browser_exited, note.as_deref());
            let choice = ask_native(TITLE, &body);
            FALLBACK_OPEN.store(false, Ordering::SeqCst);
            match choice {
                FallbackChoice::Quit => quit(&app, "the player chose Quit on the fallback message"),
                FallbackChoice::Reload => {
                    if state().browser_exited {
                        log("the player chose \"Reload\" on the fallback message (restarting after WebView2's browser process ended)");
                        {
                            let mut s = state();
                            if s.restarting || s.life.quitting {
                                return;
                            }
                            s.restarting = true;
                        }
                        restart_launcher(&app, true);
                    } else {
                        log("the player chose \"Reload\" on the fallback message");
                        {
                            let mut s = state();
                            let now = Instant::now();
                            s.recovery.reload_clicked(now);
                            s.loaded = Some(now);
                        }
                        reload_page(&app);
                    }
                }
                FallbackChoice::Closed => {
                    log("the fallback message was closed: the window stays as it is");
                }
            }
        });
        if spawn.is_err() {
            FALLBACK_OPEN.store(false, Ordering::SeqCst);
        }
    }

    fn ask_native(title: &str, body: &str) -> FallbackChoice {
        const ID_RELOAD: i32 = 100;
        const ID_QUIT: i32 = 101;
        let app_title_w = wide(APP_TITLE);
        let title_w = wide(title);
        let body_w = wide(body);
        let reload_w = wide(RELOAD_LABEL);
        let quit_w = wide(QUIT_LABEL);
        let buttons = [
            TASKDIALOG_BUTTON { nButtonID: ID_RELOAD, pszButtonText: PCWSTR(reload_w.as_ptr()) },
            TASKDIALOG_BUTTON { nButtonID: ID_QUIT, pszButtonText: PCWSTR(quit_w.as_ptr()) },
        ];
        let mut cfg = TASKDIALOGCONFIG::default();
        cfg.cbSize = std::mem::size_of::<TASKDIALOGCONFIG>() as u32;
        cfg.hwndParent = HWND::default();
        cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION;
        cfg.pszWindowTitle = PCWSTR(app_title_w.as_ptr());
        cfg.Anonymous1 = TASKDIALOGCONFIG_0 { pszMainIcon: TD_WARNING_ICON };
        cfg.pszMainInstruction = PCWSTR(title_w.as_ptr());
        cfg.pszContent = PCWSTR(body_w.as_ptr());
        cfg.cButtons = buttons.len() as u32;
        cfg.pButtons = buttons.as_ptr();
        cfg.nDefaultButton = ID_RELOAD;
        let mut clicked = 0i32;
        // SAFETY: all wide string buffers and `buttons` live across the synchronous TaskDialogIndirect call.
        if unsafe { TaskDialogIndirect(&cfg, Some(&mut clicked), None, None) }.is_ok() {
            return match clicked {
                ID_RELOAD => FallbackChoice::Reload,
                ID_QUIT => FallbackChoice::Quit,
                _ => FallbackChoice::Closed,
            };
        }
        // Fallback if TaskDialogIndirect fails: plain MessageBoxW.
        let msg = wide(&format!("{title}\n\n{body}\n\nChoose Yes to reload, or No to quit."));
        // SAFETY: both wide string buffers are NUL-terminated and live across MessageBoxW.
        let r = unsafe { MessageBoxW(None, PCWSTR(msg.as_ptr()), PCWSTR(app_title_w.as_ptr()), MB_YESNO | MB_ICONWARNING) };
        if r == IDYES {
            FallbackChoice::Reload
        } else if r == IDNO {
            FallbackChoice::Quit
        } else {
            FallbackChoice::Closed
        }
    }

    /// Debug builds only: `KILN_LAUNCHER_TEST_KILL_PAGE=<seconds>` (or `<seconds>:browser`) terminates
    /// WebView2's render (or browser) process that long after each page start: the first render end reloads, the second
    /// shows the fallback.
    #[cfg(debug_assertions)]
    pub(super) fn test_kill_after_start() {
        use ::windows::Win32::System::Threading::{PROCESS_TERMINATE, TerminateProcess};
        let Some((secs, kill_browser)) = std::env::var("KILN_LAUNCHER_TEST_KILL_PAGE").ok().and_then(|v| parse_test_kill(&v)) else {
            return;
        };
        let target = if kill_browser { "browser" } else { "render" };
        log(&format!("test: WebView2's {target} process is ended in {secs} s (KILN_LAUNCHER_TEST_KILL_PAGE)"));
        std::thread::spawn(move || {
            std::thread::sleep(Duration::from_secs(secs));
            sample_now();
            let pid = if kill_browser {
                state().browser_pid
            } else {
                let s = state();
                s.sample.map(|sample| sample.pid).or_else(|| s.renderer_pids.first().copied())
            };
            if let Some(pid) = pid {
                // SAFETY: terminates only WebView2's own child process belonging to this launcher.
                if let Ok(handle) = unsafe { OpenProcess(PROCESS_TERMINATE, false, pid) } {
                    let _ = unsafe { TerminateProcess(handle, 1) };
                    let _ = unsafe { CloseHandle(handle) };
                }
            }
        });
    }
}

#[cfg(windows)]
pub use windows::{prepare, watch_window};
#[cfg(windows)]
pub(crate) use windows::{
    abort_gpu_fallback_exit, current_running_work, exit_failsafe, is_replacement, lifecycle_flags, reserve_gpu_fallback_exit,
};

#[cfg(test)]
mod tests {
    use super::*;

    fn at(base: Instant, secs: u64) -> Instant {
        base + Duration::from_secs(secs)
    }

    #[test]
    fn the_first_end_reloads_a_second_soon_after_shows_the_fallback() {
        let t = Instant::now();
        let mut r = Recovery::new();
        assert_eq!(r.ended(at(t, 100)), Step::Reload);
        assert!(!r.fallback);
        assert_eq!(r.ended(at(t, 130)), Step::Fallback, "30 s after the reload");
        assert!(r.fallback);
        // while the fallback is up, any end stays there (never a reload loop)
        assert_eq!(r.ended(at(t, 1000)), Step::Fallback);
        assert_eq!(r.ends, 3);
    }

    #[test]
    fn an_end_long_after_the_reload_reloads_again() {
        let t = Instant::now();
        let mut r = Recovery::new();
        assert_eq!(r.ended(at(t, 0)), Step::Reload);
        assert_eq!(r.ended(at(t, RETRY_WINDOW.as_secs())), Step::Reload, "at the window's end: a fresh reload");
        assert_eq!(r.ended(at(t, RETRY_WINDOW.as_secs() + 1)), Step::Fallback);
    }

    #[test]
    fn the_fallbacks_reload_gets_one_more_try_then_the_fallback_again() {
        let t = Instant::now();
        let mut r = Recovery::new();
        r.ended(at(t, 0));
        assert_eq!(r.ended(at(t, 5)), Step::Fallback);
        r.reload_clicked(at(t, 50));
        assert!(!r.fallback);
        assert_eq!(r.ended(at(t, 60)), Step::Fallback, "10 s after the player's reload");
        r.reload_clicked(at(t, 100));
        assert_eq!(r.ended(at(t, 100 + RETRY_WINDOW.as_secs() + 5)), Step::Reload, "long after it: automatic again");
    }

    #[test]
    fn a_dead_page_or_the_fallback_closes_at_once() {
        let t = Instant::now();
        let mut l = Life::new();
        l.page_ended();
        assert!(matches!(l.close_requested(t, false, true), Close::Now(_)));
        l.page_started();
        assert!(matches!(l.close_requested(t, true, true), Close::Now(_)), "the fallback screen is up");
        let mut l = Life::new();
        assert_eq!(l.close_requested(t, false, true), Close::Page(1), "a live page gets the request");
    }

    #[test]
    fn macos_closes_as_before_while_linux_and_windows_force_close() {
        // (review) macOS closes through Tauri as before; Linux and Windows watch the web process and force close
        let t = Instant::now();
        let mut l = Life::new();
        assert_eq!(l.close_requested(t, false, false), Close::Tauri);
        assert_eq!(l.close_requested(at(t, 1), false, false), Close::Tauri, "a second close too");
        l.page_ended();
        assert_eq!(l.close_requested(at(t, 2), true, false), Close::Tauri);
        assert_eq!(FORCES_CLOSE, cfg!(any(target_os = "linux", target_os = "windows")));
    }

    #[test]
    fn a_page_that_does_not_answer_is_not_waited_for() {
        let t = Instant::now();
        let mut l = Life::new();
        let Close::Page(id) = l.close_requested(t, false, true) else { panic!() };
        assert_eq!(l.after_wait(id, at(t, 5)), AfterWait::Quit("the page did not answer the close"));
        // a second close before the answer quits at once
        assert!(matches!(l.close_requested(at(t, 1), false, true), Close::Now(_)));
        // past the wait, a new request is the page's again
        let Close::Page(id2) = l.close_requested(at(t, 10), false, true) else { panic!() };
        assert_eq!(id2, 2);
        assert_eq!(l.after_wait(id, at(t, 10)), AfterWait::Done, "the older request's wait no longer decides");
    }

    #[test]
    fn a_page_asking_about_unsaved_work_keeps_the_window() {
        let t = Instant::now();
        let mut l = Life::new();
        let Close::Page(id) = l.close_requested(t, false, true) else { panic!() };
        l.page_answered(true);
        assert_eq!(l.after_wait(id, at(t, 5)), AfterWait::Done, "the player decides");
        // the player chose Stay, then closes again: the page gets it again (not a forced close)
        assert_eq!(l.close_requested(at(t, 6), false, true), Close::Page(2));
        l.page_answered(false);
        assert_eq!(l.after_wait(2, at(t, 11)), AfterWait::Quit("the page said it closes the window, and the window is still there"));
    }

    #[test]
    fn a_slow_page_with_unsaved_work_is_not_quit_after_5_s() {
        // (review) a live page on a loaded box can take longer than 5 s to answer: with unsaved work it gets 30 s, and
        // impatient clicks neither force the close nor make the wait longer
        let t = Instant::now();
        let mut l = Life::new();
        l.page_unsaved(true);
        let Close::Page(id) = l.close_requested(t, false, true) else { panic!() };
        assert_eq!(l.after_wait(id, at(t, 5)), AfterWait::Again(CLOSE_UNSAVED_WITHIN - Duration::from_secs(5)));
        assert_eq!(l.close_requested(at(t, 6), false, true), Close::Waiting, "a second close while it is slow");
        assert_eq!(l.after_wait(id, at(t, 12)), AfterWait::Again(CLOSE_UNSAVED_WITHIN - Duration::from_secs(12)));
        // its answer comes: the player decides
        l.page_answered(true);
        assert_eq!(l.after_wait(id, at(t, 30)), AfterWait::Done);
        // a page that never answers still lets the window go
        let mut l = Life::new();
        l.page_unsaved(true);
        let Close::Page(id) = l.close_requested(t, false, true) else { panic!() };
        assert_eq!(l.after_wait(id, at(t, 30)), AfterWait::Quit("the page did not answer the close"));
        // the work saved again: 5 s as before
        let mut l = Life::new();
        l.page_unsaved(true);
        l.page_unsaved(false);
        let Close::Page(id) = l.close_requested(t, false, true) else { panic!() };
        assert_eq!(l.after_wait(id, at(t, 5)), AfterWait::Quit("the page did not answer the close"));
    }

    #[test]
    fn a_page_that_ended_has_no_unsaved_work_left() {
        let t = Instant::now();
        let mut l = Life::new();
        l.page_unsaved(true);
        l.page_ended();
        assert!(matches!(l.close_requested(t, false, true), Close::Now(_)), "a dead page closes at once");
        // a word of the dead page arriving late counts for nothing
        l.page_unsaved(true);
        l.page_started();
        let Close::Page(id) = l.close_requested(at(t, 1), false, true) else { panic!() };
        assert_eq!(l.after_wait(id, at(t, 6)), AfterWait::Quit("the page did not answer the close"));
        // the page ending during the wait: no longer waited for
        let mut l = Life::new();
        l.page_unsaved(true);
        let Close::Page(id) = l.close_requested(t, false, true) else { panic!() };
        l.page_ended();
        assert_eq!(l.after_wait(id, at(t, 5)), AfterWait::Quit("the page did not answer the close"));
    }

    #[test]
    fn the_launcher_quits_once() {
        // (review) a forced close, the fallback's Quit and any other exit quit once: no second app.exit, which after
        // the event loop ended would be Tauri's process::exit in the middle of RunEvent::Exit
        let t = Instant::now();
        let mut l = Life::new();
        let Close::Page(id) = l.close_requested(t, false, true) else { panic!() };
        assert!(l.begin_quit());
        assert!(!l.begin_quit(), "the second quit does nothing");
        assert_eq!(l.after_wait(id, at(t, 5)), AfterWait::Done, "the wait quits nothing once the launcher quits");
        l.page_ended();
        assert_eq!(l.close_requested(at(t, 6), false, true), Close::Tauri, "a close while quitting");
    }

    #[test]
    fn a_reloaded_page_takes_closes_again() {
        let t = Instant::now();
        let mut l = Life::new();
        l.page_ended();
        assert!(matches!(l.close_requested(t, false, true), Close::Now(_)));
        l.page_started();
        assert_eq!(l.close_requested(t, false, true), Close::Page(1));
    }

    #[test]
    fn the_end_line_says_everything_in_one_line() {
        let t = Instant::now();
        let s = Sample { at: t, pid: 4242, rss_kb: 812 * 1024, peak_kb: 905 * 1024, count: 1 };
        let sys = System { load: Some([54.1, 48.22, 30.0]), cpus: Some(16), available_kb: Some(2 * 1024 * 1024), total_kb: Some(32 * 1024 * 1024) };
        let line = says_end(Ended::Crashed, Some(&s), at(t, 7), (Some(Duration::from_secs(7980)), Some(Duration::from_secs(65))), &sys, 1, Step::Reload);
        assert!(line.starts_with("PROBLEM: the page's web process ended (Crashed); "), "the line before 31.13 still matches: {line}");
        for part in ["(pid 4242) used 812 MB 7 s ago", "largest this start 905 MB; 1 web process)", "the launcher up 2 h 13 min",
            "this page 1 min 5 s", "load 54.10 48.22 30.00 on 16 CPUs", "memory available 2.0 GB of 32.0 GB", "end 1 this start: loading the page again"] {
            assert!(line.contains(part), "{part:?} in {line}");
        }
        assert!(!line.contains('\n'));
        let line = says_end(Ended::ExceededMemoryLimit, None, t, (None, None), &System::default(), 2, Step::Fallback);
        assert!(line.starts_with("PROBLEM: the page's web process ended (ExceededMemoryLimit) (over WebKit's memory limit); its memory was never sampled"), "{line}");
        assert!(line.contains("load not known") && line.contains("memory available not known") && line.contains("fallback screen"), "{line}");
        assert_eq!(Ended::Other(9).name(), "unknown reason 9");
    }

    #[test]
    fn proc_files_are_read_as_the_kernel_writes_them() {
        assert_eq!(parse_stat("4242 (WebKitWebProces) S 4100 4242 4100 0 -1"), Some(("WebKitWebProces".into(), 4100)));
        // a name with spaces and parentheses
        assert_eq!(parse_stat("7 (a (b) c) R 1 7 7"), Some(("a (b) c".into(), 1)));
        assert_eq!(parse_stat("garbage"), None);
        let status = "Name:\tWebKitWebProces\nVmPeak:\t 999 kB\nVmRSS:\t  831488 kB\n";
        assert_eq!(kb_of(status, "VmRSS"), Some(831488));
        assert_eq!(kb_of(status, "VmSwap"), None);
        assert_eq!(kb_of("MemTotal:       32617856 kB\nMemAvailable:    2154320 kB\n", "MemAvailable"), Some(2154320));
        assert_eq!(parse_loadavg("54.12 48.20 30.01 12/3456 98765\n"), Some([54.12, 48.20, 30.01]));
        assert_eq!(parse_loadavg("1.0"), None);
        assert!(is_web_process("WebKitWebProces") && !is_web_process("WebKitNetworkPr"));
    }

    #[test]
    fn web_processes_behind_bwrap_are_found() {
        // launcher 100 -> WebKitNetworkProcess 101; bwrap 102 -> bwrap 103 -> WebKitWebProcess 104; another program 200 -> 201
        let tree = [(101, 100), (102, 100), (103, 102), (104, 103), (201, 200), (100, 1)];
        let mut d = descendants(&tree, 100);
        d.sort();
        assert_eq!(d, vec![101, 102, 103, 104]);
        assert!(descendants(&tree, 999).is_empty());
    }

    #[test]
    fn spans_read_well() {
        assert_eq!(span(Duration::from_secs(7)), "7 s");
        assert_eq!(span(Duration::from_secs(184)), "3 min 4 s");
        assert_eq!(span(Duration::from_secs(7980)), "2 h 13 min");
    }

    #[test]
    fn win_timeouts_and_double_clicks_leave_backend_work_alone() {
        let t = Instant::now();
        for work in [
            RunningWork { tasks: vec!["runtime_install".into()], ..Default::default() },
            RunningWork { tasks: vec!["update_install".into()], ..Default::default() },
            RunningWork { writing: true, ..Default::default() },
            RunningWork { updating: true, ..Default::default() },
            RunningWork { cooking: true, ..Default::default() },
            RunningWork { servers: vec!["server".into()], ..Default::default() },
            RunningWork { server_restart: true, ..Default::default() },
            RunningWork { folder_held: true, ..Default::default() },
            RunningWork { game_starting: true, ..Default::default() },
        ] {
            for dirty in [false, true] {
                let mut l = Life::new();
                l.page_unsaved(dirty);
                let Close::Page(id) = l.close_requested(t, false, true) else { panic!() };
                assert_eq!(l.force_close(id, true, &work, false), ForceClose::Keep);
                let delay = if dirty { 30 } else { 5 };
                assert!(matches!(l.after_wait(id, at(t, delay)), AfterWait::Quit(_)));
                assert_eq!(l.force_close(id, false, &work, false), ForceClose::Keep, "{work:?}");
                assert!(!l.quitting);
                assert!(matches!(l.close_requested(at(t, 40), false, true), Close::Page(_)));
            }
        }
    }

    #[test]
    fn win_unsaved_timeout_requires_consent_and_rechecks_the_original_request() {
        let t = Instant::now();
        let idle = RunningWork::default();
        let mut l = Life::new();
        l.page_unsaved(true);
        let Close::Page(id) = l.close_requested(t, false, true) else { panic!() };
        assert_eq!(l.force_close(id, false, &idle, false), ForceClose::Confirm);
        assert!(!l.quitting);
        let mut accepted = l.clone();
        assert_eq!(accepted.force_close(id, false, &idle, true), ForceClose::Quit);
        assert_eq!(accepted.force_close(id, false, &idle, true), ForceClose::Keep);
        let mut saving = l.clone();
        assert_eq!(saving.force_close(id, false, &RunningWork { writing: true, ..Default::default() }, true), ForceClose::Keep);
        l.page_answered(true);
        assert_eq!(l.force_close(id, false, &idle, true), ForceClose::Keep);
        l.page_unsaved(false);
        let Close::Page(fresh) = l.close_requested(at(t, 32), false, true) else { panic!() };
        assert_eq!(l.force_close(id, false, &idle, true), ForceClose::Keep);
        assert_eq!(l.force_close(fresh, false, &idle, false), ForceClose::Quit);
    }

    #[test]
    fn win_tray_hide_page_replacement_and_update_retire_old_timers() {
        let t = Instant::now();
        let idle = RunningWork::default();
        let mut l = Life::new();
        let Close::Page(id) = l.close_requested(t, false, true) else { panic!() };
        l.cancel_close();
        l.page_answered(false); // a late reply cannot close a window hidden since then
        assert_eq!(l.force_close(id, false, &idle, false), ForceClose::Keep);
        let Close::Page(next) = l.close_requested(at(t, 2), false, true) else { panic!() };
        l.updating = true;
        assert_eq!(l.force_close(next, true, &idle, false), ForceClose::Keep);
        assert_eq!(l.force_close(next, false, &idle, false), ForceClose::Keep);
        assert!(!l.quitting);
    }

    #[test]
    fn win_mixed_failures_share_one_attempt() {
        let t = Instant::now();
        let (mut r, mut l) = (Recovery::new(), Life::new());
        let idle = RunningWork::default();
        assert_eq!(win_step(WinKind::RenderProcessExited, t, &mut r, &mut l, false, false, &idle), WinAction::Reload);
        assert_eq!(win_step(WinKind::BrowserProcessExited, at(t, 2), &mut r, &mut l, false, false, &idle),
            WinAction::FallbackBrowser(BrowserNoRestart::RecentlyReloaded));
        let mut child = Recovery::new();
        child.reload_clicked(t);
        assert_eq!(win_step(WinKind::RenderProcessExited, at(t, 2), &mut child, &mut l, true, false, &idle), WinAction::FallbackRender);
    }

    #[test]
    fn win_render_process_exited_reloads_once_then_falls_back_and_marks_page_dead() {
        let t = Instant::now();
        let mut r = Recovery::new();
        let mut l = Life::new();
        l.page_unsaved(true);
        assert_eq!(win_step(WinKind::RenderProcessExited, at(t, 10), &mut r, &mut l, false, false, &RunningWork::default()), WinAction::Reload);
        assert!(l.dead, "a crashed render process marks the page dead so X closes at once");
        assert!(matches!(l.close_requested(at(t, 11), r.fallback, true), Close::Now(_)));
        // page comes back after reload, then crashes again within RETRY_WINDOW -> fallback
        l.page_started();
        assert!(!l.dead);
        assert_eq!(win_step(WinKind::RenderProcessExited, at(t, 40), &mut r, &mut l, false, false, &RunningWork::default()), WinAction::FallbackRender);
        assert!(r.fallback && l.dead);
        assert!(matches!(l.close_requested(at(t, 41), r.fallback, true), Close::Now("the fallback screen is up")));
        // a further crash while fallback is up stays on fallback (never loops)
        assert_eq!(win_step(WinKind::RenderProcessExited, at(t, 500), &mut r, &mut l, false, false, &RunningWork::default()), WinAction::FallbackRender);
        // clicking Reload gives one more automatic try long after, or fallback if it dies soon
        r.reload_clicked(at(t, 510));
        assert_eq!(win_step(WinKind::RenderProcessExited, at(t, 510 + RETRY_WINDOW.as_secs() + 1), &mut r, &mut l, false, false, &RunningWork::default()), WinAction::Reload);
    }

    #[test]
    fn win_render_unresponsive_and_self_recovering_processes_only_log() {
        let t = Instant::now();
        let mut r = Recovery::new();
        let mut l = Life::new();
        l.page_unsaved(true);
        assert_eq!(win_step(WinKind::RenderProcessUnresponsive, t, &mut r, &mut l, false, false, &RunningWork::default()), WinAction::Unresponsive);
        assert!(!l.dead && !r.fallback && r.ends == 0, "unresponsive page may only be busy: no reload, unsaved work kept");
        // The 30 s deadline leads to confirmation on Windows, never automatic discard.
        let Close::Page(id) = l.close_requested(at(t, 1), false, true) else { panic!() };
        assert_eq!(l.after_wait(id, at(t, 6)), AfterWait::Again(CLOSE_UNSAVED_WITHIN - Duration::from_secs(5)));
        assert_eq!(l.after_wait(id, at(t, 31)), AfterWait::Quit("the page did not answer the close"));
        assert_eq!(l.force_close(id, false, &RunningWork::default(), false), ForceClose::Confirm);

        for kind in [
            WinKind::GpuProcessExited,
            WinKind::UtilityProcessExited,
            WinKind::FrameRenderProcessExited,
            WinKind::SandboxHelperProcessExited,
            WinKind::PpapiPluginProcessExited,
            WinKind::PpapiBrokerProcessExited,
            WinKind::UnknownProcessExited,
            WinKind::Other(99),
        ] {
            let mut r = Recovery::new();
            let mut l = Life::new();
            assert_eq!(win_step(kind, t, &mut r, &mut l, false, false, &RunningWork::default()), WinAction::LogOnly, "{kind:?}");
            assert!(!l.dead && !r.fallback && r.ends == 0, "{kind:?} recovers by itself");
        }
    }

    #[test]
    fn win_browser_process_exited_restarts_once_unless_guarded_or_work_runs() {
        let t = Instant::now();
        // Clean idle start: restarts once
        let mut r = Recovery::new();
        let mut l = Life::new();
        assert_eq!(win_step(WinKind::BrowserProcessExited, t, &mut r, &mut l, false, false, &RunningWork::default()), WinAction::Restart);
        assert!(l.dead && r.ends == 1 && !r.fallback);

        // Already restarted in this chain: loop guard forces fallback
        let mut r = Recovery::new();
        let mut l = Life::new();
        assert_eq!(
            win_step(WinKind::BrowserProcessExited, t, &mut r, &mut l, true, false, &RunningWork::default()),
            WinAction::FallbackBrowser(BrowserNoRestart::AlreadyRestarted),
        );
        assert!(l.dead && r.fallback && r.ends == 1);

        // Second event while a restart is already under way: never spawns a second restart or a dialog
        let mut r = Recovery::new();
        let mut l = Life::new();
        assert_eq!(win_step(WinKind::BrowserProcessExited, t, &mut r, &mut l, false, true, &RunningWork::default()), WinAction::AlreadyRestarting);
        assert!(!r.fallback);
        assert_eq!(win_step(WinKind::RenderProcessExited, t, &mut r, &mut l, false, true, &RunningWork::default()), WinAction::AlreadyRestarting);

        // Fallback already up from earlier render crashes: stays on fallback
        let mut r = Recovery::new();
        r.ended(at(t, 0));
        r.ended(at(t, 5));
        assert!(r.fallback);
        let mut l = Life::new();
        assert_eq!(
            win_step(WinKind::BrowserProcessExited, at(t, 10), &mut r, &mut l, false, false, &RunningWork::default()),
            WinAction::FallbackBrowser(BrowserNoRestart::AlreadyInFallback),
        );

        // Running install, download, cook, background cook, server, game start, or folder move: NEVER auto-restart
        let busy_cases: Vec<(&str, RunningWork, &str)> = vec![
            ("install task", RunningWork { tasks: vec!["runtime_install".into()], ..Default::default() }, "tasks: 1"),
            ("download task", RunningWork { tasks: vec!["nexus_download".into()], ..Default::default() }, "tasks: 1"),
            ("cook task", RunningWork { tasks: vec!["cook_run".into()], ..Default::default() }, "tasks: 1"),
            ("background cook", RunningWork { cooking: true, ..Default::default() }, "background cook"),
            ("running server", RunningWork { servers: vec!["my-server".into()], ..Default::default() }, "servers: 1"),
            ("save", RunningWork { writing: true, ..Default::default() }, "file operations"),
            ("installer", RunningWork { updating: true, ..Default::default() }, "launcher update"),
            ("restart due", RunningWork { server_restart: true, ..Default::default() }, "server restart"),
            ("game starting", RunningWork { game_starting: true, ..Default::default() }, "game starting"),
            ("data folder move", RunningWork { folder_held: true, ..Default::default() }, "data folder move"),
        ];
        for (label, work, expect) in busy_cases {
            let mut r = Recovery::new();
            let mut l = Life::new();
            assert!(work.blocks_auto_restart(), "{label}");
            assert_eq!(
                win_step(WinKind::BrowserProcessExited, t, &mut r, &mut l, false, false, &work),
                WinAction::FallbackBrowser(BrowserNoRestart::WorkRunning(expect.into())),
                "{label}"
            );
            assert!(l.dead && r.fallback, "{label} shows fallback and dead page still closes at once");
        }

        // Manual restart on the fallback: tasks/cooks still block, a server alone does not (supervise::leaving hands it off)
        assert!(!RunningWork { servers: vec!["s1".into()], ..Default::default() }.blocks_manual_restart());
        assert!(RunningWork { tasks: vec!["update_install".into()], ..Default::default() }.blocks_manual_restart());
        assert!(RunningWork { cooking: true, ..Default::default() }.blocks_manual_restart());
        assert!(RunningWork { writing: true, ..Default::default() }.blocks_manual_restart());
        assert!(RunningWork { updating: true, ..Default::default() }.blocks_manual_restart());
        assert!(RunningWork { server_restart: true, ..Default::default() }.blocks_manual_restart());
    }

    #[test]
    fn win_log_lines_hold_all_fields_in_one_line_without_user_paths() {
        let t = Instant::now();
        let s = Sample { at: t, pid: 9120, rss_kb: 418 * 1024, peak_kb: 512 * 1024, count: 1 };
        let sys = System { load: None, cpus: Some(16), available_kb: Some(8 * 1024 * 1024), total_kb: Some(32 * 1024 * 1024) };
        let f = WinFailure {
            kind: WinKind::RenderProcessExited,
            reason: Some(WinReason::Crashed),
            exit_code: Some(-1073741819),
            description: Some("Renderer\nProcess".into()),
            runtime_version: Some("131.0.2903.112".into()),
        };
        let line = says_win_end(&f, Some(&s), at(t, 4), (Some(Duration::from_secs(862)), Some(Duration::from_secs(860))), &sys, Some(1), &WinAction::Reload);
        assert!(!line.contains('\n'), "{line}");
        for part in [
            "PROBLEM: the page's web process ended (RenderProcessExited; reason Crashed; exit code -1073741819 (0xc0000005); process \"Renderer Process\"; WebView2 131.0.2903.112)",
            "(pid 9120) used 418 MB 4 s ago (largest this start 512 MB; 1 web process)",
            "the launcher up 14 min 22 s, this page 14 min 20 s",
            "memory available 8.0 GB of 32.0 GB",
            "end 1 this start: loading the page again (the backend keeps running)",
        ] {
            assert!(line.contains(part), "{part:?} in {line}");
        }
        assert!(!line.contains("load not known"), "Windows has no /proc/loadavg: {line}");

        // Even a basename, a server id or a COM error can contain personal data.
        let path_desc = WinFailure {
            kind: WinKind::UtilityProcessExited,
            reason: Some(WinReason::Terminated),
            exit_code: Some(1),
            description: Some(r"C:\Users\Alice\AppData\Local\helper.exe".into()),
            runtime_version: Some("131.0.2903.112".into()),
        };
        let line = says_win_end(&path_desc, None, t, (Some(Duration::from_secs(10)), Some(Duration::from_secs(9))), &System::default(), None, &WinAction::LogOnly);
        assert!(!line.contains("Alice") && !line.contains("Users"), "user path leaked: {line}");
        assert!(!line.contains("helper.exe") && line.contains("recovers this process by itself"), "{line}");
        assert_eq!(sanitize_description("Alice and her file contents"), None);
        assert_eq!(sanitize_description("Network Service").as_deref(), Some("Network Service"));
        let work = RunningWork { servers: vec!["Alice".into()], tasks: vec!["Alice".into()], ..Default::default() };
        assert_eq!(work.describe(), "tasks: 1; servers: 1");
        assert!(!says_win_start(Some("131.0.2903.112 Alice"), Some("Alice")).contains("Alice"));
        assert!(!line.contains("end "), "self-recovering process has no end count: {line}");

        // Unresponsive line and start line
        let unresp = WinFailure {
            kind: WinKind::RenderProcessUnresponsive,
            reason: Some(WinReason::Unresponsive),
            exit_code: None,
            description: None,
            runtime_version: Some("131.0.2903.112".into()),
        };
        let uline = says_win_end(&unresp, None, t, (None, None), &System::default(), None, &WinAction::Unresponsive);
        assert!(uline.contains("is unresponsive (RenderProcessUnresponsive; reason Unresponsive; WebView2 131.0.2903.112)"), "{uline}");
        assert!(uline.contains("not reloading (the page may only be busy"), "{uline}");
        assert_eq!(says_win_start(Some("131.0.2903.112"), None), "WebView2 131.0.2903.112");
        assert_eq!(says_win_start(None, Some("E_FAIL")), "WebView2 not known (could not watch ProcessFailed)");

        // Enum raw conversions
        assert_eq!(WinKind::from_raw(0), WinKind::BrowserProcessExited);
        assert_eq!(WinKind::from_raw(1), WinKind::RenderProcessExited);
        assert_eq!(WinKind::from_raw(2), WinKind::RenderProcessUnresponsive);
        assert_eq!(WinKind::from_raw(6), WinKind::GpuProcessExited);
        assert_eq!(WinKind::from_raw(42), WinKind::Other(42));
        assert_eq!(WinReason::from_raw(3), WinReason::Crashed);
        assert_eq!(WinReason::from_raw(5), WinReason::OutOfMemory);
        assert_eq!(WinReason::from_raw(99), WinReason::Other(99));
        assert_eq!(format_exit_code(1), "1");
        assert_eq!(format_exit_code(-1073741819), "-1073741819 (0xc0000005)");
    }

    #[test]
    fn win_restart_args_keeps_mode_flags_and_drops_one_shot_links_and_files() {
        let os = |xs: &[&str]| xs.iter().map(std::ffi::OsString::from).collect::<Vec<_>>();
        assert_eq!(restart_args(&os(&["--deck"])), os(&["--deck"]));
        assert_eq!(restart_args(&os(&["--desktop", "--gpu-render", "--software-render"])),
                   os(&["--desktop", "--gpu-render", "--software-render"]));
        assert_eq!(restart_args(&os(&["--desktop", "--nxm", "nxm://enshrouded/mods/1/files/2"])), os(&["--desktop"]));
        assert_eq!(restart_args(&os(&["--link", "kiln://crucible/H7QK-3MZP"])), os(&[]));
        assert_eq!(restart_args(&os(&[r"C:\Users\Alice\Downloads\mod.kiln"])), os(&[]));
        assert_eq!(restart_args(&os(&["nxm://enshrouded/mods/1/files/2"])), os(&[]));
        assert_eq!(restart_args(&os(&["--open-mod", r"C:\mods\file.kilnpack"])), os(&[]));
        assert_eq!(restart_args(&os(&["--link=kiln://mod", "--unknown", "--deck", "--desktop"])), os(&["--deck", "--desktop"]));
        assert_eq!(parse_test_kill("3"), Some((3, false)));
        assert_eq!(parse_test_kill("3:render"), Some((3, false)));
        assert_eq!(parse_test_kill("5:browser"), Some((5, true)));
        assert_eq!(parse_test_kill("bad"), None);
    }

    #[cfg(windows)]
    #[test]
    fn win_memory_queries_read_self_and_system() {
        let rss = windows::process_rss_kb(std::process::id()).expect("working set of own process");
        assert!(rss > 0, "expected non-zero working set, got {rss} kB");
        let sys = windows::system();
        let avail = sys.available_kb.expect("GlobalMemoryStatusEx available");
        let total = sys.total_kb.expect("GlobalMemoryStatusEx total");
        assert!(total > 0 && avail <= total, "avail={avail} total={total}");
    }
}
