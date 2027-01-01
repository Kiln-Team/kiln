// Shared live install progress display & formatter used by InstallWindow, TaskProgress/TaskTray, and Browse cards.
// Reads from the one `useInstallProgress` store (`kiln://mod-browse-bytes`) + `useTasks` (`kiln://task`).
import { useEffect, useRef, useState } from "react";
import type { Task, TaskId } from "../../api/commands";
import { fmtBytes } from "../../ui/format";
import type { TaskDetail } from "../../ui/taskDetail";
import { useTasks } from "../../ui/TaskProgress";
import { DISPLAY_CADENCE_MS, formatSpeed, snapshotTransfer, useInstallProgress, type ProgressSnapshot } from "./installProgress";
import { useSiteT } from "./words";

type SiteT = ReturnType<typeof useSiteT>;

export const INSTALL_TASK_KINDS = new Set([
  "mod_install",
  "mod_install_fetch",
  "mod_install_link",
  "mod_browse_install",
  "mod_updates_update",
]);

export interface DescribedProgress {
  /** Normalized stage key for quiet step-only screen-reader announcements. */
  stageKey: string;
  /** Plain-word current step ("Downloading", "Checking the download", "Unpacking", "Putting it into Ember run"...). */
  stepText: string;
  /** Optional multi-mod label ("2 of 3" or "2 of 3 · Core Lib"). */
  itemText: string | null;
  /** While downloading: "62 MB of 157 MB". */
  amountText: string | null;
  /** While downloading a resumed file: "Continues at 40 MB". */
  resumedText: string | null;
  /** Speed + ETA ("8.4 MB/s · about 12 s left"), or 10 s silence note, or null before numbers exist. */
  rateText: string | null;
  /** True when download has received no data for >= 10 s. */
  stalled: boolean;
  /** Determinate percentage (0..100), or null when indeterminate (never stuck at 100% while still working). */
  percent: number | null;
  /** Compact single-line summary for TaskProgress, TaskTray, and Browse card hover/focus. */
  summary: string;
}

export function formatEta(seconds: number, st: SiteT): string {
  const s = Math.max(1, Math.round(seconds));
  if (s < 60) return st("install.progress.etaSec", { n: s });
  const totalMin = Math.round(s / 60);
  if (totalMin < 60) return st("install.progress.etaMin", { n: totalMin });
  const h = Math.floor(totalMin / 60);
  const m = totalMin % 60;
  return st("install.progress.etaHour", { h, m });
}

/** Pure view-model builder shared by InstallWindow, TaskProgress, and Browse cards. */
export function describeInstallProgress(
  snap: ProgressSnapshot | null,
  task: Pick<Task, "kind" | "stage"> | undefined,
  st: SiteT,
  placeName?: string | null,
): DescribedProgress {
  const rawStage = snap?.stage ?? task?.stage ?? (task?.kind === "mod_install_link" ? "link" : task?.kind === "server_mods_add" ? "switch" : null);
  const stage = rawStage ?? (snap && snap.total > 0 && snap.done < snap.total ? "download" : "working");

  let stepText: string;
  switch (stage) {
    case "waiting":
      stepText = st("install.progress.waiting");
      break;
    case "download":
      stepText = st("install.progress.downloading");
      break;
    case "check":
      stepText = st("install.progress.checking");
      break;
    case "import":
      stepText = st("install.progress.unpacking");
      break;
    case "switch":
      stepText = placeName ? st("install.progress.placing", { place: placeName }) : st("install.progress.placingAny");
      break;
    case "link":
      stepText = st("install.progress.linking");
      break;
    default:
      stepText = placeName ? st("install.multi.working", { place: placeName }) : st("install.working");
      break;
  }

  const itemText = snap?.item && snap?.items && snap.items > 1
    ? (snap.itemName ? `${st("install.progress.itemOf", { item: snap.item, items: snap.items })} · ${snap.itemName}` : st("install.progress.itemOf", { item: snap.item, items: snap.items }))
    : null;

  const isDownload = stage === "download";
  const amountText = isDownload && snap && snap.total > 0
    ? st("install.progress.of", { done: fmtBytes(Math.min(snap.done, snap.total)), total: fmtBytes(snap.total) })
    : null;

  const resumedText = isDownload && snap && snap.resumed > 0
    ? st("install.progress.resumed", { at: fmtBytes(snap.resumed) })
    : null;

  let rateText: string | null = null;
  let stalled = false;
  if (isDownload && snap) {
    if (snap.stalledSeconds !== null) {
      stalled = true;
      // (an update may come from GitHub or Nexus Mods)
      rateText = st(task?.kind === "mod_updates_update" ? "install.progress.stalledAny" : "install.progress.stalled", { seconds: snap.stalledSeconds });
    } else if (snap.speedBps !== null) {
      const speed = formatSpeed(snap.speedBps);
      rateText = snap.etaSeconds !== null ? `${speed} · ${formatEta(snap.etaSeconds, st)}` : speed;
    }
  }

  // Never show a bar stuck at 100% while work continues without a word. Checking and unpacking have no share of their
  // own (the task still holds the download's last one), so their bar only moves.
  let percent: number | null = null;
  if (isDownload && snap && snap.total > 0) {
    if (snap.done < snap.total) {
      percent = Math.min(99, Math.max(0, Math.round((snap.done / snap.total) * 100)));
    } else {
      // Download bytes reached 100%; until the engine announces check/import/switch, keep the bar moving rather than frozen at 100%.
      percent = null;
    }
  }

  const parts = [stepText];
  if (itemText) parts.push(itemText);
  if (amountText) parts.push(amountText);
  if (rateText) parts.push(rateText);
  else if (resumedText) parts.push(resumedText);

  return {
    stageKey: stalled ? `${stage}:stalled` : `${stage}:${snap?.item ?? 0}`,
    stepText,
    itemText,
    amountText,
    resumedText,
    rateText,
    stalled,
    percent,
    summary: parts.join(" · "),
  };
}

/** Subscribes to live install progress for one task, ticking calmly (2/s) while active so stall timers advance. */
export function useDescribedInstallProgress(
  taskId: TaskId | null | undefined,
  placeName?: string | null,
  taskOverride?: Task,
): DescribedProgress | null {
  const st = useSiteT();
  const track = useInstallProgress((s) => (taskId ? s.byTask[taskId] : undefined));
  const storeTask = useTasks((s) => (taskId ? s.tasks[taskId] : undefined));
  const task = taskOverride ?? storeTask;
  const active = !!taskId && (!task || (task.state !== "done" && task.state !== "failed" && task.state !== "canceled"));
  const [now, setNow] = useState(() => Date.now());

  useEffect(() => {
    if (!active) return;
    setNow(Date.now());
    const id = setInterval(() => setNow(Date.now()), DISPLAY_CADENCE_MS);
    return () => clearInterval(id);
  }, [active]);

  if (!taskId && !task) return null;
  const snap = snapshotTransfer(track, now);
  return describeInstallProgress(snap, task, st, placeName);
}

/** Hook registered in `ui/taskDetail.ts` for TaskProgress and TaskTray (direct builds only). */
export function useInstallTaskDetail(task: Task | undefined): TaskDetail | null {
  const isInstall = !!task && INSTALL_TASK_KINDS.has(task.kind) && task.state !== "done" && task.state !== "failed" && task.state !== "canceled";
  const info = useDescribedInstallProgress(isInstall ? task.id : null, null, isInstall ? task : undefined);
  if (!isInstall || !info) return null;
  return { message: info.summary, percent: info.percent };
}

/** Live progress block rendered inside InstallWindow in place of the old spinner line (desktop & Deck). */
export function InstallActivity({ taskId, placeName }: { taskId: TaskId | null; placeName?: string | null }) {
  const st = useSiteT();
  // (between two tasks, as before the first, the window works on without one)
  const info = useDescribedInstallProgress(taskId, placeName) ?? describeInstallProgress(null, undefined, st, placeName);
  const block = useRef<HTMLDivElement>(null);
  const [announced, setAnnounced] = useState("");
  const lastStage = useRef("");
  const { stageKey } = info;
  const announceText = info.stalled && info.rateText ? info.rateText : info.itemText ? `${info.stepText}, ${info.itemText}` : info.stepText;

  // It comes last in a window that scrolls: seen at once, also below several places.
  useEffect(() => { block.current?.scrollIntoView({ block: "nearest" }); }, []);

  // Quiet aria-live: announce step changes (and first entering a stall) ONLY, never byte/speed/ETA/second ticks.
  useEffect(() => {
    if (stageKey && stageKey !== lastStage.current && announceText) {
      lastStage.current = stageKey;
      setAnnounced(announceText);
    }
  }, [stageKey, announceText]);

  const barValue = info.percent === null
    ? {}
    : {
        "aria-valuemin": 0,
        "aria-valuemax": 100,
        "aria-valuenow": info.percent,
        "aria-valuetext": info.amountText ? `${info.stepText}, ${info.amountText}` : `${info.stepText}, ${info.percent}%`,
      };

  return (
    <div ref={block} className="k-mi-act" data-testid="mi-activity" data-stage={info.stageKey.split(":")[0]}>
      <div className="k-mi-act-head">
        <span className="k-mi-act-step" data-testid="mi-act-step">{info.stepText}</span>
        {info.itemText && <span className="k-hint" data-testid="mi-act-item">{info.itemText}</span>}
      </div>
      <div
        className={"k-mi-bar" + (info.percent === null ? " indeterminate" : "")}
        role="progressbar"
        aria-label={info.stepText}
        data-testid="mi-act-bar"
        {...barValue}
      >
        <div className="k-mi-bar-fill" style={info.percent === null ? undefined : { width: `${Math.max(2, info.percent)}%` }} />
      </div>
      <div className="k-hint k-mi-act-meta" data-testid="mi-act-meta">
        {info.amountText && <span className="k-mi-act-amount" data-testid="mi-act-amount">{info.amountText}</span>}
        {info.rateText && <span className={info.stalled ? "k-mi-act-stall" : undefined} data-testid={info.stalled ? "mi-act-stall" : "mi-act-rate"}>{info.rateText}</span>}
        {info.resumedText && <span data-testid="mi-act-resumed">{info.resumedText}</span>}
      </div>
      <span className="k-sr" aria-live="polite" aria-atomic="true" data-testid="mi-act-live">{announced}</span>
    </div>
  );
}
