import { expect, test } from "bun:test";
import type { LibraryEntry, Profile, WorldNeeds } from "../src/api/commands";
import type { PlayedStore } from "../src/shell/sfiWarnings";
import { alsoNeeded, askAgain, neededMods, quietWorld, quietWorlds, switchedOn } from "../src/shell/worldMods";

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
  expect(on(switchedOn(profile, [world("a", "chairs")], library))).toEqual(["chairs", "chairs-settings"]);
  expect(on(switchedOn({ ...profile, companionOptOuts: ["greeneye/chairs-settings"] }, [world("a", "chairs")], library))).toEqual(["chairs"]);
  expect(on(switchedOn(profile, [world("a", "chairs")], []))).toEqual(["chairs"]);
  expect(on(profile)).toEqual([]);
});

test("the mods a needed one needs to load go on with it, and no other; the question names the same ones", () => {
  const m = (id: string) => ({ id, version: "1.0.0", hash: id, enabled: false });
  const entry = (kind: string, id: string, manifest: object | null = null) => ({ kind, id, name: id.toUpperCase(), versions: [{ version: "1.0.0", hash: id, manifest }] });
  const library = [entry("kiln", "chairs", { dependencies: { wood: "*", tools: "*" } }), entry("kiln", "wood", { dependencies: { nails: "*" } }), entry("kiln", "nails"),
    entry("kiln", "other"), entry("native", "tools"), entry("native", "more")] as unknown as LibraryEntry[];
  const profile = { id: "p", mods: { kiln: [m("chairs"), m("wood"), m("other")], native: [m("tools"), m("more")] } } as unknown as Profile; // (nails: only in the Library)
  expect(alsoNeeded(profile, [world("a", "chairs")], library).map((r) => r.name)).toEqual(["WOOD", "TOOLS", "NAILS"]);
  const p = switchedOn(profile, [world("a", "chairs")], library);
  expect(p.mods.kiln.map((x) => [x.id, x.enabled])).toEqual([["chairs", true], ["wood", true], ["other", false], ["nails", true]]);
  expect(p.mods.native!.map((x) => x.enabled)).toEqual([true, false]);
  expect(profile.mods.kiln.map((x) => x.enabled)).toEqual([false, false, false]); // the profile it was given is left as it is
});
