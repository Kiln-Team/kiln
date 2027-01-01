// Pure multi-place helpers for InstallWindow (src/modInstall/site/installMulti.ts).
import { describe, expect, test } from "bun:test";
import type { OptionalFile, View } from "../src/modInstall/site/install";
import { classifyView, filesForAll, filesThatCome, filesThatGo, labelPlaces, orderInstallTargets, viewStillMatches } from "../src/modInstall/site/installMulti";

const baseView = (over: Partial<View> = {}): View => ({
  row: "new",
  also: [],
  parts: [],
  leaves: [],
  stopped: null,
  newOwner: false,
  withdrawn: false,
  downloadBytes: 1_200_000,
  unknownFit: false,
  running: false,
  serverBound: false,
  keepsNone: false,
  ...over,
});

describe("labelPlaces", () => {
  const words = {
    inUse: "In use",
    mods: (count: number) => `${count} ${count === 1 ? "mod" : "mods"}`,
    server: "Server",
  };

  test("unique names stay plain; duplicate profile names show In use and mod count", () => {
    const labeled = labelPlaces([
      { t: { kind: "profile", id: "p1" }, name: "My mods", active: true, modCount: 4 },
      { t: { kind: "profile", id: "p2" }, name: "My mods", active: false, modCount: 1 },
      { t: { kind: "profile", id: "p3" }, name: "Dev", active: false, modCount: 0 },
    ], words);
    expect(labeled.map((p) => [p.hint, p.label])).toEqual([
      ["In use", "My mods (In use)"],
      ["1 mod", "My mods (1 mod)"],
      [null, "Dev"],
    ]);
  });

  test("two non-active profiles with the same name and mod count still differ", () => {
    const labeled = labelPlaces([
      { t: { kind: "profile", id: "a" }, name: "My mods", active: false, modCount: 2 },
      { t: { kind: "profile", id: "b" }, name: "My mods", active: false, modCount: 2 },
    ], words);
    expect(labeled[0].label).not.toBe(labeled[1].label);
    expect(labeled[0].hint).toContain("a");
    expect(labeled[1].hint).toContain("b");
  });

  test("a server with the same name as a profile gets the server label", () => {
    const labeled = labelPlaces([
      { t: { kind: "profile", id: "p1" }, name: "Coop", active: true, modCount: 3 },
      { t: { kind: "server", id: "s1" }, name: "Coop", port: 15636 },
    ], words);
    expect(labeled.map((p) => p.label)).toEqual(["Coop (In use)", "Coop (Server)"]);
  });
});

describe("classifyView and orderInstallTargets", () => {
  test("classifies installable, already-there, and decision-needed rows", () => {
    expect(classifyView(baseView({ row: "new" }))).toBe("install");
    expect(classifyView(baseView({ row: "in-library" }))).toBe("install");
    expect(classifyView(baseView({ row: "older", have: "0.9.0" }))).toBe("install");
    expect(classifyView(baseView({ row: "elsewhere", from: "github" }))).toBe("install");
    expect(classifyView(baseView({ row: "same", key: "kiln/a", from: "github" }))).toBe("install");
    expect(classifyView(baseView({ row: "same", key: "kiln/a" }))).toBe("same");
    for (const row of ["newer", "pack", "no-kiln", "needs-kiln", "older-kiln"] as const) {
      expect(classifyView(baseView({ row }))).toBe("skip");
    }
    // the player's own copy from elsewhere that is newer: no older one goes over it without a look at it alone
    expect(classifyView(baseView({ row: "elsewhere", from: "file", have: "2.0.0", newer: true }))).toBe("skip");
    expect(classifyView(baseView({ row: "new", gameOnly: true }))).toBe("skip");
    expect(classifyView(baseView({ row: "new", stopped: { message: "err", pageUrl: null } }))).toBe("skip");
  });

  test("orders profiles first, then update-path servers, then add-flow servers last", () => {
    const ordered = orderInstallTargets([
      { t: { kind: "server", id: "local" } as const, view: baseView({ update: false }) },
      { t: { kind: "server", id: "remote" } as const, view: baseView({ update: true }) },
      { t: { kind: "profile", id: "p1" } as const, view: baseView() },
    ]);
    expect(ordered.map((x) => `${x.t.kind}/${x.t.id}`)).toEqual(["profile/p1", "server/remote", "server/local"]);
  });
});

describe("viewStillMatches", () => {
  test("allows new -> in-library, running, and downloadBytes changes after an earlier place downloaded", () => {
    const shown = baseView({
      row: "new",
      downloadBytes: 2_400_000,
      running: false,
      also: [{ name: "Moon Core", version: "2.0.0", neededBy: "Night Lamp" }],
    });
    const fresh = baseView({
      row: "in-library",
      downloadBytes: 0,
      running: true,
      also: [{ name: "Moon Core", version: "2.0.0", neededBy: "Night Lamp" }],
    });
    expect(viewStillMatches(shown, fresh)).toBe(true);
  });

  test("rejects material changes: row change other than new->in-library, new question, changed deps or leaves", () => {
    expect(viewStillMatches(baseView({ row: "new" }), baseView({ row: "same", key: "kiln/a" }))).toBe(false);
    expect(viewStillMatches(baseView({ row: "new" }), baseView({ row: "needs-kiln", has: "1.0.0" }))).toBe(false);
    expect(viewStillMatches(baseView({ row: "older", have: "0.9.0" }), baseView({ row: "older", have: "0.8.0" }))).toBe(false);
    expect(viewStillMatches(baseView({ row: "new" }), baseView({ row: "in-library", newOwner: true }))).toBe(false);
    expect(viewStillMatches(baseView({ row: "new" }), baseView({ row: "in-library", withdrawn: true }))).toBe(false);
    expect(viewStillMatches(baseView({ row: "new" }), baseView({ row: "in-library", leaves: ["Old"] }))).toBe(false);
    expect(viewStillMatches(
      baseView({ row: "new", also: [{ name: "Moon Core", version: "2.0.0", neededBy: "Night Lamp" }] }),
      baseView({ row: "in-library", also: [{ name: "Moon Core", version: "2.1.0", neededBy: "Night Lamp" }] }),
    )).toBe(false);
  });
});

describe("optional files of several places", () => {
  const file = (id: string, over: Partial<OptionalFile> = {}): OptionalFile =>
    ({ id, title: id, about: null, size: 1, mods: [`kiln/${id}`], have: false, ticked: false, needs: [], instead: [], cannot: null, ...over });
  const has = (id: string) => file(id, { have: true, ticked: true });
  const same = (optional: OptionalFile[], over: Partial<View> = {}) => baseView({ row: "same", key: "kiln/a", nothing: true, optional, ...over });

  test("a place with the version has something to do only when its files are to change", () => {
    expect(classifyView(same([has("a")]))).toBe("same");
    expect(classifyView(same([file("a", { ticked: true })], { nothing: false }))).toBe("install");
    expect(filesThatCome(same([has("a"), file("b", { ticked: true })])).map((f) => f.id)).toEqual(["b"]);
    expect(filesThatGo(same([has("a"), file("b", { have: true })])).map((f) => f.id)).toEqual(["b"]);
  });

  test("one list for all: each file once, ticked where any place has it, and those that differ are named", () => {
    const { files, differ } = filesForAll([baseView({ optional: [file("a"), file("b"), file("c")] }), same([has("a"), file("b"), has("c")])]);
    expect(files.map((f) => [f.id, f.ticked, f.have])).toEqual([["a", true, false], ["b", false, false], ["c", true, false]]);
    expect(differ).toEqual(["a", "c"]);
    expect(filesForAll([same([has("a")]), same([has("a")])]).differ).toEqual([]);
  });

  test("a place that is only linked, or decided on its own, says nothing about the list", () => {
    const linked = same([has("a")], { from: "github" });
    expect(filesForAll([baseView({ optional: [file("a")] }), linked, baseView({ row: "newer", have: "2.0.0", optional: [has("a")] })])).toEqual({ files: [file("a")], differ: [] });
    // one that is stopped just now, by a file that needs a newer Kiln for one, still counts: its tick can be taken away
    expect(filesForAll([baseView({ stopped: { message: "no" }, optional: [has("a")] })]).files.map((f) => f.ticked)).toEqual([true]);
  });

  test("a file that only one place can't have can be ticked for the others", () => {
    const cannot = { row: "needs-kiln" } as unknown as OptionalFile["cannot"];
    expect(filesForAll([baseView({ optional: [file("a", { cannot })] }), baseView({ optional: [file("a")] })]).files[0].cannot).toBeNull();
    expect(filesForAll([baseView({ optional: [file("a", { cannot })] })]).files[0].cannot).toEqual(cannot);
  });

  test("a place whose optional files are others now is not what the player saw", () => {
    const shown = same([has("a"), file("b", { ticked: true })], { nothing: false });
    expect(viewStillMatches(shown, structuredClone(shown))).toBe(true);
    expect(viewStillMatches(shown, same([file("a", { ticked: true }), file("b", { ticked: true })], { nothing: false }))).toBe(false);
    expect(viewStillMatches(shown, same([has("a"), has("b")]))).toBe(false);
    expect(viewStillMatches(shown, same([has("a")], { nothing: false }))).toBe(false);
  });
});
