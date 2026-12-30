// Windows WebView2 frame-stall watcher (src-tauri/src/winframes.rs).
// On Windows, GPU drawing can stop 3-6 s after startup (or never produce a first frame) while JavaScript, timers, and
// Tauri IPC keep running. This runs a light timer watch ONLY on Windows: asks for one animation frame every few seconds
// during the first minute after startup and after the window is shown again, then goes dormant until shown again or
// woken by `kiln://render-probe` (after `GpuProcessExited`). Reports strictly on a timer (never from inside rAF),
// never skips solely because `document.visibilityState === "hidden"` (the backend checks real Win32 visibility,
// minimized, cloaked, occluded, and tray state), and stops permanently when the backend says "stop".
// Linux and macOS never start this watcher.
import { useEffect } from "react";
import * as api from "../api/commands";
import type { FrameStallReport, StallAction } from "../api/commands";
import { useAppInfo } from "../api/hooks";
import { isInTray, pageHidden, subscribePageHidden } from "./pageHidden";

/** How long the light watch stays active after startup or after the window is shown again (ms). */
export const WATCH_ACTIVE_MS = 60_000;
/** Interval between single-frame probes while active (ms). */
export const PROBE_EVERY_MS = 3_000;
/** How long to wait for one animation frame before reporting a stall on the timer (ms). */
export const STALL_TIMEOUT_MS = 5_000;
/** Backoff when the backend skipped because the window is minimized, cloaked, or occluded (ms). */
export const SKIP_BACKOFF_MS = 15_000;

export interface FrameWatchDeps {
  now: () => number;
  wait: (cb: () => void, ms: number) => number;
  cancelWait: (id: number) => void;
  frame: (cb: () => void) => number;
  cancelFrame: (id: number) => void;
  inTray: () => boolean;
  visibilityState: () => string;
  pageHidden: () => boolean;
  report: (r: FrameStallReport) => Promise<StallAction>;
}

export interface FrameWatchHandle {
  /** Extends the active window by WATCH_ACTIVE_MS; `immediate` starts a probe right away if idle/dormant/backed off. */
  wake: (immediate?: boolean) => void;
  /** Runs the single post-nudge frame check (used when backend already nudged on repeated `GpuProcessExited`). */
  checkAfterNudge: () => void;
  /** Pauses probing while the window is hidden in the tray. */
  pause: () => void;
  /** Stops all timers and frames permanently. */
  stop: () => void;
}

type Phase = "dormant" | "waiting_probe" | "probing" | "checking_nudge" | "reporting";

/** Pure timer-driven frame watcher. Starts probing immediately unless `inTray()` is true. */
export function watchFrames(deps: FrameWatchDeps): FrameWatchHandle {
  let stopped = false;
  let activeUntil = deps.now() + WATCH_ACTIVE_MS;
  let anyFrame = false;
  let framesSeen = 0;
  let phase: Phase = "dormant";
  let timer = 0;
  let raf = 0;
  let gen = 0;

  const clearPending = () => {
    if (timer) {
      deps.cancelWait(timer);
      timer = 0;
    }
    if (raf) {
      deps.cancelFrame(raf);
      raf = 0;
    }
  };

  const scheduleProbe = (delayMs: number) => {
    clearPending();
    if (stopped || deps.inTray()) {
      phase = "dormant";
      return;
    }
    if (deps.now() + delayMs > activeUntil) {
      phase = "dormant";
      return;
    }
    phase = "waiting_probe";
    const myGen = gen;
    timer = deps.wait(() => {
      timer = 0;
      if (stopped || myGen !== gen) return;
      runProbe();
    }, delayMs);
  };

  const sendReport = (stage: FrameStallReport["stage"], resumed: boolean | undefined, myGen: number) => {
    phase = "reporting";
    const payload: FrameStallReport = {
      stage,
      visibilityState: deps.visibilityState(),
      pageHidden: deps.pageHidden(),
      anyFrame,
      framesSeen,
      ...(resumed !== undefined ? { resumed } : {}),
    };
    deps.report(payload).then(
      (action) => {
        if (stopped || myGen !== gen) return;
        if (action === "stop") {
          stopped = true;
          clearPending();
          phase = "dormant";
          return;
        }
        if (action === "check") {
          runAfterNudgeCheck();
          return;
        }
        if (action === "watch") {
          activeUntil = Math.max(activeUntil, deps.now() + WATCH_ACTIVE_MS);
          scheduleProbe(PROBE_EVERY_MS);
          return;
        }
        scheduleProbe(SKIP_BACKOFF_MS);
      },
      () => {
        if (stopped || myGen !== gen) return;
        scheduleProbe(SKIP_BACKOFF_MS);
      },
    );
  };

  const runProbe = () => {
    clearPending();
    if (stopped || deps.inTray()) {
      phase = "dormant";
      return;
    }
    phase = "probing";
    const myGen = ++gen;
    raf = deps.frame(() => {
      raf = 0;
      if (stopped || myGen !== gen) return;
      clearPending();
      anyFrame = true;
      framesSeen += 1;
      scheduleProbe(PROBE_EVERY_MS);
    });
    timer = deps.wait(() => {
      timer = 0;
      if (stopped || myGen !== gen) return;
      if (raf) {
        deps.cancelFrame(raf);
        raf = 0;
      }
      sendReport("stalled", undefined, myGen);
    }, STALL_TIMEOUT_MS);
  };

  const runAfterNudgeCheck = () => {
    clearPending();
    if (stopped || deps.inTray()) {
      phase = "dormant";
      return;
    }
    phase = "checking_nudge";
    const myGen = ++gen;
    raf = deps.frame(() => {
      raf = 0;
      if (stopped || myGen !== gen) return;
      clearPending();
      anyFrame = true;
      framesSeen += 1;
      sendReport("afterNudge", true, myGen);
    });
    timer = deps.wait(() => {
      timer = 0;
      if (stopped || myGen !== gen) return;
      if (raf) {
        deps.cancelFrame(raf);
        raf = 0;
      }
      sendReport("afterNudge", false, myGen);
    }, STALL_TIMEOUT_MS);
  };

  // Start the first probe immediately (catches both 0-frame starts within ~5 s and 3-6 s blackouts on later probes).
  if (!deps.inTray()) {
    runProbe();
  }

  return {
    wake(immediate = false) {
      if (stopped || deps.inTray()) return;
      activeUntil = Math.max(activeUntil, deps.now() + WATCH_ACTIVE_MS);
      // Never restart an already-running probe/check/report: resetting a 5 s stall timer on focus or repeated GPU exits
      // could delay or suppress stall detection.
      if (phase === "probing" || phase === "checking_nudge" || phase === "reporting") return;
      if (immediate || phase === "dormant") {
        runProbe();
      }
    },
    checkAfterNudge() {
      if (stopped || deps.inTray()) return;
      activeUntil = Math.max(activeUntil, deps.now() + WATCH_ACTIVE_MS);
      runAfterNudgeCheck();
    },
    pause() {
      gen += 1;
      clearPending();
      if (!stopped) phase = "dormant";
    },
    stop() {
      stopped = true;
      gen += 1;
      clearPending();
      phase = "dormant";
    },
  };
}

/** Mounted once at the root: activates ONLY on Windows in the Tauri desktop app (zero work on Linux or macOS). */
export function WinFrameWatch() {
  const info = useAppInfo();
  const enabled = api.isTauri() && info.data?.platform === "windows";
  useEffect(() => {
    if (!enabled) return;
    let prevInTray = isInTray();
    const watcher = watchFrames({
      now: () => Date.now(),
      wait: (cb, ms) => window.setTimeout(cb, ms),
      cancelWait: (id) => clearTimeout(id),
      frame: (cb) => requestAnimationFrame(() => cb()),
      cancelFrame: (id) => cancelAnimationFrame(id),
      inTray: isInTray,
      visibilityState: () => (typeof document !== "undefined" ? document.visibilityState : "visible"),
      pageHidden,
      report: (r) => api.appRenderStall(r),
    });

    // Drive tray pause/resume from pageHidden's own state transition so listener ordering on `kiln://tray` can never
    // run `watcher.wake(true)` while `isInTray()` is still stale `true`, and so starting hidden in the tray pauses as
    // soon as `tray_hidden` resolves.
    const offHidden = subscribePageHidden(() => {
      const nowInTray = isInTray();
      if (nowInTray === prevInTray) return;
      prevInTray = nowInTray;
      if (nowInTray) watcher.pause();
      else watcher.wake(true);
    });

    let live = true;
    let offTray: (() => void) | undefined;
    let offProbe: (() => void) | undefined;
    api.onKilnEvent("kiln://tray", (e) => {
      if (e.kind === "shown" && !isInTray()) watcher.wake(true);
    }).then((off) => (live ? (offTray = off) : off())).catch(() => {});
    api.onKilnEvent("kiln://render-probe", (e) => {
      if (e.afterNudge) watcher.checkAfterNudge();
      else watcher.wake(true);
    }).then((off) => (live ? (offProbe = off) : off())).catch(() => {});

    let wasBlurred = false;
    const onBlur = () => { wasBlurred = true; };
    const onFocus = () => {
      if (wasBlurred) {
        wasBlurred = false;
        watcher.wake(false);
      }
    };
    const onVis = () => {
      if (document.visibilityState === "visible") watcher.wake(true);
    };
    window.addEventListener("blur", onBlur);
    window.addEventListener("focus", onFocus);
    document.addEventListener("visibilitychange", onVis);

    return () => {
      live = false;
      offHidden();
      offTray?.();
      offProbe?.();
      window.removeEventListener("blur", onBlur);
      window.removeEventListener("focus", onFocus);
      document.removeEventListener("visibilitychange", onVis);
      watcher.stop();
    };
  }, [enabled]);
  return null;
}
