// Cooking mods from the launcher (cook_plan, cook_run; docs/kiln/launcher/app.md "Preparing mods"). A mod with a cook
// recipe has files that are made on this PC from this game: models, animations, sounds. The launcher makes them before
// the game starts when a mod needs it (it was installed, updated or switched on, the game was updated, its last cook
// failed), shows what the tools are doing as a task, and never lets a cook stand in the way: a mod that could not be
// cooked is named with the tools' own words, the other mods are cooked, and the game starts. The player reads "prepare"
// for all of it, never "cook". "Prepare again" in a mod's menu, and on every notice that says a mod was not prepared
// (there for all it names), cooks it whenever the player asks; a mod whose cook is current says so first, with "Prepare
// anyway". A cook asked for while another runs waits for it (kiln_manage::cook_turn): the backend never answers it with
// `busy`.
import * as api from "../api/commands";
import type { BootSnapshot, CookJob, CookRun, GameId, ModCook, ProfileId } from "../api/commands";
import { toKilnError } from "../api/commands";
import { toast, waitTask, type ToastAction } from "../ui";
import { toolText } from "../ui/taskTitle";
import { canceledStart } from "./sfiWarnings";
import { bootSnapshotLine } from "./bootSnapshot";
import { notifyActivation } from "./notices";
import { t } from "../i18n";

/** Why a mod is cooked, as the end of "… because …" (kiln_manage::cook::CookReason::text). */
export function cookReason(reason: NonNullable<CookJob["reason"]>): string {
  switch (reason) {
    case "notCooked": return t("shell.cook.reasonNotCooked");
    case "modChanged": return t("shell.cook.reasonModChanged");
    case "gameChanged": return t("shell.cook.reasonGameChanged");
    case "lastFailed": return t("shell.cook.reasonLastFailed");
    case "newerKiln": return t("shell.cook.reasonNewerKiln");
    case "filesGone": return t("shell.cook.reasonFilesGone");
    case "asked": return t("shell.cook.reasonAsked");
  }
}

/** One mod that was not cooked: its name, then what the tools said last (their own lines, kept as lines). */
export const notCookedText = (m: ModCook) => t("shell.cook.notCookedText", { name: m.name, error: m.error ? toolText(m.error) : t("shell.cook.noWord") });

/** A mod to cook again: what its notice calls it. */
type Again = { id: string; name: string };

/** The button of a notice that says these mods were not prepared: what "Prepare again" in their menus does. */
const againButton = (gameId: GameId, mods: Again[]): ToastAction =>
  ({ label: t("mods.list.cookAgain"), onClick: () => void cookFailedAgain(gameId, mods) });

const notCookedTitle = (mods: Again[]) =>
  mods.length === 1 ? t("shell.cook.oneNotCooked", { name: mods[0].name }) : t("shell.cook.manyNotCooked", { count: mods.length });

/** What a cook run left to tell: nothing when every mod was cooked; else one notice that stays, naming each mod that
 *  was not cooked with the tools' text. The mod keeps the files it has (those of its last cook: a failed cook puts them
 *  back), or runs without them when it was never cooked here (no models of its own, its own
 *  animations refused) until a cook goes through; its button tries those mods again. */
export function notifyCook(gameId: GameId, run: CookRun | null | undefined, o: { quietOk?: boolean } = {}) {
  if (!run?.mods.length) return;
  const failed = run.mods.filter((m) => !m.ok);
  const ok = run.mods.length - failed.length;
  if (!failed.length) {
    if (!o.quietOk) toast.ok(ok === 1 ? t("shell.cook.oneCooked", { name: run.mods[0].name }) : t("shell.cook.manyCooked", { count: ok }), t("shell.cook.cookedDetail"));
    return;
  }
  const rest = ok ? t("shell.cook.failedRestOthers", { count: ok }) : t("shell.cook.failedRest");
  toast.info(notCookedTitle(failed), `${failed.map(notCookedText).join("\n\n")}\n\n${rest}`, { ms: 0, actions: [againButton(gameId, failed)] });
}

/** What a start says when its cook has mods to cook (Play, and a modpack offer's Launch). */
export const cookingNotice = (jobs: CookJob[]) =>
  toast.info(jobs.length === 1 ? t("shell.cook.cookingOne", { name: jobs[0].name }) : t("shell.cook.cookingMany", { count: jobs.length }), t("shell.cook.cookingDetail"));

/** A task canceled while it waited for another cook of the game (kiln_manage::cook_turn::WAITING_KIND): that cook goes
 *  on and writes its mods' files, so the start cannot go on to the game: it ends as a canceled one (no notice). */
export const canceledWaiting = (e: api.KilnError) => e.code === "canceled" && (e.detail as { kind?: string } | null | undefined)?.kind === "waiting_for_cook";

/** Cooks what needs a cook before the game starts. Resolves when it is done, whatever happened: a cook never stops a
 *  start (only a Cancel while it waits for another cook does: the start is canceled with it). The cook runs always: it applies the active profile first when it changed (kilnctl, another window), so the
 *  mods it cooks are the ones the start loads, and ends at once when nothing is due. `started` is told when the plan
 *  shows mods to cook (Play says "Preparing"). */
export async function cookBeforePlay(gameId: GameId, started?: (jobs: CookJob[]) => void): Promise<CookRun | null> {
  let due: CookJob[] = [];
  try {
    due = (await api.cookPlan(gameId).catch(() => [] as CookJob[])).filter((j) => j.reason);
    if (due.length) started?.(due);
    const run = await waitTask<CookRun>(await api.cookRun(gameId, null));
    void notifyActivation(run?.activation);
    notifyCook(gameId, run, { quietOk: true });
    const line = bootSnapshotLine(run?.bootSnapshot);
    if (line) toast.info(t("shell.cook.bootData"), line, { ms: 0 });
    return run;
  } catch (e) {
    const k = toKilnError(e);
    if (canceledWaiting(k)) throw canceledStart();
    // the game is running (it started outside the launcher), or the cook could not even be asked for: say it once, go on
    if (k.code !== "canceled" && k.code !== "game_running")
      toast.info(t("shell.cook.notCookedTitle"), t("shell.cook.startsAnyway", { error: k.message }), { ms: 0, actions: due.length ? [againButton(gameId, due)] : undefined });
    return null;
  }
}

/** Play once with another profile: the boot game-data step Play runs after its cook, for the mods of that single start
 *  (boot_snapshot_run; a single start cooks nothing, and waits for a cook that runs). Resolves when it is done,
 *  whatever happened: like the cook it never stops a start (a Cancel while it waits cancels the start), and what went
 *  wrong is one line. */
export async function bootSnapshotBeforeOnce(gameId: GameId, profileId: ProfileId): Promise<BootSnapshot | null> {
  try {
    const s = await waitTask<BootSnapshot>(await api.bootSnapshotRun(gameId, profileId));
    const line = bootSnapshotLine(s);
    if (line) toast.info(t("shell.cook.bootData"), line, { ms: 0 });
    return s;
  } catch (e) {
    const k = toKilnError(e);
    if (canceledWaiting(k)) throw canceledStart();
    // the game is running, or the step could not be asked for: the start goes on (and says what it refuses itself)
    if (k.code !== "canceled" && k.code !== "game_running" && k.code !== "not_found")
      toast.info(t("shell.cook.bootDataNotMade"), t("shell.cook.startsAnyway", { error: k.message }), { ms: 0 });
    return null;
  }
}

/** "Prepare again": one mod. A mod whose cook is current is not cooked again on one press: the notice says so, and its
 *  "Prepare anyway" cooks it (`cooked` runs after that cook: the caller reads the plan again). A mod another cook is at
 *  is waited for, and that cook's result is the answer. */
export async function cookAgain(gameId: GameId, id: string, name: string, cooked?: () => void): Promise<CookRun | null> {
  const job = await api.cookPlan(gameId).then((jobs) => jobs.find((j) => j.id === id)).catch(() => undefined);
  if (job && !job.reason) {
    toast.info(t("shell.cook.currentTitle", { name }), t("shell.cook.currentDetail"), {
      ms: 0, actions: [{ label: t("shell.cook.cookAnyway"), onClick: () => void cookNow(gameId, [{ id, name }]).then(cooked) }],
    });
    return null;
  }
  return cookNow(gameId, [{ id, name }]);
}

/** "Prepare again" for the mods a notice or Doctor names: one as in its menu; of several those that still need a cook. */
export async function cookFailedAgain(gameId: GameId, mods: Again[]): Promise<CookRun | null> {
  if (mods.length === 1) return cookAgain(gameId, mods[0].id, mods[0].name);
  const jobs = await api.cookPlan(gameId).catch(() => null);
  const due = jobs ? mods.filter((m) => jobs.some((j) => j.id === m.id && j.reason)) : mods;
  // none: what the menu says of a mod like that
  return due.length ? cookNow(gameId, due) : mods.length ? cookAgain(gameId, mods[0].id, mods[0].name) : null;
}

/** Cooks these mods whatever their records say, one after the other, and says once how it went. A cook that could not
 *  run at all (the game runs) ends it: the reason, with the button for the mods that are left. */
async function cookNow(gameId: GameId, mods: Again[]): Promise<CookRun | null> {
  const run: CookRun = { mods: [] };
  for (const [i, m] of mods.entries()) {
    try {
      const one = await waitTask<CookRun>(await api.cookRun(gameId, m.id));
      void notifyActivation(one?.activation);
      run.mods.push(...(one?.mods ?? []));
    } catch (e) {
      notifyCook(gameId, run);
      const left = mods.slice(i);
      if (toKilnError(e).code !== "canceled") toast.error(e, notCookedTitle(left), { actions: [againButton(gameId, left)] });
      return run.mods.length ? run : null;
    }
  }
  notifyCook(gameId, run);
  return run;
}
