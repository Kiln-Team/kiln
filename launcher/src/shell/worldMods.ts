// Before Play: a mod the player's world has things from is switched off (since 1.0.5). One question, with the mods'
// names: Switch on and play, Play anyway, or Cancel. Which mods a world needs, the backend answers
// (kiln_manage::saves::world_mods): only what stands in the world and what Kiln noted at that save; about a world it
// knows nothing of, nothing. Only a start with the profile asks: one without mods has its own note. Nothing here ever
// stops a start: no answer in time, an error or no window to ask in, and the game starts as it did before.
import type { QueryClient } from "@tanstack/react-query";
import * as api from "../api/commands";
import type { LaunchRequest, Profile, ProfileId, WorldNeeds } from "../api/commands";
import { qk } from "../api/hooks";
import { t } from "../i18n";
import { toast } from "../ui";
import { applyBulk, buildRows, bulkPlan, hasCompanionOptOut, neededToo, type ModRow } from "./mods";
import { askWorldMods, canceledStart, pageStore, within, type PlayedStore } from "./sfiWarnings";

/** How long a start waits at most for what the question says (some small reads, and a world's file when a mod of it is
 *  off; then the profile and the Library for the names of the mods that go on too). */
export const WORLD_NEEDS_WAIT_MS = 2000;

/** localStorage: the ids of the worlds the player doesn't want to be asked about, the newest at the end. */
export const QUIET_WORLDS_KEY = "kiln.worldMods.quiet";
const QUIET_WORLDS_MAX = 128;

export function quietWorlds(store: PlayedStore = pageStore): string[] {
  try {
    const v: unknown = JSON.parse(store.getItem(QUIET_WORLDS_KEY) ?? "[]");
    return Array.isArray(v) ? v.filter((x): x is string => typeof x === "string") : [];
  } catch { return []; }
}

/** "Don't ask again for this world". */
export function quietWorld(worlds: readonly WorldNeeds[], store: PlayedStore = pageStore): void {
  const ids = [...new Set([...quietWorlds(store), ...worlds.map((w) => w.world)])].slice(-QUIET_WORLDS_MAX);
  try { store.setItem(QUIET_WORLDS_KEY, JSON.stringify(ids)); } catch { /* no storage: the next start asks again */ }
}

/** The Saves page takes every "Don't ask again" back. */
export function askAgain(store: PlayedStore = pageStore): void {
  try { store.setItem(QUIET_WORLDS_KEY, "[]"); } catch { /* no storage: nothing was kept either */ }
}

/** Each mod once, in the order the worlds name them. */
export const neededMods = (worlds: readonly WorldNeeds[]) =>
  [...new Map(worlds.flatMap((w) => w.mods).map((m) => [m.id, m])).values()];

/** The switched-off mods these worlds' mods need to load: the Mods page's own answer (neededToo). */
export function alsoNeeded(profile: Profile, worlds: readonly WorldNeeds[], library: readonly api.LibraryEntry[]): ModRow[] {
  const rows = buildRows({ library: [...library], profile, preview: null, found: [], launch: null, retained: [], xhlHost: null });
  const ids = new Set(neededMods(worlds).map((m) => `kiln/${m.id}`));
  return neededToo(rows.filter((r) => r.entry && ids.has(r.key)), rows);
}

/** `profile` with these worlds' mods on, with the mods those need to load, and with each its settings part that went off
 *  with it, as the Mods page's switch does. */
export function switchedOn(profile: Profile, worlds: readonly WorldNeeds[], library: readonly api.LibraryEntry[]): Profile {
  const on = new Set(neededMods(worlds).map((m) => `kiln/${m.id}`));
  for (const m of profile.mods.kiln.filter((x) => on.has(`kiln/${x.id}`))) {
    const part = library.find((e) => e.kind === "kiln" && e.id === m.id)?.versions.find((v) => v.version === m.version && v.hash === m.hash)?.companion;
    if (part && !hasCompanionOptOut(profile.companionOptOuts, `${part.kind}/${part.id}`)) on.add(`${part.kind}/${part.id}`);
  }
  const mods = Object.fromEntries(Object.entries(profile.mods).map(([kind, list]) =>
    [kind, list?.map((m) => (on.has(`${kind}/${m.id}`) ? { ...m, enabled: true } : m))])) as Profile["mods"];
  const out = { ...profile, mods };
  const more = bulkPlan(alsoNeeded(profile, worlds, library), true, profile);
  applyBulk(out, more.change, more.optOuts);
  return out;
}

async function switchOn(profileId: ProfileId, worlds: readonly WorldNeeds[], qc?: QueryClient): Promise<void> {
  const [profile, library] = await Promise.all([api.profileGet(profileId), api.libraryList().catch(() => [])]);
  await api.profileSave(switchedOn(profile, worlds, library));
  for (const k of [qk.profile(profileId), qk.profiles, ["profile_resolve", profileId], ["found_scan"], ["mod_folders"]]) void qc?.invalidateQueries({ queryKey: k });
}

/** The question before a start of `req`. Cancel ends the start; so does a mod that could not be switched on, with the
 *  reason said: the player asked to play with it, and the next Play asks again. */
export async function worldModsFirst(gameId: string, req: LaunchRequest, qc?: QueryClient): Promise<void> {
  if (req.mode !== "profile" || !req.profileId) return;
  const quiet = new Set(quietWorlds());
  const until = Date.now() + WORLD_NEEDS_WAIT_MS;
  const worlds = (await within(api.savesWorldNeeds(gameId, req.profileId), WORLD_NEEDS_WAIT_MS) ?? []).filter((w) => !quiet.has(w.world));
  if (!worlds.length) return;
  // (no answer in what is left of the time: the question comes without that line)
  const now = await within(Promise.all([api.profileGet(req.profileId), api.libraryList()]), Math.max(0, until - Date.now()));
  const answer = await askWorldMods(worlds, now ? alsoNeeded(now[0], worlds, now[1]).map((r) => r.name) : []);
  if (answer === "cancel") throw canceledStart();
  if (answer !== "on") return;
  try {
    await switchOn(req.profileId, worlds, qc);
  } catch (e) {
    toast.error(e, t("worldMods.failed"));
    throw canceledStart();
  }
}
