// What kiln.nexus's part says of a pack's linked mods. crucible/linked.ts asks through ../index; the Nexus Mods build has
// ../off.tsx's stand-ins, which say nothing.
import type { PackCantHave } from "../../api/commands";
import { siteT } from "./words";

/** The engine's word for why a mod can't be had -> the key of its words. */
const WHY: Record<string, string> = {
  "taken-down": "takenDown", harmful: "harmful", withdrawn: "withdrawn", "on-hold": "onHold", gone: "gone", "other-file": "otherFile",
};

/** "3 mods come from their own pages on kiln.nexus." */
export const packLinkedLine = (count: number) => siteT("pack.linked", { count });

/** The label of a linked mod whose page has the Adult label ("": this build shows none). */
export const packAdultLabel = (): { word: string; hint: string } => ({ word: siteT("browse.adult.chip"), hint: siteT("browse.adult.hint") });

/** Why a mod can't be had, in a few words ("": a word these don't know). */
export const packLinkedWhy = (why: string) => (Object.hasOwn(WHY, why) ? siteT("pack.why." + WHY[why]) : "");

/** Nothing could be found out about the `count` of them the Library still lacks: "offline", "update-kiln" or anything else. */
export function packLinkedProblem(problem: string, count: number): string {
  return siteT(problem === "update-kiln" ? "pack.updateKiln" : problem === "offline" ? "pack.offline" : "pack.unchecked", { count });
}

/** The sentence for an error's detail about linked mods; null: not one of these (the launcher says it itself, or the
 *  error's own message does). */
export function packLinkedError(detail: Record<string, unknown>): string | null {
  if (detail.reason === "linked-unavailable") {
    const mods = detail.mods as PackCantHave[] | undefined;
    if (!mods?.length) return null;
    const list = mods.map((m) => {
      const why = packLinkedWhy(m.why);
      return m.name + " " + m.version + (why ? ": " + why : "");
    }).join("; ");
    return siteT("pack.unavailable", { count: mods.length, list });
  }
  if (detail.reason === "linked-offline" && typeof detail.count === "number") return packLinkedProblem(String(detail.why), detail.count);
  if (detail.reason === "linked-down" && typeof detail.name === "string") return siteT("pack.down", { name: detail.name, version: String(detail.version ?? "") });
  if (detail.reason === "linked-lost" && Array.isArray(detail.names) && detail.names.length)
    return siteT("pack.studio.lost", { count: detail.names.length, list: detail.names.join(", ") });
  if (detail.reason === "linked-wrong" && typeof detail.name === "string") return siteT("pack.wrong", { name: detail.name, version: String(detail.version ?? "") });
  return null;
}
