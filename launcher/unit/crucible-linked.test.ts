// A pack's linked mods as a window says them (src/crucible/linked.ts): what is left out, what comes down, what keeps the
// pack out and in which words.
import { expect, test } from "bun:test";
import { cantWord, downloadFor, heldWhy, linkedBlock, linkedError, linkedNames, switches, type LinkedMod } from "../src/crucible/linked";
import type { PackCantHave, PackLinked } from "../src/api/commands";

const cant = (id: string, over: Partial<PackCantHave> = {}): PackCantHave => ({ kind: "kiln", id, name: id, version: "1.0.0", why: "taken-down", optional: false, ...over });
const mod = (id: string, over: Partial<LinkedMod> = {}): LinkedMod => ({ id, name: id, optional: false, linked: true, fresh: true, cant: null, size: 1000, file: "mv_" + id, ...over });
const survey = (over: Partial<PackLinked> = {}): PackLinked => ({ count: 2, download: 2000, missing: 2, fetches: true, ...over });

test("an optional mod that can't be had is off whatever its switch says; the others keep theirs", () => {
  const mods = [mod("a", { optional: true, cant: cant("a", { optional: true }) }), mod("b", { optional: true })];
  expect(switches(mods, { a: true, b: true })).toEqual({ a: false, b: true });
});

test("the download follows the switches: each file once, nothing that can't be had or is in the Library", () => {
  const mods = [mod("a"), mod("b", { file: "mv_a" }), mod("c", { optional: true, size: 500 }), mod("d", { fresh: false }), mod("e", { cant: cant("e") })];
  // 300 of the pack's own files beside the 1500 the survey counted
  expect(downloadFor(1800, mods, survey({ download: 1500 }), { c: true })).toBe(1800);
  expect(downloadFor(1800, mods, survey({ download: 1500 }), { c: false })).toBe(1300);
  expect(downloadFor(700, mods, null, {})).toBe(700);
});

test("a needed mod that can't be had keeps the pack out, and says which and why", () => {
  const block = linkedBlock([mod("Lamps", { cant: cant("Lamps") })], survey(), {})!;
  expect(block.kind).toBe("cant");
  expect(block.button).toBe("Mods not available");
  expect(block.text).toBe("This pack needs a mod that can't be had: Lamps 1.0.0: taken down. Nothing was changed.");
  expect(cantWord(cant("a", { why: "gone" }), true)).toBe("it isn't there any more");
});

test("where nothing gets linked mods, it names what to add and never a site", () => {
  const block = linkedBlock([mod("Lamps", { cant: cant("Lamps", { why: "", have: ["1.8.0"] }) })], survey({ fetches: false }), {})!;
  expect(block.kind).toBe("missing");
  expect(block.text).toBe("This pack doesn't carry 1 of its mods: Lamps 1.0.0 (your Library has 1.8.0). Add it to your Library, then install it again.");
  expect(block.text).not.toContain("nexus");
  expect(cantWord(cant("a", { why: "" }), false)).toBe("Not in your Library");
});

test("offline keeps it out only while a mod that has to come is switched on", () => {
  const s = survey({ problem: "offline" });
  const optional = mod("b", { optional: true });
  expect(linkedBlock([mod("a"), optional], s, {})!.text).toBe("1 mod still has to come from kiln.nexus: go online to install this pack.");
  expect(linkedBlock([optional], s, { b: true })!.button).toBe("Go online first");
  expect(linkedBlock([optional], s, { b: false })).toBeNull();
  expect(linkedBlock([mod("a", { fresh: false })], s, {})).toBeNull();
  expect(linkedBlock([mod("a")], survey(), {})).toBeNull();
  expect(linkedBlock([mod("a")], null, {})).toBeNull();
});

test("an engine's refusal is said in the launcher's words, any other stays as it is", () => {
  expect(linkedError({ detail: { reason: "linked-offline", why: "update-kiln", count: 2 } }))
    .toBe("2 mods still have to come from kiln.nexus, which needs a newer Kiln: update Kiln, then install this pack.");
  expect(linkedError({ detail: { reason: "linked-wrong", name: "Lamps", version: "1.0.0" } })).toContain("Lamps 1.0.0");
  expect(linkedError({ detail: { reason: "linked-down", name: "Lamps", version: "1.0.0" } }))
    .toBe("Lamps 1.0.0 was taken down, so Kiln doesn't put it on the server. Nothing was changed.");
  expect(linkedError({ detail: { reason: "linked-lost", names: ["Lamps", "Bear"] } }))
    .toBe("These can't be linked any more and go into the pack now: Lamps, Bear. Publish again to go on.");
  expect(linkedError({ detail: { reason: "linked-lost", names: [] } })).toBeNull();
  expect(linkedError({ detail: { reason: "linked-failed" } })).toBeNull();
  expect(linkedError({ detail: { reason: "pulled" } })).toBeNull();
  expect(linkedError({ detail: null })).toBeNull();
  expect(heldWhy({ message: "as the engine says it" })).toBe("as the engine says it");
  expect(linkedNames([cant("a"), cant("b", { have: ["0.9.0", "0.8.0"] })])).toBe("a 1.0.0, b 1.0.0 (your Library has 0.9.0, 0.8.0)");
});
