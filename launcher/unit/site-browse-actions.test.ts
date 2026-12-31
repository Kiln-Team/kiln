import { expect, test } from "bun:test";
import type { StudioSummary } from "../src/api/commands";
import type { Mark } from "../src/modInstall/site/browse/api";
import { currentProfile, destinationAction, hasCopy, isCurrent, packDestinations } from "../src/modInstall/site/browse/detail";
import { takesMods, type Place, type Places } from "../src/modInstall/site/browse/state";
import { useInstallStore } from "../src/modInstall/site/install";

const profile = (id: string): Place => ({ name: id, target: { kind: "profile", id } });
const server: Place = { name: "Lab", target: { kind: "server", id: "playing" } };
const places: Places = { now: server, gameId: "client", profiles: [profile("other"), profile("playing")], servers: [server], loading: false, active: "playing" };

test("the game's current profile is independent of Browse and never guessed from the first profile or a server id", () => {
  const current = currentProfile(places);
  expect(current).toEqual(profile("playing"));
  expect(isCurrent(places.now, "playing")).toBe(false);
  expect(isCurrent(profile("other"), "playing")).toBe(false);
  expect(isCurrent(profile("playing"), "playing")).toBe(true);
  expect(currentProfile({ ...places, gameId: null })).toBeNull();
  expect(currentProfile({ ...places, active: null })).toBeNull();
  expect(currentProfile({ ...places, active: "gone" })).toBeNull();
});

test("only copies present at the destination count as installed, regardless of source or enabled state", () => {
  expect(hasCopy(undefined)).toBe(false);
  for (const have of ["none", "library", "elsewhere", "installed"] as const) {
    for (const on of [true, false]) {
      expect(hasCopy({ have, on } as Mark)).toBe(have === "installed" || have === "elsewhere");
    }
  }
});

test("pack choices use the source's actual profile and exclude orphaned sources", () => {
  const source = (id: string, profile: string): StudioSummary => ({ id, profile, name: "Pack", mods: 0, version: "1.0", updated: "" });
  const choices = packDestinations([source("a", "other"), source("b", "missing"), source("c", "other")], [{ id: "other", name: "Other" }]);
  expect(choices.map((d) => [d.pack?.id, d.target])).toEqual([["a", profile("other").target], ["c", profile("other").target]]);
});

test("a library copy is addable, an existing or waiting copy cannot be added twice, updates require a separate choice", () => {
  const mark = (have: Mark["have"], more: Partial<Mark> = {}) => ({ have, on: true, ...more } as Mark);
  for (const have of ["none", "library", "elsewhere"] as const) expect(destinationAction(mark(have))).toBe("add");
  expect(destinationAction(undefined)).toBeNull();
  expect(destinationAction(mark("none", { waiting: true }))).toBeNull();
  expect(destinationAction(mark("installed", { on: false, checked: false }))).toBeNull();
  expect(destinationAction(mark("installed", { waiting: true, update: true }))).toBeNull();
  expect(destinationAction(mark("installed", { update: true }))).toBe("update");
  expect(destinationAction(mark("installed", { update: true }), "mv_current")).toBeNull();
});

test("control panels and missing local folders cannot receive mods", () => {
  const eligible = (s: Partial<Parameters<typeof takesMods>[0]>) => takesMods(s as Parameters<typeof takesMods>[0]);
  expect(eligible({ kind: "remote", runner: "control" })).toBe(false);
  expect(eligible({ kind: "local", dir: null })).toBe(false);
  expect(eligible({ kind: "local", dir: "/lab" })).toBe(true);
  expect(eligible({ kind: "remote", runner: "rented" })).toBe(true);
});

test("a destination stays fixed when the user asks for the newest version or updates Kiln, and does not leak to a new link", () => {
  const store = useInstallStore.getState;
  store().open("link", server.target, null, server);
  store().open("newest");
  expect(store().fixed).toEqual(server);
  store().waitForKiln("newest", null, server.target, null);
  expect(store().forKiln?.fixed).toEqual(server);
  expect(store().fixed).toBeNull();
  store().arrive("another");
  expect(store().at).toBeNull();
  expect(store().fixed).toBeNull();
  store().done();
});
