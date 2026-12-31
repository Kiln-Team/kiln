// The site's own lists in the player's language: its categories and its kinds of mod. The site sends them in English;
// one that Kiln has no words for (a later one) keeps the site's own label.
import type { TFunction } from "../../../i18n";

export function worksUnknown(st: TFunction, place?: string): string {
  return place?.trim() ? st("browse.filter.worksUnknown", { place }) : st("browse.filter.worksUnknownNoGame");
}

const CATEGORIES = ["qol", "building", "combat", "creatures", "companions", "items", "world", "ui", "server", "library"];
export const categoryName = (st: TFunction, c: { id: string; label?: string }): string => (CATEGORIES.includes(c.id) ? st(`browse.category.${c.id}`) : c.label ?? c.id);

/** The mods Kiln runs through its support for another loader, by that loader's name. */
const LOADERS: Readonly<Record<string, string>> = {
  emf: "EMF", eml: "EML", shroudforge: "ShroudForge", set: "Shrouded Engine Tweaks", greeneye: "Greeneye Loader", flame: "Flame",
  shroudtopia: "Shroudtopia", enshwick: "Enshwick", dllmod: "Enshrouded ModLoader",
};
export interface Kind { id: string; label: string; needs?: string | null }
export function kindName(st: TFunction, k: Kind): string {
  if (k.id === "kiln" || k.id === "plugin" || k.id === "native") return st(`browse.kind.${k.id}`);
  if (k.id === "xhl") return st("browse.kind.of", { name: "XHL" });
  if (k.id === "shroudlink" || k.id === "ember") return st("browse.kind.server", { name: k.id === "ember" ? "Ember" : "shroudlink" });
  return Object.hasOwn(LOADERS, k.id) ? st("browse.kind.of", { name: LOADERS[k.id] }) : k.label;
}
/** What a kind asks of the player, for the ones that ask something. */
export function kindNeeds(st: TFunction, k: Kind): string | undefined {
  if (!k.needs) return undefined;
  if (k.id === "native" || k.id === "plugin") return st("browse.kindNeeds.native");
  return Object.hasOwn(LOADERS, k.id) ? st("browse.kindNeeds.support", { name: LOADERS[k.id] }) : k.id === "xhl" || k.id === "shroudlink" || k.id === "ember" ? st(`browse.kindNeeds.${k.id}`) : k.needs;
}
