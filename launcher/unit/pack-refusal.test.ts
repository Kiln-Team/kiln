// What Pack Studio, the Share window and a server's players' pack make of the site's "no" (PackStudio.tsx): each answer
// of the site, the reason said for each mod, and the one button where there is one.
import { expect, test } from "bun:test";
import type { KilnError } from "../src/api/commands";
import { fixedLinks, notLinks, packRefusal, packRefusalFix } from "../src/modInstall";

const names = { "kiln/lamps": "Lamps", "kiln/bear": "Bear" };
const answer = (error: string, mods?: unknown[], message = "no"): KilnError =>
  ({ code: "invalid_argument", message, detail: { status: 422, service: { error, message, mods } } });
const mod = (id: string, reason: string, more: Record<string, unknown> = {}) => ({ kind: "kiln", id, reason, ...more });
const page = { where: "mod", page: "https://kiln.nexus/mods/x" };

test("a linked mod that can't be had is named with why, and its file goes in instead where it may", () => {
  const no = packRefusal(answer("pack-link", [mod("lamps", "withdrawn"), mod("bear", "pulled"), mod("shy", "none"), mod("new-one", "a-reason-of-later")]), names, true)!;
  expect(no.kind).toBe("link");
  expect(no.mods.map((m) => [m.key, m.name, m.why, m.linkable, m.carry])).toEqual([
    ["kiln/lamps", "Lamps", "withdrawn", false, true], ["kiln/bear", "Bear", "pulled", false, false],
    ["kiln/shy", "shy", "none", false, false], ["kiln/new-one", "new-one", "missing", false, true],
  ]);
  const fix = packRefusalFix(no)!;
  expect(fix).toEqual({ label: "Put their files in the pack", to: "carry", mods: ["kiln/lamps", "kiln/new-one"] });
  expect(fixedLinks(["kiln/lamps", "kiln/bear", "kiln/other"], fix)).toEqual(["kiln/bear", "kiln/other"]);
  // taken down, or its author wants it in no pack: the pack can't have it either way
  expect(packRefusalFix(packRefusal(answer("pack-link", [mod("bear", "pulled"), mod("shy", "none")]), names, true)!)).toBeNull();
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
  const fix = packRefusalFix(no)!;
  expect(fix).toEqual({ label: "Link to them instead", to: "link", mods: ["kiln/lamps", "kiln/bear", "kiln/linked-only"] });
  expect(fixedLinks(["kiln/lamps", "kiln/other"], fix)).toEqual(["kiln/lamps", "kiln/other", "kiln/bear", "kiln/linked-only"]);
});

test("a mod already asked to be linked and refused again is not offered twice", () => {
  const no = packRefusal(answer("pack-choice", [mod("lamps", "reference", page), mod("bear", "reference", page)]), names, true, ["kiln/lamps"])!;
  expect(no.mods.map((m) => [m.why, m.linkable])).toEqual([["otherCopy", false], ["carry", true]]);
  expect(packRefusalFix(no)).toEqual({ label: "Link to it instead", to: "link", mods: ["kiln/bear"] });
  const both = packRefusal(answer("pack-choice", [mod("lamps", "reference", page)]), names, true, ["kiln/lamps"])!;
  expect(packRefusalFix(both)).toBeNull();
});

test("one refusal after the other ends: what was refused as a link is not offered as one again", () => {
  const link = packRefusal(answer("pack-link", [mod("lamps", "unpublished")]), names, true, ["kiln/lamps"])!;
  expect(packRefusalFix(link)?.to).toBe("carry");
  const choice = answer("pack-choice", [mod("lamps", "reference", page)]);
  const after = packRefusal(choice, names, false, [], notLinks(link))!;
  expect(after.mods.map((m) => [m.why, m.linkable])).toEqual([["neither", false]]);
  expect(packRefusalFix(after)).toBeNull();
  // the same where the site takes no links at all, whichever mod it is
  const off = packRefusal(answer("bad-index", undefined, "This pack links to mods, which can't be."), names, true)!;
  expect(packRefusalFix(packRefusal(choice, names, false, [], notLinks(off))!)).toBeNull();
  // a try the player starts anew asks afresh
  expect(packRefusalFix(packRefusal(choice, names, false)!)?.to).toBe("link");
});

test("a site that takes no links just now: the files go back in", () => {
  const off = answer("bad-index", undefined, "This pack links to mods on kiln.nexus, which packs can't do here yet. Put the mods' files into the pack instead.");
  const no = packRefusal(off, names, true, ["kiln/lamps", "kiln/bear"])!;
  expect(no).toEqual({ kind: "off", links: 2, mods: [] });
  expect(packRefusalFix(packRefusal(off, names, true, ["kiln/lamps"])!)!.label).toBe("Put its file in the pack");
  const fix = packRefusalFix(no)!;
  expect(fix).toEqual({ label: "Put their files in the pack", to: "carry", mods: [], all: true });
  expect(fixedLinks(["kiln/lamps", "kiln/bear"], fix)).toEqual([]);
  // a pack that links to nothing, and every other bad index, keep the site's own message
  expect(packRefusal(off, names, false)).toBeNull();
  expect(packRefusal(answer("bad-index", undefined, "The pack index has no name."), names, true)).toBeNull();
});

test("any other error is left as it is", () => {
  expect(packRefusal(answer("too-large"), names, true)).toBeNull();
  expect(packRefusal(answer("pack-choice", []), names, true)).toBeNull();
  expect(packRefusal({ code: "io", message: "no disk" }, names, true)).toBeNull();
});

test("a mod the list says to leave out is never offered to be linked, whatever the refusal says", () => {
  const page = "https://kiln.nexus/mods/lamps";
  const no = packRefusal(answer("pack-choice", [mod("lamps", "reference", page), mod("bear", "reference", page)]), names, false, [], [], ["kiln/lamps"])!;
  expect(no.mods.map((m) => [m.key, m.linkable, m.why])).toEqual([["kiln/lamps", false, "none"], ["kiln/bear", true, "carry"]]);
  expect(packRefusalFix(no)).toEqual({ label: "Link to it instead", to: "link", mods: ["kiln/bear"] });
});
