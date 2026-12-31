// Pure multi-place helpers for InstallWindow (src/modInstall/site/installMulti.ts).
import { describe, expect, test } from "bun:test";
import type { View } from "../src/modInstall/site/install";
import { classifyView, labelPlaces, orderInstallTargets, viewStillMatches } from "../src/modInstall/site/installMulti";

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
