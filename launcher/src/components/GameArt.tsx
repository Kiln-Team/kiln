// Game art: the save editor's art, the items and looks of Kiln mods, the admin map's relief and the 3D character's art,
// all made from the user's own game (app_assets_import(kind, null), kiln_manage::gameart) without any button.
// <GameArtAuto/> (the shell) checks the status every 60 s while focused and on window focus (when stale past 30 s), and
// runs the work in the background when: the art is missing, the installed game's build changed, or the mods' content
// changed (active profile, library, kiln/mods, block reports, kiln/state/content-definitions.json without its "written"
// stamp, and every file the overlay read; by content, so unchanged rewrites do no work). While a background cook,
// install, update, or profile activation is writing files, the mods' overlay waits until it ends and files stay quiet
// for ART_SETTLE_MS (coalescing rapid changes into one run; the save editor says "Preparing game art…" meanwhile); the
// game's own art needs none of those files and does not wait. A mod-only refresh that finishes within
// ~3 s stays hidden from the header's task tray; longer ones, the game's own art, and errors show in the tray (with
// cancel). Nothing starts while a client game starts or runs (shell/gameActive.ts), and a character extraction running
// then is canceled (it keeps the old art; it starts again after the game). Errors: a toast (once per state),
// <data>/logs/launcher.log and, for the character art, `useArtFailed` (the 3D view's stand-in says it and offers to try
// again). Docs: docs/kiln/launcher/gameart.md.
import { useQuery, useQueryClient } from "@tanstack/react-query";
import { useEffect, useRef, useSyncExternalStore } from "react";
import * as api from "../api/commands";
import type { AssetsStatus, KilnError, Task, TaskId } from "../api/commands";
import { usePoll } from "../api/hooks";
import { useDirectActivations } from "../api/oneActivation";
import { t } from "../i18n";
import { isSiteInstall } from "../modInstall";
import { isGameActive, useGameActive } from "../shell/gameActive";
import { runTask, toast, useTasks } from "../ui";

export const ASSETS_KEY = ["app_assets_status"] as const;
export type ArtKind = "editor" | "admin" | "character";
/** The order the kinds are made in when several need it (one at a time). */
export const ART_KINDS: readonly ArtKind[] = ["editor", "admin", "character"];
/** The backend's task titles (commands/app.rs extract_editor_task / extract_map_task / extract_character_task). Compared
 *  with the task feed's titles: not translated here (matches both ongoing and legacy titles). */
const TITLES: Record<ArtKind, readonly string[]> = {
  editor: ["Preparing game art", "Prepare game art"],
  admin: ["Extracting map art", "Extract map art"],
  character: ["Preparing character art", "Prepare character art"],
};
const FAILED_TEXT: Record<ArtKind, string> = { editor: "gameArt.editorFailed", admin: "gameArt.mapFailed", character: "gameArt.characterFailed" };
const RETRY_MS = 10 * 60 * 1000;
/** A canceled or refused run (Steam updates the game, the game starts) is no failure: the next status check (every 60 s)
 *  may start it again, and nothing before. */
export const ART_DEFER_MS = 30_000;

/** Task kinds that write mod, cook, profile, or runtime files read by the mods' overlay: it waits until none of these run
 *  and the workspace stays quiet for `ART_SETTLE_MS`. An install of a site mod counts too (`isSiteInstall`: that name is
 *  in a direct build alone). */
export const ART_WAIT_TASKS: readonly string[] = [
  "cook_ahead",
  "cook_run",
  "library_import",
  "library_add",
  "found_add",
  "datapack_add",
  "mod_install",
  "mod_install_fetch",
  "mod_link_fetch",
  "mod_updates_auto",
  "nexus_install",
  "modpack_install",
  "pack_install",
  "pack_update",
  "pack_apply_queued",
  "updates_crucible_install",
  "crucible_install",
  "crucible_update",
  "crucible_own_update",
  "crucible_repair",
  "runtime_install",
  "runtime_rollback",
  "runtime_uninstall",
];
const ART_WAIT_SET = new Set(ART_WAIT_TASKS);

/** Quiet period after changes or after a cook/install finishes before automatic game-art work starts. Longer than
 *  cook_ahead's 2 s gather window so an install that wakes the background cook waits for the cook too. */
export const ART_SETTLE_MS = 2_500;

// ---- the last failed start of each kind, until a newer start or newer art (the character view's "failed" line) ----
const artFailed = new Map<ArtKind, string>();
const failListeners = new Set<() => void>();
const failSnapshot = { v: 0 };
/** Notes (sig) or clears (null) a failed start of `kind`. */
export function noteArtFailed(kind: ArtKind, sig: string | null) {
  if ((artFailed.get(kind) ?? null) === sig) return;
  if (sig) artFailed.set(kind, sig); else artFailed.delete(kind);
  failSnapshot.v++;
  failListeners.forEach((f) => f());
}
/** Whether the last start of `kind` failed (and nothing newer came since). */
export function useArtFailed(kind: ArtKind): boolean {
  useSyncExternalStore((f) => { failListeners.add(f); return () => failListeners.delete(f); }, () => failSnapshot.v);
  return artFailed.has(kind);
}

/** Starts making `kind`'s art now (a button: the character view's "Prepare it now"); resolves with the new status.
 *  Refused while a client game runs. A failure is noted for `useArtFailed` and rethrown. */
export function startArt(kind: ArtKind, sig = "manual"): Promise<AssetsStatus> {
  if (isGameActive()) return Promise.reject({ code: "game_running", message: t("gameArt.gameRunning") } as KilnError);
  noteArtFailed(kind, null);
  return runTask<AssetsStatus>(() => api.appAssetsImport(kind, null), { quiet: true }).catch((e: KilnError) => {
    if (e?.code !== "steam_updating" && e?.code !== "canceled" && e?.code !== "game_running") noteArtFailed(kind, sig);
    throw e;
  });
}

export function useAssetsStatus() {
  return useQuery({ queryKey: ASSETS_KEY, queryFn: api.appAssetsStatus, staleTime: 30_000, refetchInterval: usePoll(60_000) });
}

const running = (task?: Task) => !!task && (task.state === "running" || task.state === "queued");

/** True when a background cook, mod/pack/runtime install, or profile activation is currently writing files. */
export function hasArtWriter(tasks: Record<TaskId, Task>, directGames: Record<string, true> = {}): boolean {
  if (Object.keys(directGames).length > 0) return true;
  for (const task of Object.values(tasks)) {
    if (running(task) && (ART_WAIT_SET.has(task.kind) || isSiteInstall(task.kind))) return true;
  }
  return false;
}

/** The running task of `kind` (from the task feed; the status names it too). */
export function useExtractTask(st?: AssetsStatus, kind: ArtKind = "editor"): Task | undefined {
  return useTasks((s) => {
    const tid = st?.[kind]?.task;
    const byId = tid ? s.tasks[tid] : undefined;
    if (running(byId)) return byId;
    for (const id of s.order) {
      const task = s.tasks[id];
      if (running(task) && task.kind === "app_assets_import" && TITLES[kind].includes(task.title)) return task;
    }
    return undefined;
  });
}

/** Whether the editor's own art is missing or from another game build (else only the mods' overlay can need work). */
const needsOwnArt = (e: AssetsStatus["editor"]) => !!e.canExtract && (!(e.source || e.present) || e.current === false);

/** What needs doing for `kind`, as a state signature (null: nothing). */
export function artWork(st: AssetsStatus, kind: ArtKind): string | null {
  if (kind === "editor") {
    const e = st.editor;
    if (e.task) return null;
    const mods = !!e.modded && !e.modded.current;
    return needsOwnArt(e) || mods
      ? `editor|${e.gameId ?? ""}@${e.gameBuild ?? ""}|${e.modded?.version ?? ""}|${e.modded?.inputFingerprint ?? ""}|${(e.modded?.mods ?? []).join(",")}`
      : null;
  }
  if (kind === "character") {
    // missing, or made from another game build (the stale archive backup rule is kiln_manage's: `current`)
    const c = st.character;
    if (!c || c.task || !c.canExtract) return null;
    return !c.present || c.current === false ? `character|${c.gameBuild ?? ""}|${c.build ?? ""}` : null;
  }
  const a = st.admin;
  if (a.task || !a.canExtract) return null;
  return !a.map || a.current === false ? `admin|${a.gameBuild ?? ""}` : null;
}

/** The first of `kinds` with work that may run now. While files are being written (`writing`) the mods' overlay waits. */
export function nextArtWork(st: AssetsStatus, kinds: readonly ArtKind[], writing: boolean): { kind: ArtKind; sig: string } | null {
  for (const kind of kinds) {
    if (writing && kind === "editor" && !needsOwnArt(st.editor)) continue;
    const sig = artWork(st, kind);
    if (sig) return { kind, sig };
  }
  return null;
}

/** The state an editor run that ended well left behind, when it is still out of date though nothing changed since
 *  `before` (the inputs' digest at its start): starting it again would not help. Null otherwise. */
export function stuckArtWork(before: string | null | undefined, after: AssetsStatus | null | undefined): string | null {
  const m = after?.editor?.modded;
  if (!m || m.current || !before || m.inputFingerprint !== before) return null;
  return artWork({ ...after, editor: { ...after.editor, task: null } }, "editor");
}

export interface ArtAutoInput {
  enabled: boolean;
  gameActive: boolean;
  artRunning: boolean;
  writersBusy: boolean;
  work: { kind: ArtKind; sig: string } | null;
}

export interface ArtAutoCallbacks {
  refreshStatus: () => Promise<void> | void;
  start: (kind: ArtKind, sig: string) => Promise<void>;
  setTimeout?: (fn: () => void, ms: number) => ReturnType<typeof setTimeout>;
  clearTimeout?: (id: ReturnType<typeof setTimeout>) => void;
  now?: () => number;
  settleMs?: number;
  retryMs?: number;
}

/** Coordinates automatic game-art runs so background cooks, installs, and rapid successive changes coalesce into one
 *  run after files come to rest. Pure timer/clock hooks make the settling rules deterministic in unit tests. */
export class ArtAutoScheduler {
  private timer: ReturnType<typeof setTimeout> | null = null;
  private timerKind: "refresh" | "run" | null = null;
  private pendingSig: string | null = null;
  private wasWriting = false;
  private needsRefreshAfterWrite = false;
  private settledAfterWrite = false;
  private inFlight = false;
  private disposed = false;
  private lastInput: ArtAutoInput | null = null;
  /** Signature -> until when it is not started again. */
  private notBefore = new Map<string, number>();

  constructor(private readonly cb: ArtAutoCallbacks) {}

  private setTimer(fn: () => void, ms: number) {
    return (this.cb.setTimeout ?? globalThis.setTimeout)(fn, ms);
  }

  private clearTimerHandle(id: ReturnType<typeof setTimeout>) {
    (this.cb.clearTimeout ?? globalThis.clearTimeout)(id);
  }

  private now(): number {
    return (this.cb.now ?? Date.now)();
  }

  private settleMs(): number {
    return this.cb.settleMs ?? ART_SETTLE_MS;
  }

  private retryMs(): number {
    return this.cb.retryMs ?? RETRY_MS;
  }

  private cancelTimer() {
    if (this.timer !== null) {
      this.clearTimerHandle(this.timer);
      this.timer = null;
    }
    this.timerKind = null;
    this.pendingSig = null;
  }

  /** The run of `sig` failed: the same state is not tried again for `retryMs`. */
  recordFailure(sig: string) {
    this.notBefore.set(sig, this.now() + this.retryMs());
  }

  /** The run of `sig` was canceled or refused: not again before the next status check ({@link ART_DEFER_MS}). */
  defer(sig: string) {
    this.notBefore.set(sig, this.now() + ART_DEFER_MS);
  }

  resume() {
    this.disposed = false;
  }

  dispose() {
    this.disposed = true;
    this.cancelTimer();
  }

  update(input: ArtAutoInput) {
    if (this.disposed) return;
    this.lastInput = input;
    if (!input.enabled) {
      this.cancelTimer();
      return;
    }
    if (input.writersBusy) {
      this.wasWriting = true;
      this.needsRefreshAfterWrite = true;
      this.settledAfterWrite = false;
      this.cancelTimer();
      return;
    }
    if (this.wasWriting) {
      this.wasWriting = false;
      this.cancelTimer();
    }
    if (input.gameActive || input.artRunning || this.inFlight) {
      this.cancelTimer();
      return;
    }
    if (this.needsRefreshAfterWrite) {
      if (this.timerKind !== "refresh") {
        this.cancelTimer();
        this.timerKind = "refresh";
        this.timer = this.setTimer(() => {
          this.timer = null;
          this.timerKind = null;
          if (this.disposed) return;
          const cur = this.lastInput;
          if (!cur || !cur.enabled || cur.writersBusy || cur.gameActive || cur.artRunning || this.inFlight) return;
          this.needsRefreshAfterWrite = false;
          this.settledAfterWrite = true;
          Promise.resolve(this.cb.refreshStatus()).then(() => {
            if (!this.disposed && this.lastInput) this.update(this.lastInput);
          }, () => {});
        }, this.settleMs());
      }
      return;
    }
    const work = input.work;
    if (!work) {
      this.settledAfterWrite = false;
      this.cancelTimer();
      return;
    }
    if (this.now() < (this.notBefore.get(work.sig) ?? 0)) {
      this.settledAfterWrite = false;
      this.cancelTimer();
      return;
    }
    if (this.settledAfterWrite) {
      this.settledAfterWrite = false;
      this.cancelTimer();
      this.launch(work.kind, work.sig);
      return;
    }
    if (this.timerKind === "run" && this.pendingSig === work.sig) return;
    this.cancelTimer();
    this.timerKind = "run";
    this.pendingSig = work.sig;
    this.timer = this.setTimer(() => {
      this.timer = null;
      this.timerKind = null;
      const sig = this.pendingSig;
      this.pendingSig = null;
      if (this.disposed) return;
      const cur = this.lastInput;
      if (!cur || !cur.enabled || cur.writersBusy || cur.gameActive || cur.artRunning || this.inFlight || !cur.work || cur.work.sig !== sig) return;
      this.launch(cur.work.kind, cur.work.sig);
    }, this.settleMs());
  }

  private launch(kind: ArtKind, sig: string) {
    this.inFlight = true;
    Promise.resolve(this.cb.start(kind, sig)).finally(() => {
      this.inFlight = false;
      if (!this.disposed && this.lastInput) this.update(this.lastInput);
    });
  }
}

/** Whether <GameArtAuto/> runs here: the desktop app, or the browser mock when a test asks for it
 *  (localStorage `kiln.mock.gameArtAuto` "1", dev builds only). */
const autoHere = () => api.isTauri() || (import.meta.env.DEV && typeof localStorage !== "undefined" && localStorage.getItem("kiln.mock.gameArtAuto") === "1");

/** Mount once (the shell does): runs the game-art work on its own; long runs and game-art extractions show in the
 *  header's task tray. `only`: those kinds alone (the Deck's save editor makes the editor's and the character's art,
 *  never the admin map's). */
export function GameArtAuto({ only }: { only?: ArtKind | readonly ArtKind[] } = {}) {
  const qc = useQueryClient();
  const { data: st, dataUpdatedAt } = useAssetsStatus();
  const editorTask = useExtractTask(st, "editor");
  const adminTask = useExtractTask(st, "admin");
  const characterTask = useExtractTask(st, "character");
  const directGames = useDirectActivations((s) => s.games);
  const writersBusy = useTasks((s) => hasArtWriter(s.tasks, directGames));
  const game = useGameActive();
  const kinds = only == null ? ART_KINDS : typeof only === "string" ? [only] : only;
  const kindsKey = kinds.join(",");
  const schedulerRef = useRef<ArtAutoScheduler | null>(null);
  if (!schedulerRef.current) {
    schedulerRef.current = new ArtAutoScheduler({
      refreshStatus: () => qc.invalidateQueries({ queryKey: ASSETS_KEY }),
      start: async (kind, sig) => {
        if (kind === "character") noteArtFailed("character", null);
        const before = qc.getQueryData<AssetsStatus>(ASSETS_KEY)?.editor.modded?.inputFingerprint;
        try {
          const after = await runTask<AssetsStatus>(() => api.appAssetsImport(kind, null), { quiet: true });
          const stuck = kind === "editor" ? stuckArtWork(before, after) : null;
          if (stuck) schedulerRef.current?.recordFailure(stuck);
        } catch (e) {
          const err = e as KilnError;
          if (err?.code === "steam_updating" || err?.code === "canceled" || err?.code === "game_running") {
            schedulerRef.current?.defer(sig);
          } else {
            schedulerRef.current?.recordFailure(sig);
            if (kind === "character") noteArtFailed("character", sig);
            toast.error(err, t(FAILED_TEXT[kind]));
          }
        } finally {
          await qc.invalidateQueries({ queryKey: ASSETS_KEY });
        }
      },
    });
  }
  useEffect(() => {
    const scheduler = schedulerRef.current;
    scheduler?.resume();
    return () => { scheduler?.dispose(); };
  }, []);
  // the game starting: the character art (the big one) stops; canceled keeps the old art and starts again later
  useEffect(() => {
    if (game && characterTask && autoHere()) void api.taskCancel(characterTask.id).catch(() => {});
  }, [game, characterTask]);
  // newer character art clears an old failure
  const charSig = st?.character ? `${st.character.present}|${st.character.extracted ?? ""}` : "";
  useEffect(() => { if (st?.character?.present && st.character.current !== false) noteArtFailed("character", null); }, [charSig, st?.character]);
  useEffect(() => {
    const scheduler = schedulerRef.current;
    if (!scheduler) return;
    const work = st ? nextArtWork(st, kinds, writersBusy) : null;
    scheduler.update({
      enabled: autoHere(),
      gameActive: game || isGameActive(),
      artRunning: !!(editorTask || adminTask || characterTask),
      writersBusy: writersBusy && !work,
      work,
    });
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [st, dataUpdatedAt, editorTask, adminTask, characterTask, writersBusy, game, kindsKey]);
  return null;
}
