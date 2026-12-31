// Pure progress calculation (speed over a rolling window, calm cadence, time left, resume offset, 10 s stall
// detection) and shared Zustand store subscribed to `kiln://mod-browse-bytes` for every install/update task kind.
import { useEffect } from "react";
import { create } from "zustand";
import { onKilnEvent, type TaskId } from "../../api/commands";
import { fmtBytes } from "../../ui/format";
import { BYTES_EVENT, type Bytes } from "./browse/api";

/** Rolling window over which download speed is averaged (ms). */
export const SPEED_WINDOW_MS = 4_000;
/** Minimum time span with incoming wire bytes before reporting speed or ETA (ms). */
export const MIN_SPEED_SPAN_MS = 400;
/** Calm display update cadence: at most twice a second (ms). */
export const DISPLAY_CADENCE_MS = 500;
/** Silence duration while downloading before reporting a stall instead of speed (ms). */
export const STALL_THRESHOLD_MS = 10_000;
/** Silence gap long enough to discard stale pre-pause samples when bytes resume (ms). */
export const PAUSE_RESET_MS = 2_500;

export type InstallStage = "waiting" | "download" | "check" | "import" | "switch" | "link";

export interface Sample {
  at: number;
  /** Cumulative wire bytes received during this transfer (excludes resumed bytes already on disk). */
  wire: number;
}

export interface TransferTrack {
  task: TaskId;
  stage: string | null;
  done: number;
  total: number;
  resumed: number;
  item: number | null;
  items: number | null;
  itemName: string | null;
  /** Baseline `done` when the current transfer began (typically equal to `resumed`). */
  baseDone: number;
  /** Highest `done` seen for the current file transfer. */
  lastDone: number;
  /** Timestamp when the current download stage/transfer began or last received new bytes. */
  lastDataAt: number;
  /** Rolling samples of wire bytes received. */
  samples: Sample[];
  /** Last timestamp the displayed speed/ETA were refreshed (enforces calm <= 2/s cadence). */
  shownAt: number;
  shownSpeedBps: number | null;
  shownEtaSeconds: number | null;
}

export interface ProgressSnapshot {
  stage: string | null;
  done: number;
  total: number;
  resumed: number;
  item: number | null;
  items: number | null;
  itemName: string | null;
  /** Smoothed download speed in bytes/sec, or null before enough data or during a stall. */
  speedBps: number | null;
  /** Estimated remaining seconds, or null if unknown / stalled / done. */
  etaSeconds: number | null;
  /** Whole seconds with no arriving data while downloading once >= 10 s, else null. */
  stalledSeconds: number | null;
}

const emptyTrack = (task: TaskId, now: number): TransferTrack => ({
  task,
  stage: null,
  done: 0,
  total: 0,
  resumed: 0,
  item: null,
  items: null,
  itemName: null,
  baseDone: 0,
  lastDone: 0,
  lastDataAt: now,
  samples: [],
  shownAt: 0,
  shownSpeedBps: null,
  shownEtaSeconds: null,
});

/** Pure reducer: folds a `kiln://mod-browse-bytes` event at timestamp `now` into a task's transfer track. */
export function applyBytesEvent(prev: TransferTrack | undefined, ev: Bytes, now: number): TransferTrack {
  const cur = prev ?? emptyTrack(ev.task, now);
  const stage = ev.stage ?? cur.stage;
  const item = ev.item ?? cur.item;
  const items = ev.items ?? cur.items;
  const itemName = ev.itemName ?? cur.itemName;
  const total = ev.total > 0 ? ev.total : cur.total;
  const done = ev.done;
  // (left out when this file starts at 0: also when the engine threw away what an earlier try left)
  const resumed = ev.resumed ?? 0;

  const stageChanged = stage !== cur.stage;
  const itemChanged = item !== cur.item && item !== null;
  const restarted = done < cur.lastDone || (ev.total > 0 && cur.total > 0 && ev.total !== cur.total);
  const enteredDownload = stage === "download" && cur.stage !== "download";

  let baseDone = cur.baseDone;
  let lastDone = cur.lastDone;
  let lastDataAt = cur.lastDataAt;
  let samples = cur.samples;
  let shownAt = cur.shownAt;
  let shownSpeedBps = cur.shownSpeedBps;
  let shownEtaSeconds = cur.shownEtaSeconds;

  if (!prev || itemChanged || restarted || enteredDownload) {
    baseDone = Math.max(resumed, done);
    lastDone = done;
    lastDataAt = now;
    samples = stage === "download" || (stage === null && total > 0) ? [{ at: now, wire: 0 }] : [];
    shownAt = 0;
    shownSpeedBps = null;
    shownEtaSeconds = null;
  } else if (stageChanged && stage !== "download") {
    // Left download (e.g. entered check, import, or switch): clear download rate state cleanly.
    samples = [];
    shownSpeedBps = null;
    shownEtaSeconds = null;
    lastDone = done;
  } else if (done > cur.lastDone) {
    // New bytes arrived. If we are recovering from a noticeable pause, reset the sample window so pre-pause silence
    // doesn't drag down or spike the recovered speed.
    const gap = now - cur.lastDataAt;
    if (gap >= PAUSE_RESET_MS) {
      baseDone = done;
      samples = [{ at: now, wire: 0 }];
      shownAt = 0;
      shownSpeedBps = null;
      shownEtaSeconds = null;
    } else {
      const wire = Math.max(0, done - baseDone);
      const cutoff = now - SPEED_WINDOW_MS;
      const pruned = samples.filter((s) => s.at >= cutoff);
      // Keep one anchor just before the cutoff when available so the window stays smooth.
      if (pruned.length === 0 && samples.length > 0) {
        pruned.push(samples[samples.length - 1]);
      }
      samples = [...pruned, { at: now, wire }];
    }
    lastDone = done;
    lastDataAt = now;
  }

  // Recompute calm displayed speed/ETA when downloading.
  const isDownloading = stage === "download" || (stage === null && total > 0 && done < total);
  if (isDownloading && samples.length >= 2) {
    const oldest = samples[0];
    const newest = samples[samples.length - 1];
    const spanMs = newest.at - oldest.at;
    const deltaWire = newest.wire - oldest.wire;
    if (spanMs >= MIN_SPEED_SPAN_MS && deltaWire > 0) {
      const bps = (deltaWire * 1000) / spanMs;
      const remaining = Math.max(0, total - done);
      const eta = total > 0 && remaining > 0 ? Math.ceil(remaining / bps) : null;
      const shouldRefresh = shownSpeedBps === null || now - shownAt >= DISPLAY_CADENCE_MS;
      if (shouldRefresh) {
        shownAt = now;
        shownSpeedBps = bps;
        shownEtaSeconds = eta;
      }
    }
  } else if (total > 0 && done >= total) {
    shownSpeedBps = null;
    shownEtaSeconds = null;
  }

  return {
    task: ev.task,
    stage,
    done,
    total,
    resumed,
    item,
    items,
    itemName,
    baseDone,
    lastDone,
    lastDataAt,
    samples,
    shownAt,
    shownSpeedBps,
    shownEtaSeconds,
  };
}

/** Pure snapshot at time `now` (called on renders / calm timer ticks to detect 10 s silence without new events). */
export function snapshotTransfer(track: TransferTrack | undefined, now: number): ProgressSnapshot | null {
  if (!track) return null;
  const isDownloading = track.stage === "download" || (track.stage === null && track.total > 0 && track.done < track.total);
  const incomplete = track.total === 0 || track.done < track.total;
  const silentMs = now - track.lastDataAt;
  if (isDownloading && incomplete && silentMs >= STALL_THRESHOLD_MS) {
    return {
      stage: track.stage ?? "download",
      done: track.done,
      total: track.total,
      resumed: track.resumed,
      item: track.item,
      items: track.items,
      itemName: track.itemName,
      speedBps: null,
      etaSeconds: null,
      stalledSeconds: Math.floor(silentMs / 1000),
    };
  }
  return {
    stage: track.stage,
    done: track.done,
    total: track.total,
    resumed: track.resumed,
    item: track.item,
    items: track.items,
    itemName: track.itemName,
    speedBps: isDownloading && incomplete ? track.shownSpeedBps : null,
    etaSeconds: isDownloading && incomplete ? track.shownEtaSeconds : null,
    stalledSeconds: null,
  };
}

/** Formats bytes/sec calmly, e.g. "8.4 MB/s" or "520 KB/s". */
export function formatSpeed(bps: number): string {
  return `${fmtBytes(Math.max(1, Math.round(bps)))}/s`;
}

const KEEP_TRACKS = 40;

interface InstallProgressStore {
  byTask: Record<TaskId, TransferTrack>;
  order: TaskId[];
  onBytes: (ev: Bytes, now?: number) => void;
  clear: (task: TaskId) => void;
  reset: () => void;
}

export const useInstallProgress = create<InstallProgressStore>((set) => ({
  byTask: {},
  order: [],
  onBytes: (ev, now = Date.now()) => {
    if (!ev.task) return;
    set((s) => {
      const next = applyBytesEvent(s.byTask[ev.task], ev, now);
      const order = s.order.includes(ev.task) ? s.order : [...s.order, ev.task];
      const byTask = { ...s.byTask, [ev.task]: next };
      while (order.length > KEEP_TRACKS) {
        const drop = order.shift()!;
        delete byTask[drop];
      }
      return { byTask, order };
    });
  },
  clear: (task) => set((s) => {
    if (!(task in s.byTask)) return s;
    const byTask = { ...s.byTask };
    delete byTask[task];
    return { byTask, order: s.order.filter((id) => id !== task) };
  }),
  reset: () => set({ byTask: {}, order: [] }),
}));

/** Mounted once in Host.tsx (direct builds): feeds `kiln://mod-browse-bytes` into the shared progress store. */
export function useInstallProgressFeed(): void {
  useEffect(() => {
    let live = true;
    let off: (() => void) | undefined;
    onKilnEvent(BYTES_EVENT, (ev) => {
      useInstallProgress.getState().onBytes(ev);
    }).then((f) => { if (live) off = f; else f(); }).catch(() => {});
    return () => { live = false; off?.(); };
  }, []);
}
