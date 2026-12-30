// Windows WebView2 frame-stall watcher (src-tauri/src/winframes.rs).
// On Windows, GPU drawing can stop 3-6 s after startup (or never produce a first frame) while JavaScript, timers, and
// Tauri IPC keep running. This runs a light timer watch ONLY on Windows: asks for one animation frame every few seconds
// during the first minute after startup and after the window is shown again, then goes dormant until shown again or
// woken by `kiln://render-probe` (after `GpuProcessExited`). Reports strictly on a timer (never from inside rAF),
// never skips solely because `document.visibilityState === "hidden"` (the backend checks real Win32 visibility,
// minimized, cloaked, occluded, and tray state), and stops permanently when the backend says "stop".
// Linux and macOS never start this watcher.
import * as api from "../api/commands";
import type { FrameStallReport, StallAction } from "../api/commands";
import { isGameActive } from "./gameActive";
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
  paused: () => boolean;
  visibilityState: () => string;
  pageHidden: () => boolean;
  report: (r: FrameStallReport) => Promise<StallAction>;
}

export interface FrameWatchHandle {
  /** Extends the active window by WATCH_ACTIVE_MS; `immediate` starts a probe right away if idle/dormant/backed off. */
  wake: (immediate?: boolean) => void;
  /** A focus or visibility transition invalidates the interval, not a nudge reply in flight. */
  fresh: () => void;
  /** Discards this measurement on any interruption, including blur or a visibility transition. */
  pause: () => void;
  /** Stops all timers and frames permanently. */
  stop: () => void;
}

type Phase = "dormant" | "waiting_probe" | "probing" | "checking_nudge" | "reporting";

/** Pure timer-driven frame watcher. Starts probing immediately unless paused. */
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
    if (stopped || deps.paused()) {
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
          runProbe(true);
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

  // A single overdue timeout can run before a pending rAF after a long task or sleep. Only count
  // consecutive, timely timer ticks. Healthy probes cancel the very first tick when their frame arrives.
  const runProbe = (checking = false, recoveryOnly = false) => {
    clearPending();
    if (stopped || deps.paused()) {
      phase = "dormant";
      return;
    }
    phase = checking || recoveryOnly ? "checking_nudge" : "probing";
    const myGen = ++gen;
    const hidden = deps.pageHidden();
    raf = deps.frame(() => {
      raf = 0;
      if (stopped || myGen !== gen) return;
      clearPending();
      anyFrame = true;
      framesSeen += 1;
      if (checking || recoveryOnly) sendReport("afterNudge", true, myGen);
      else scheduleProbe(PROBE_EVERY_MS);
    });
    const tickMs = 1_000;
    let last = deps.now();
    let elapsed = 0;
    // Give a cold WebView which has yet to draw anything longer before replacing the launcher.
    const timeout = checking && !anyFrame ? 3 * STALL_TIMEOUT_MS : STALL_TIMEOUT_MS;
    const tick = () => {
      timer = 0;
      if (stopped || myGen !== gen) return;
      const now = deps.now();
      const gap = now - last;
      last = now;
      if (deps.paused() || deps.pageHidden() !== hidden || gap < 0 || gap > tickMs + 500) {
        clearPending();
        scheduleProbe(PROBE_EVERY_MS);
        return;
      }
      elapsed += gap;
      if (elapsed < timeout) {
        timer = deps.wait(tick, tickMs);
        return;
      }
      clearPending();
      if (checking) sendReport("afterNudge", false, myGen);
      else sendReport("stalled", undefined, myGen);
    };
    timer = deps.wait(tick, tickMs);
  };

  // Start the first probe immediately (catches both 0-frame starts within ~5 s and 3-6 s blackouts on later probes).
  if (!deps.paused()) {
    runProbe();
  }

  return {
    wake(immediate = false) {
      if (stopped || deps.paused()) return;
      activeUntil = Math.max(activeUntil, deps.now() + WATCH_ACTIVE_MS);
      // Never restart an already-running probe/check/report: resetting a 5 s stall timer on repeated GPU exits
      // could delay or suppress stall detection.
      if (phase === "probing" || phase === "checking_nudge" || phase === "reporting") return;
      if (immediate || phase === "dormant") {
        runProbe();
      }
    },
    fresh() {
      if (stopped || phase === "reporting") return;
      // WebView2 can deliver the nudge's visibility events after the IPC reply. Still
      // acknowledge a frame, but never use an interrupted check to authorize a restart.
      const recoveryOnly = phase === "checking_nudge";
      this.pause();
      activeUntil = deps.now() + WATCH_ACTIVE_MS;
      runProbe(false, recoveryOnly);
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

/** Called only on Windows, after the startup gates and page facts. Both shells stop the watch
 *  for the entire game, starting with Play and ending after the post-game settle period. */
export function startWinFrameWatch(refresh: () => void): () => void {
  const watcher = watchFrames({
    now: () => Date.now(),
    wait: (cb, ms) => window.setTimeout(cb, ms),
    cancelWait: (id) => clearTimeout(id),
    frame: (cb) => requestAnimationFrame(() => cb()),
    cancelFrame: (id) => cancelAnimationFrame(id),
    paused: () => isInTray() || isGameActive(),
    visibilityState: () => document.visibilityState,
    pageHidden,
    report: async (r) => {
      const action = await api.appRenderStall(r);
      // The native question can change the next-start switch. app_info is cached indefinitely.
      if (action === "stop") refresh();
      return action;
    },
  });

  // Never carry a timeout across a minimize, desktop switch, tray hide or task switch. A hidden
  // document can still provide diagnostics if the native window really is in the foreground.
  // A controller visibility toggle may itself cause blur without a matching focus. Win32 checks
  // the actual foreground HWND before acting, so that blur must never permanently disarm us.
  const fresh = () => isInTray() ? watcher.pause() : watcher.fresh();
  const offHidden = subscribePageHidden(fresh);
  window.addEventListener("blur", fresh);
  window.addEventListener("focus", fresh);
  let live = true;
  let offProbe: (() => void) | undefined;
  api.onKilnEvent("kiln://render-probe", () => watcher.wake(true))
    .then((off) => (live ? (offProbe = off) : off())).catch(() => {});

  return () => {
    live = false;
    offHidden();
    offProbe?.();
    window.removeEventListener("blur", fresh);
    window.removeEventListener("focus", fresh);
    watcher.stop();
  };
}
