// What Pack Studio, the Share window and a server's players' pack make of the site's "no" (PackStudio.tsx): each answer
// of the site, the reason said for each mod, and the one button where there is one.
import { expect, test } from "bun:test";
import type { KilnError } from "../src/api/commands";
import { packRefusal, packRefusalFix } from "../src/modInstall";

const names = { "kiln/lamps": "Lamps", "kiln/bear": "Bear" };
const answer = (error: string, mods?: unknown[], message = "no"): KilnError =>
  ({ code: "invalid_argument", message, detail: { status: 422, service: { error, message, mods } } });
const mod = (id: string, reason: string, more: Record<string, unknown> = {}) => ({ kind: "kiln", id, reason, ...more });
const page = { where: "mod", page: "https://kiln.nexus/mods/x" };

test("a linked mod that can't be had is named with why, and nothing is offered", () => {
  const no = packRefusal(answer("pack-link", [mod("lamps", "withdrawn"), mod("bear", "pulled"), mod("new-one", "a-reason-of-later")]), names, true)!;
  expect(no.kind).toBe("link");
  expect(no.mods.map((m) => [m.key, m.name, m.why, m.linkable])).toEqual([
    ["kiln/lamps", "Lamps", "withdrawn", false], ["kiln/bear", "Bear", "pulled", false], ["kiln/new-one", "new-one", "missing", false],
  ]);
  expect(packRefusalFix(no)).toBeNull();
});

test("a carried mod the pack may not carry is linked to where it has a page others can open", () => {
  const no = packRefusal(answer("pack-choice", [
    mod("lamps", "reference", page), mod("bear", "unset", page), mod("linked-only", "public", page),
    mod("mine", "reference", { where: "mod" }), mod("never", "none", { where: "mod" }), mod("cfg", "reference", { ...page, where: "override" }),
  ]), names, false)!;
  expect(no.mods.map((m) => [m.key, m.why, m.linkable])).toEqual([
    ["kiln/lamps", "carry", true], ["kiln/bear", "carry", true], ["kiln/linked-only", "linkOnly", true],
    ["kiln/mine", "closed", false], ["kiln/never", "none", false], ["kiln/cfg", "closed", false],
  ]);
  expect(packRefusalFix(no)).toEqual({ label: "Link to them instead", link: ["kiln/lamps", "kiln/bear", "kiln/linked-only"] });
});

test("a mod already asked to be linked and refused again is not offered twice", () => {
  const no = packRefusal(answer("pack-choice", [mod("lamps", "reference", page), mod("bear", "reference", page)]), names, true, ["kiln/lamps"])!;
  expect(no.mods.map((m) => [m.why, m.linkable])).toEqual([["otherCopy", false], ["carry", true]]);
  expect(packRefusalFix(no)).toEqual({ label: "Link to it instead", link: ["kiln/bear"] });
  const both = packRefusal(answer("pack-choice", [mod("lamps", "reference", page)]), names, true, ["kiln/lamps"])!;
  expect(packRefusalFix(both)).toBeNull();
});

test("a site that takes no links just now: the files go back in", () => {
  const off = answer("bad-index", undefined, "This pack links to mods on kiln.nexus, which packs can't do here yet. Put the mods' files into the pack instead.");
  const no = packRefusal(off, names, true)!;
  expect(no).toEqual({ kind: "off", mods: [] });
  expect(packRefusalFix(no)).toEqual({ label: "Put their files in the pack", link: null });
  // a pack that links to nothing, and every other bad index, keep the site's own message
  expect(packRefusal(off, names, false)).toBeNull();
  expect(packRefusal(answer("bad-index", undefined, "The pack index has no name."), names, true)).toBeNull();
});

test("any other error is left as it is", () => {
  expect(packRefusal(answer("too-large"), names, true)).toBeNull();
  expect(packRefusal(answer("pack-choice", []), names, true)).toBeNull();
  expect(packRefusal({ code: "io", message: "no disk" }, names, true)).toBeNull();
});
