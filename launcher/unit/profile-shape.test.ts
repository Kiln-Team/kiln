// A server profile's shape on the characters page: a captured character can have proportions and adjusted bones of mods' sets,
// which the page doesn't show. The profile must open all the same.
import { expect, test } from "bun:test";
import { lookShape } from "../src/pages/servers/characters/profiles";

test("a profile's shape may hold proportions and own bones", () => {
  expect(lookShape({ height: 1.2, width: 0.9 })).toBe(true);
  expect(lookShape({ proportions: { legs: { length: 0.75 } } })).toBe(true);
  expect(lookShape({ height: 1.1, ownBones: { "elf:head/ear_L": { scale: [1, 1.3, 1] } } })).toBe(true);
  for (const bad of [null, [], { height: 0 }, { height: "tall" }, { tilt: 1 }, { ownBones: [] }, { proportions: 2 }]) expect(lookShape(bad)).toBe(false);
});
