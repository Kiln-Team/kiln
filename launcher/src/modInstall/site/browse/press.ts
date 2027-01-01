// A press on Install or Update, from any page of Browse. The engine decides what happens (./api.ts `install`): it starts
// at once, or the install window opens first. Installs run side by side and go on when the page closes.
import { useQueryClient, type QueryClient } from "@tanstack/react-query";
import { useEffect } from "react";
import { useNavigate, type NavigateFunction } from "react-router-dom";
import { create } from "zustand";
import * as commands from "../../../api/commands";
import type { TaskId } from "../../../api/commands";
import { addToServer } from "../../../pages/servers/serverModsFlows";
import { checkModUpdates } from "../../../shell/modUpdates";
import { toast, useTasks, waitTask } from "../../../ui";
import { serverProfile, type Outcome } from "../../api";
import { refresh, sayResult, sayUpdated, sayWaiting } from "../../flows";
import { sayStaged } from "../../onServer";
import { added, close, useInstallStore } from "../install";
import { stayAfterAdd, stayOn } from "../stay";
import { siteT } from "../words";
import * as api from "./api";
import { bk, type Bytes, type InstallResult, type Mark, type Target } from "./api";
import { verifyDestination, type Destination } from "./detail";
import { placeKey } from "./state";
import { troubleWords } from "./Trouble";

declare module "../../../api/commands" {
  interface KilnEvents { "kiln://mod-browse-bytes": Bytes }
}

/** `<kind>/<id> <project>`: what a press came to so far; `task` null: the site is being asked. */
interface PressStore { running: Record<string, { task: TaskId | null }>; bytes: Record<TaskId, { done: number; total: number }> }
export const usePresses = create<PressStore>(() => ({ running: {}, bytes: {} }));
const at = (target: Target, project: string) => `${placeKey(target)} ${project}`;
const mark = (key: string, on: { task: TaskId | null } | null) => usePresses.setState((s) => {
  const running = { ...s.running };
  if (on) return { running: { ...running, [key]: on } };
  const bytes = { ...s.bytes };
  const task = running[key]?.task;
  if (task) delete bytes[task];
  delete running[key];
  return { running, bytes };
});

/** What is going on with a mod for this target: null when nothing is; `progress` null while the site is asked. */
export function usePress(target: Target | null, project: string): { progress: number | null; task: TaskId | null; bytes: { done: number; total: number } | null } | null {
  const on = usePresses((s) => (target ? s.running[at(target, project)] : undefined));
  const task = useTasks((s) => (on?.task ? s.tasks[on.task] : undefined));
  const bytes = usePresses((s) => (on?.task ? s.bytes[on.task] : undefined));
  return on ? { progress: on.task ? task?.progress ?? 0 : null, task: on.task, bytes: bytes ?? null } : null;
}

export interface Pressed { id: string; title: string }
/** The picked version is an older one. `stay`: "Stay on this version"; `newest`: the one the site offers. */
export interface PickedOlder { version: string; newest: string; stay: boolean }

/** Whether the install window opens for this older version anyway, as the target has a newer copy or one from elsewhere:
 *  then it asks about staying too, and the page does not ask first. `lines`: newest first. */
export function windowAsks(mark: Mark | undefined, lines: { id: string }[], picked: { id: string }): boolean {
  if (mark?.have === "elsewhere") return true;
  const has = mark?.have === "installed" ? lines.findIndex((l) => l.id === mark.versionId) : -1;
  return has >= 0 && has < lines.findIndex((l) => l.id === picked.id);
}

interface InstallOptions { mark?: Mark; version?: string; older?: PickedOlder; fixed?: boolean }

async function follow(qc: QueryClient, nav: NavigateFunction, place: Destination, gameId: string | null, mod: Pressed, task: TaskId, opts: InstallOptions) {
  const { older } = opts;
  const { target } = place;
  const server = target.kind === "server" ? target.id : null;
  const profile = server ? serverProfile(server) : target.id;
  const window = { gameId: gameId ?? "", profile, flush: async () => true };
  const result = await waitTask<InstallResult>(task);
  await refresh(qc, profile).catch(() => {});
  if ("refs" in result) {
    if (result.added) {
      toast.ok(siteT("browse.done.server", { name: mod.title, server: place.name }));
      if (older?.stay && !result.stays) await stayOn(qc, null, mod.title, older.version);
      return;
    }
    // the server's add flow has a question first, which its own page shows
    const add = async () => {
      // This toast may be accepted long after the download finished.
      if (opts.fixed) {
        try { await verifyDestination(place); }
        catch (e) { void close(result.token).catch(() => {}); toast.error(e); return; }
      }
      nav(`/servers/${encodeURIComponent(target.id)}/mods`);
      const running = await commands.serverStatus(target.id).then((x) => x.state === "running", () => false);
      if (await addToServer({ id: target.id, name: place.name, qc, running }, result.refs)) {
        await added(result.token, target.id).catch(() => {});
        if (older?.stay) await stayAfterAdd(qc, target.id, result.refs[0], mod.title, older.version);
      }
      await refresh(qc, profile).catch(() => {});
    };
    toast.info(siteT("browse.done.asks", { name: mod.title, server: place.name }), undefined, { ms: 0, actions: [{ label: siteT("browse.done.look"), onClick: () => void add() }] });
    return;
  }
  const handed = !!server && !!result.handOver?.length;
  if (result.asks.length || handed || result.outcomes.some((o) => o.state === "failed")) {
    if (handed) nav(`/servers/${encodeURIComponent(server!)}/mods`);
    sayResult(qc, window, result, false);
    if (server && older?.stay && !result.stays && !result.outcomes.some((o) => o.state === "failed")) await stayOn(qc, null, mod.title, older.version);
    return;
  }
  const done = result.outcomes.filter((o): o is Extract<Outcome, { state: "updated" }> => o.state === "updated");
  const waits = result.outcomes.filter((o): o is Extract<Outcome, { state: "waiting" }> => o.state === "waiting");
  if (result.live === "staged") sayStaged(qc, window, done);
  else sayUpdated(qc, window, done, false, place.pack ? siteT("browse.action.inPack", { name: mod.title, pack: place.name })
    : !opts.version && opts.mark?.update ? undefined : siteT("install.done", { name: mod.title }));
  sayWaiting(qc, waits);
  if (older?.stay && !result.stays) await stayOn(qc, null, mod.title, older.version);
}

/** Install, Update, or one picked version of a mod into `place`. */
export function useInstall() {
  const qc = useQueryClient();
  const nav = useNavigate();
  return async (place: Destination, gameId: string | null, mod: Pressed, opts: InstallOptions = {}) => {
    const key = at(place.target, mod.id);
    if (usePresses.getState().running[key]) return;
    mark(key, { task: null });
    const again = () => qc.invalidateQueries({ queryKey: bk.marks });
    try {
      if (opts.fixed) await verifyDestination(place);
      const got = await api.install(mod.id, place.target, gameId, { version: opts.version ?? null, stay: opts.older?.stay ?? false });
      if (got.state === "ask") {
        useInstallStore.getState().open(got.link, place.target, opts.older && { stay: opts.older.stay, newest: opts.older.newest }, opts.fixed ? place : undefined);
      } else if (got.state === "failed") toast.error(siteT("browse.failed.install", { name: mod.title }), troubleWords(got.trouble).title);
      else if (got.state === "linked") {
        const profile = place.target.kind === "server" ? serverProfile(place.target.id) : place.target.id;
        await refresh(qc, profile).catch(() => {});
        void checkModUpdates(qc, { offline: true }).catch(() => {});
        toast.ok(siteT("install.linked", { name: mod.title }));
      } else if (got.state === "have") toast.info(siteT("install.row.same"), opts.fixed ? place.name : mod.title);
      else if (got.state === "going") {
        mark(key, { task: got.task });
        await follow(qc, nav, place, gameId, mod, got.task, opts);
      }
    } catch (e) {
      if ((e as { code?: string } | null)?.code !== "canceled") toast.error(e, siteT("browse.failed.install", { name: mod.title }));
    } finally {
      mark(key, null);
      void again();
    }
  };
}

/** The bytes of the installs, and those already going when a page opens. Mounted with every page of Browse. */
export function usePressFeed() {
  useEffect(() => {
    let live = true;
    let off: (() => void) | undefined;
    commands.onKilnEvent(api.BYTES_EVENT, (x) => {
      usePresses.setState((s) => s.running[at(x.target, x.project)]?.task !== x.task ? s : ({ bytes: { ...s.bytes, [x.task]: { done: x.done, total: x.total } } }));
    }).then((f) => { if (live) off = f; else f(); }).catch(() => {});
    return () => { live = false; off?.(); };
  }, []);
}
