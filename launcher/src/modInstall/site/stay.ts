// "Stay on this version", asked for with an older version that a page picked: set once that version is in.
import type { QueryClient } from "@tanstack/react-query";
import type { ModKind } from "../../api/commands";
import { toast } from "../../ui";
import { setChoice } from "../flows";
import { siteT } from "./words";

/** Server installs can need a hand-off to another page before the mod is available. */
export async function stayOn(qc: QueryClient, mod: { kind: ModKind; id: string } | null | undefined, name: string, version: string) {
  if (mod) await setChoice(qc, { what: "mod", kind: mod.kind, id: mod.id, choice: "stay" });
  else toast.info(siteT("browse.older.later", { name, version }), undefined, { ms: 0 });
}
