// What a press on an optional file ticks besides it (src/modInstall/site/install.ts pressTick). The window is
// tests/mod-install-files.spec.ts.
import { expect, test } from "bun:test";
import { pressTick, type OptionalFile } from "../src/modInstall/site/install";

const file = (id: string, ...needs: string[]): OptionalFile => ({ id, title: id, about: null, size: 1, mods: [`kiln/${id}`], have: false, ticked: false, needs, instead: [], cannot: null });
const FILES = [file("base"), file("roof", "base"), file("flag", "roof"), file("door", "base"), file("lamp")];

test("a tick takes along what the file needs, through every step, and nothing else", () => {
  expect(pressTick(FILES, [], "lamp")).toEqual(["lamp"]);
  expect(pressTick(FILES, [], "flag")).toEqual(["base", "roof", "flag"]);
  expect(pressTick(FILES, ["lamp", "base"], "door")).toEqual(["base", "door", "lamp"]);
});

test("a tick that goes takes along what needs the file, not what the file needed", () => {
  const all = FILES.map((f) => f.id);
  expect(pressTick(FILES, all, "base")).toEqual(["lamp"]);
  expect(pressTick(FILES, all, "flag")).toEqual(["base", "roof", "door", "lamp"]);
});

test("two files that need each other come and go together", () => {
  const both = [file("left", "right"), file("right", "left")];
  expect(pressTick(both, [], "left")).toEqual(["left", "right"]);
  expect(pressTick(both, ["left", "right"], "right")).toEqual([]);
});
