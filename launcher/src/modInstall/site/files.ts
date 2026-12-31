// "Optional files…" of a mod in the list: the install window over the version that is there, where they are added and taken
// away.
import { keyOf, serverOf, type Rows } from "../api";
import type { Target as At } from "../flows";
import type { RowMod } from "../useModInstall";
import { useInstallStore } from "./install";

/** Opens the window for the mod's version. Null: it has no optional files. */
export function openFiles(at: At, data: Rows, mod: RowMod): (() => void) | null {
  if (!mod.kind || !mod.entry) return null;
  const key = keyOf({ kind: mod.kind, id: mod.id });
  const files = data.site?.optional?.find((o) => o.mods.includes(key));
  if (!files) return null;
  const server = serverOf(at.profile);
  return () => useInstallStore.getState().open(files.link, server ? { kind: "server", id: server } : { kind: "profile", id: at.profile });
}
