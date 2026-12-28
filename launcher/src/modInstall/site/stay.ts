// "Stay on this version", asked for with an older version that a page picked: set once that version is in.
import type { QueryClient } from "@tanstack/react-query";
import type { ModKind } from "../../api/commands";
import { toast } from "../../ui";
import { setChoice } from "../flows";
import { siteT } from "./words";

/** `mod`: a mod of the download that went in (the others of the same download follow it). Null: it is not in yet, as the
 *  game runs or something is asked first; nothing can be kept on a version that is not there, and the player is told where
 *  to choose it later. */
export async function stayOn(qc: QueryClient, mod: { kind: ModKind; id: string } | null | undefined, name: string, version: string) {
  if (mod) await setChoice(qc, { what: "mod", kind: mod.kind, id: mod.id, choice: "stay" });
  else toast.info(siteT("browse.older.later", { name, version }), undefined, { ms: 0 });
}
