// shell/frameWatch.ts: Windows WebView2 light frame-stall watcher and Settings translations.
import { describe, expect, test } from "bun:test";
import { readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";
import type { FrameStallReport, StallAction } from "../src/api/commands";
import {
  PROBE_EVERY_MS,
  SKIP_BACKOFF_MS,
  STALL_TIMEOUT_MS,
  WATCH_ACTIVE_MS,
  watchFrames,
  type FrameWatchDeps,
} from "../src/shell/frameWatch";

/** Deterministic fake timer + rAF harness for watchFrames. */
function harness(opts: {
  paused?: () => boolean;
  visibilityState?: () => string;
  pageHidden?: () => boolean;
  answer: (r: FrameStallReport) => StallAction | Promise<StallAction>;
}) {
  let now = 0;
  let seq = 1;
  const timers = new Map<number, { at: number; cb: () => void }>();
  const frames = new Map<number, () => void>();
  const reports: FrameStallReport[] = [];

  const deps: FrameWatchDeps = {
    now: () => now,
    wait: (cb, ms) => {
      const id = seq++;
      timers.set(id, { at: now + ms, cb });
      return id;
    },
    cancelWait: (id) => { timers.delete(id); },
    frame: (cb) => {
      const id = seq++;
      frames.set(id, cb);
      return id;
    },
    cancelFrame: (id) => { frames.delete(id); },
    paused: opts.paused ?? (() => false),
    visibilityState: opts.visibilityState ?? (() => "visible"),
    pageHidden: opts.pageHidden ?? (() => false),
    report: async (r) => {
      reports.push(r);
      return opts.answer(r);
    },
  };

  const flushMicrotasks = async () => {
    for (let i = 0; i < 6; i += 1) await Promise.resolve();
  };

  /** Runs all pending rAF callbacks right now. */
  const paintFrame = () => {
    const list = [...frames.entries()];
    frames.clear();
    for (const [, cb] of list) cb();
  };

  /** Advances virtual clock by `ms`, firing due timers in chronological order. */
  const advance = async (ms: number, autoPaint = false) => {
    const target = now + ms;
    while (true) {
      let earliest: [number, { at: number; cb: () => void }] | null = null;
      for (const entry of timers.entries()) {
        if (entry[1].at <= target && (!earliest || entry[1].at < earliest[1].at)) earliest = entry;
      }
      if (!earliest) break;
      now = earliest[1].at;
      timers.delete(earliest[0]);
      earliest[1].cb();
      await flushMicrotasks();
      if (autoPaint && frames.size > 0) {
        paintFrame();
        await flushMicrotasks();
      }
    }
    now = target;
    await flushMicrotasks();
  };

  const blockFor = async (ms: number) => {
    now += ms;
    for (const timer of timers.values()) timer.at = Math.max(timer.at, now);
    await advance(0);
  };
  return { deps, reports, timers, frames, paintFrame, advance, blockFor, flushMicrotasks, now: () => now };
}

describe("watchFrames", () => {
  test("healthy frames probe every 3 s for 60 s, send zero stall reports, then go dormant", async () => {
    const h = harness({ answer: () => "stop" });
    watchFrames(h.deps);
    // Initial probe gets a frame immediately
    expect(h.frames.size).toBe(1);
    h.paintFrame();
    await h.advance(WATCH_ACTIVE_MS + 10_000, true);
    expect(h.reports).toHaveLength(0);
    // After the 60 s window expires, no timers or rAFs remain scheduled
    expect(h.timers.size).toBe(0);
    expect(h.frames.size).toBe(0);
  });

  test("zero frames from start reports after 5 s via timer (no rAF needed) and handles check -> stop", async () => {
    const replies: StallAction[] = ["check", "stop"];
    const h = harness({ answer: () => replies.shift() ?? "stop" });
    watchFrames(h.deps);
    // Never paint any frame
    await h.advance(STALL_TIMEOUT_MS - 1);
    expect(h.reports).toHaveLength(0);
    await h.advance(1);
    expect(h.reports).toHaveLength(1);
    expect(h.reports[0]).toEqual({
      stage: "stalled",
      visibilityState: "visible",
      pageHidden: false,
      anyFrame: false,
      framesSeen: 0,
    });
    // Slow startup gets a longer grace when there has never been a frame.
    await h.advance(3 * STALL_TIMEOUT_MS - 1);
    expect(h.reports).toHaveLength(1);
    await h.advance(1);
    expect(h.reports).toHaveLength(2);
    expect(h.reports[1]).toEqual({
      stage: "afterNudge",
      visibilityState: "visible",
      pageHidden: false,
      anyFrame: false,
      framesSeen: 0,
      resumed: false,
    });
    // Permanently stopped: no more timers or probes
    await h.advance(60_000);
    expect(h.reports).toHaveLength(2);
    expect(h.timers.size).toBe(0);
    expect(h.frames.size).toBe(0);
  });

  test("frames start fine then stop 3-6 s later: reports anyFrame=true and recovers if nudge brings frames back", async () => {
    const replies: StallAction[] = ["check", "watch", "stop"];
    const h = harness({ answer: () => replies.shift() ?? "stop" });
    watchFrames(h.deps);
    // Initial probe at t=0 gets frame 1
    h.paintFrame();
    // Second probe at t=3 s gets frame 2
    await h.advance(PROBE_EVERY_MS);
    expect(h.frames.size).toBe(1);
    h.paintFrame();
    // Window blacks out at t=4 s: probe at t=6 s never gets a frame -> stall reported at t=11 s with anyFrame=true
    await h.advance(PROBE_EVERY_MS + STALL_TIMEOUT_MS);
    expect(h.reports).toHaveLength(1);
    expect(h.reports[0]).toEqual({
      stage: "stalled",
      visibilityState: "visible",
      pageHidden: false,
      anyFrame: true,
      framesSeen: 2,
    });
    // Controller nudge works: a frame arrives 100 ms later -> reports afterNudge(resumed: true) -> backend says "watch"
    await h.advance(100);
    h.paintFrame();
    await h.flushMicrotasks();
    expect(h.reports).toHaveLength(2);
    expect(h.reports[1]).toMatchObject({ stage: "afterNudge", resumed: true, anyFrame: true, framesSeen: 3 });
    // If frames stop AGAIN later, it catches the second blackout and backend says "stop"
    await h.advance(PROBE_EVERY_MS + STALL_TIMEOUT_MS);
    expect(h.reports).toHaveLength(3);
    expect(h.reports[2]).toMatchObject({ stage: "stalled", anyFrame: true, framesSeen: 3 });
    expect(h.timers.size).toBe(0);
  });

  test("does not skip when document.visibilityState is hidden (lets Windows backend check true visibility)", async () => {
    const h = harness({
      visibilityState: () => "hidden",
      pageHidden: () => true,
      answer: () => "skip",
    });
    const ctl = watchFrames(h.deps);
    await h.advance(STALL_TIMEOUT_MS);
    expect(h.reports).toHaveLength(1);
    expect(h.reports[0]).toMatchObject({ stage: "stalled", visibilityState: "hidden", pageHidden: true });
    // Backend said "skip" (e.g. genuinely minimized): backs off to SKIP_BACKOFF_MS
    await h.advance(SKIP_BACKOFF_MS - 1);
    expect(h.frames.size).toBe(0);
    // Restoring window calls wake(true): probes immediately without waiting for backoff
    ctl.wake(true);
    expect(h.frames.size).toBe(1);
    ctl.stop();
  });

  test("tray pause cancels probes and tray show restarts a fresh 60 s watch", async () => {
    let tray = false;
    const h = harness({ paused: () => tray, answer: () => "stop" });
    const ctl = watchFrames(h.deps);
    h.paintFrame();
    // Let the first 60 s window go completely dormant
    await h.advance(WATCH_ACTIVE_MS + 5_000, true);
    expect(h.timers.size).toBe(0);
    // Hide into tray, then show again: restarts a fresh 60 s active window
    tray = true;
    ctl.pause();
    tray = false;
    ctl.wake(true);
    expect(h.frames.size).toBe(1);
    // If window is black after restore, it catches it in 5 s
    await h.advance(STALL_TIMEOUT_MS);
    expect(h.reports).toHaveLength(1);
    expect(h.reports[0].stage).toBe("stalled");
  });

  test("a long task, timer throttling or sleep invalidates a measurement, including after a nudge", async () => {
    for (const checking of [false, true]) {
      const h = harness({ answer: () => "check" });
      const ctl = watchFrames(h.deps);
      h.paintFrame();
      await h.advance(PROBE_EVERY_MS + (checking ? STALL_TIMEOUT_MS : 0));
      await h.advance(2_000);
      await h.blockFor(8_000);
      await h.advance(PROBE_EVERY_MS, true);
      expect(h.reports.length).toBe(checking ? 1 : 0);
      ctl.stop();
    }
  });

  test("blur, a full-screen game or a visibility transition retires an almost expired check", async () => {
    let paused = false;
    const h = harness({ paused: () => paused, answer: () => "check" });
    const ctl = watchFrames(h.deps);
    h.paintFrame();
    await h.advance(PROBE_EVERY_MS + STALL_TIMEOUT_MS * 2 - 1);
    paused = true;
    ctl.pause();
    ctl.wake(true);
    await h.advance(4 * 3600_000);
    expect(h.timers.size).toBe(0);
    expect(h.frames.size).toBe(0);
    paused = false;
    ctl.wake(true);
    await h.advance(STALL_TIMEOUT_MS - 1);
    h.paintFrame();
    expect(h.reports.map((r) => r.stage)).toEqual(["stalled"]);
    ctl.stop();
  });

  test("focus changes restart the clock but a visibility toggle from the nudge preserves its reply", async () => {
    const h = harness({ answer: () => { ctl.fresh(); return "check"; } });
    const ctl = watchFrames(h.deps);
    h.paintFrame();
    await h.advance(PROBE_EVERY_MS + STALL_TIMEOUT_MS - 1);
    ctl.fresh();
    await h.advance(1);
    expect(h.reports).toHaveLength(0);
    await h.advance(STALL_TIMEOUT_MS - 1);
    h.paintFrame();
    await h.flushMicrotasks();
    expect(h.reports.map(r => r.stage)).toEqual(["stalled", "afterNudge"]);
    expect(h.reports[1].resumed).toBe(true);
    ctl.stop();
  });

  test("late visibility events from the nudge can confirm recovery but never confirm failure", async () => {
    for (const recovered of [true, false]) {
      const h = harness({ answer: () => "check" });
      const ctl = watchFrames(h.deps);
      h.paintFrame();
      await h.advance(PROBE_EVERY_MS + 2 * STALL_TIMEOUT_MS - 1);
      ctl.fresh();
      ctl.fresh();
      await h.advance(1);
      expect(h.reports).toHaveLength(1);
      if (recovered) {
        h.paintFrame();
        await h.flushMicrotasks();
        expect(h.reports[1]).toMatchObject({ stage: "afterNudge", resumed: true });
      } else {
        await h.advance(STALL_TIMEOUT_MS - 1);
        expect(h.reports[1].stage).toBe("stalled");
        await h.advance(STALL_TIMEOUT_MS);
        expect(h.reports[2]).toMatchObject({ stage: "afterNudge", resumed: false });
      }
      ctl.stop();
    }
  });

  test("wake(true) during an active probe does not reset the 5 s stall timer", async () => {
    const h = harness({ answer: () => "stop" });
    const ctl = watchFrames(h.deps);
    // 4 s into a stalled first probe, a GPU exit calls wake(true)
    await h.advance(STALL_TIMEOUT_MS - 1_000);
    expect(h.reports).toHaveLength(0);
    ctl.wake(true);
    // Must still fire after the remaining 1 s (total 5 s), not reset to another full 5 s
    await h.advance(1_000);
    expect(h.reports).toHaveLength(1);
    expect(h.reports[0]).toMatchObject({ stage: "stalled", anyFrame: false });
  });
});

describe("Windows Drawing the launcher translations", () => {
  test("every shipped locale defines drawing group title, Windows hint, and noGpu labels", () => {
    const dir = join(import.meta.dirname, "..", "src", "i18n");
    const files = readdirSync(dir).filter((f) => f.endsWith(".json")).sort();
    expect(files.length).toBeGreaterThanOrEqual(11);
    for (const file of files) {
      const json = JSON.parse(readFileSync(join(dir, file), "utf8"));
      expect(typeof json.settings?.groups?.drawing, `${file} settings.groups.drawing`).toBe("string");
      expect(typeof json.settings?.groups?.drawingHintWindows, `${file} settings.groups.drawingHintWindows`).toBe("string");
      expect(json.settings.groups.drawingHintWindows, `${file} mentions WebView2`).toContain("WebView2");
      expect(json.settings.render.windowsAutomatic).toContain("WebView2");
      expect(json.settings.render.windowsAutomatic).toContain("GPU");
      expect(json.settings.render.noGpuWebviewEnv).toContain("WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS");
      expect(json.settings.render.noGpuWebviewEnv).toContain("--disable-gpu");
      expect(typeof json.settings?.appearance?.noGpu, `${file} settings.appearance.noGpu`).toBe("string");
      expect(typeof json.settings?.rows?.noGpu, `${file} settings.rows.noGpu`).toBe("string");
    }
  });
});
