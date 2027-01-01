// The words of the question before a step back to a Kiln without room for one of the player's worlds (since 1.1.2;
// kiln_manage::saves::older_kiln finds the worlds, shell/sfiWarnings.ts asks, components/OlderKilnDialog.tsx shows it).
import { buildLabel, parseBuild } from "../api/channel";
import type { OlderKiln, OlderKilnPlace, TightReason, TightWorld } from "../api/commands";
import type { TFunction } from "../i18n";
import { withoutBuild } from "./chainCore";

/** What the player answered, or that there was nothing to ask. `cancel`: the window closed without an answer; `stay`:
 *  the newer Kiln stays; `go`: nothing was asked; `anyway`: the older Kiln, although it has no room for a world. */
export type StepBack = "cancel" | "stay" | "go" | "anyway";
export const goesBack = (a: StepBack): boolean => a === "go" || a === "anyway";

/** "1.1.2" of a runtime's version, "1.1.2 beta 3" of a test build's. */
export const shortKiln = (version: string): string => (parseBuild(version).beta ? buildLabel(version) : withoutBuild(version));

/** What `version` does to a world for one reason. `version` null (the update sources did not say which Kiln comes), or a
 *  reason of a later Kiln: only what the world needs. */
export function reasonLine(r: TightReason, version: string | null, t: TFunction): string {
  const p = { version: version && shortKiln(version), had: r.count, room: r.room };
  if (version && r.kind === "items") return t("olderKiln.items", p);
  if (version && r.kind === "templates-placed") return t("olderKiln.placed", p);
  if (version && r.kind === "templates-list") return t("olderKiln.list", p);
  return t("olderKiln.needs", { kiln: r.kiln });
}

/** The lines under a world, each once. */
export function worldLines(w: TightWorld, version: string | null, t: TFunction): string[] {
  const reasons = w.reasons.length ? w.reasons : [{ kind: "", count: 0, room: 0, kiln: w.kiln }];
  return [...new Set(reasons.map((r) => reasonLine(r, version, t)))];
}

/** A world's name, with its server's. */
export function worldTitle(w: TightWorld, place: OlderKilnPlace, t: TFunction): string {
  const world = w.name?.trim() || t("olderKiln.noName", { id: w.world });
  return place.name ? t("olderKiln.onServer", { world, server: place.name }) : world;
}

/** Things can go missing from bags: everything but a world that only can't be saved. */
const losesThings = (p: OlderKilnPlace): boolean => p.worlds.some((w) => !w.reasons.length || w.reasons.some((r) => r.kind !== "templates-placed"));

/** What the backup offered here can't bring back. */
export function backupLines(older: OlderKiln, t: TFunction): string[] {
  const button = t("olderKiln.backup"), places = older.places.filter(losesThings);
  return [
    ...(places.some((p) => p.gameId) ? [t("olderKiln.copyGame", { button })] : []),
    ...(places.some((p) => p.serverId) ? [t("olderKiln.copyServer", { button })] : []),
  ];
}

/** Every place can be copied from here. */
export const canBackUp = (older: OlderKiln): boolean => older.places.every((p) => !!p.gameId || !!p.serverId);
