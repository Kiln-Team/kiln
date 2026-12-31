import { expect, test } from "bun:test";
import type { LibraryEntry, Profile, WorldNeeds } from "../src/api/commands";
import type { PlayedStore } from "../src/shell/sfiWarnings";
import { askAgain, neededMods, quietWorld, quietWorlds, switchedOn } from "../src/shell/worldMods";

const store = (text: string | null = null): PlayedStore & { text: string | null } => ({
  text, getItem() { return this.text; }, setItem(_, v) { this.text = v; },
});
const world = (id: string, ...mods: string[]): WorldNeeds => ({ world: id, file: "world0.ksd", mods: mods.map((m) => ({ id: m, name: m })) });

test("don't ask again is kept by world, once each, and nonsense in the store asks again", () => {
  const s = store();
  expect(quietWorlds(s)).toEqual([]);
  quietWorld([world("a", "x")], s);
  quietWorld([world("b", "x"), world("a", "y")], s);
  expect(quietWorlds(s)).toEqual(["a", "b"]);
  askAgain(s);
  expect(quietWorlds(s)).toEqual([]);
  expect(quietWorlds(store("{"))).toEqual([]);
  expect(quietWorlds(store('{"a":1}'))).toEqual([]);
  expect(quietWorlds(store('["a",3]'))).toEqual(["a"]);
});

test("a mod two worlds need is one mod", () => {
  expect(neededMods([world("a", "x", "y"), world("b", "y", "z")]).map((m) => m.id)).toEqual(["x", "y", "z"]);
});

test("switching on takes the mod's settings part along, as the Mods page does, unless the player left it out", () => {
  const m = (id: string, enabled: boolean) => ({ id, version: "1.0.0", hash: id, enabled });
  const profile = { id: "p", mods: { kiln: [m("chairs", false), m("other", false)], greeneye: [m("chairs-settings", false)] } } as unknown as Profile;
  const library = [{ kind: "kiln", id: "chairs", versions: [{ version: "1.0.0", hash: "chairs", companion: { kind: "greeneye", id: "chairs-settings", version: "1.0.0", hash: "chairs-settings" } }] }] as unknown as LibraryEntry[];
  const on = (p: Profile) => Object.values(p.mods).flat().filter((x) => x.enabled).map((x) => x.id);
  expect(on(switchedOn(profile, new Set(["chairs"]), library))).toEqual(["chairs", "chairs-settings"]);
  expect(on(switchedOn({ ...profile, companionOptOuts: ["greeneye/chairs-settings"] }, new Set(["chairs"]), library))).toEqual(["chairs"]);
  expect(on(switchedOn(profile, new Set(["chairs"]), []))).toEqual(["chairs"]);
  expect(on(profile)).toEqual([]);
});
