// A pack's mods that are not in it (linked to a page of their own): what a window says of them, what is left out, what
// comes down, and whether the pack can go in as the switches stand. Pure (words only), tested in
// unit/crucible-linked.test.ts. What names the page's site is modInstall's (nothing of it in the Nexus Mods build).
import type { KilnError, PackCantHave, PackHeld, PackLinked } from "../api/commands";
import { t } from "../i18n";
import { packLinkedError, packLinkedProblem, packLinkedWhy } from "../modInstall";

/** One of a pack's mods, as these need it. */
export interface LinkedMod {
  id: string; name: string; optional: boolean;
  /** The pack links to it. */
  linked: boolean;
  /** The Library doesn't have it yet. */
  fresh: boolean;
  cant: PackCantHave | null;
  size: number | null;
  /** The version of the site it comes from: several mods of one file download once. */
  file: string | null;
}

/** What the Library has in its place: the same number with other contents, else its other versions; "" for neither. */
export const libraryHas = (m: PackCantHave) =>
  m.same ? t("crucible.linked.librarySame", { name: m.name, version: m.version })
    : m.have?.length ? t("crucible.linked.libraryHas", { name: m.name, version: m.version, have: m.have.join(", ") }) : "";

/** "Lamps 1.9.0 (your Library has 1.8.0), Bear 2.0.0". */
export const linkedNames = (mods: PackCantHave[]) => mods.map((m) => libraryHas(m) || m.name + " " + m.version).join(", ");

/** The pack doesn't carry these, and nothing here gets them. */
export const notCarried = (mods: PackCantHave[]) => t("crucible.linked.notCarried", { count: mods.length, names: linkedNames(mods) });

/** An error about linked mods in the launcher's words; null: not one, or its own message says it. */
export function linkedError(e: Pick<KilnError, "detail">): string | null {
  const d = e.detail as (Record<string, unknown> & { reason?: unknown }) | null | undefined;
  if (typeof d?.reason !== "string" || !d.reason.startsWith("linked-")) return null;
  const mods = d.mods as PackCantHave[] | undefined;
  if (d.reason === "linked-missing" && mods?.length) return notCarried(mods);
  return packLinkedError(d);
}

/** Why a waiting update did not go in, in the launcher's words where they have them. */
export const heldWhy = (held: PackHeld) => linkedError(held) ?? held.message;

/** What stands next to a mod that can't be had. */
export const cantWord = (c: PackCantHave, fetches: boolean) =>
  fetches ? packLinkedWhy(c.why) || t("crucible.linked.notAvailable") : t("crucible.linked.notInLibrary");

/** The switches as the pack goes in: the player's, with an optional mod that can't be had off. */
export function switches(mods: LinkedMod[], optional: Record<string, boolean>): Record<string, boolean> {
  const out = { ...optional };
  for (const m of mods) if (m.optional && m.cant) out[m.id] = false;
  return out;
}

export interface LinkedBlock {
  kind: "cant" | "missing" | "problem";
  /** What the main button says instead. */
  button: string;
  /** What is going on. */
  text: string;
}

/** Why the pack can't go in as the switches stand (null: nothing about its linked mods). */
export function linkedBlock(mods: LinkedMod[], survey: PackLinked | null | undefined, optional: Record<string, boolean>): LinkedBlock | null {
  if (!survey) return null;
  const needed = mods.flatMap((m) => (m.linked && !m.optional && m.cant ? [m.cant] : []));
  if (needed.length) {
    return survey.fetches
      ? { kind: "cant", button: t("crucible.linked.cantInstall"), text: packLinkedError({ reason: "linked-unavailable", mods: needed }) || t("crucible.linked.cantInstall") }
      : { kind: "missing", button: t("crucible.linked.addFirst"), text: notCarried(needed) };
  }
  if (survey.problem) {
    const waiting = mods.filter((m) => m.linked && m.fresh && (!m.optional || optional[m.id]));
    if (waiting.length) {
      const button = survey.problem === "offline" ? t("crucible.linked.goOnline") : survey.problem === "update-kiln" ? t("crucible.linked.updateKiln") : t("crucible.linked.unchecked");
      return { kind: "problem", button, text: packLinkedProblem(survey.problem, waiting.length) };
    }
  }
  return null;
}

/** What the switched-on linked mods the Library lacks download: each file once. */
function linkedBytes(mods: LinkedMod[], optional: Record<string, boolean>): number {
  const files = new Map<string, number>();
  for (const m of mods) if (m.linked && m.fresh && !m.cant && m.file && (!m.optional || optional[m.id])) files.set(m.file, m.size ?? 0);
  return [...files.values()].reduce((s, n) => s + n, 0);
}

/** The pack's download with the switches as they stand (`download`: as the preview came, its linked part `survey`'s). */
export const downloadFor = (download: number, mods: LinkedMod[], survey: PackLinked | null | undefined, optional: Record<string, boolean>) =>
  survey ? download - survey.download + linkedBytes(mods, optional) : download;
