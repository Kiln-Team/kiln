// Which link the install window of a kiln.nexus mod shows (src/modInstall/site/install.ts).
import { beforeEach, expect, test } from "bun:test";
import { AGAIN_MS, newestOf, useInstallStore } from "../src/modInstall/site/install";

const A = "kiln://crucible/mod/night-lamp", B = "kiln://crucible/mod/tall-pines", C = "kiln://crucible/mod/red-roofs";
const now = () => useInstallStore.getState();

beforeEach(() => useInstallStore.setState({ link: null, seq: 0, busy: false, queue: [], heard: {}, forKiln: null }));

test("the same link again soon, or while its window is open, opens nothing new", () => {
  now().arrive(A, 1000);
  expect([now().link, now().seq]).toEqual([A, 1]);
  now().arrive(A, 1000 + AGAIN_MS * 3);
  expect(now().seq).toBe(1);
  now().done();
  // a click after that is a new one: only the clicks that opened a window count
  now().arrive(A, 1000 + AGAIN_MS * 3 + 1);
  expect([now().link, now().seq]).toEqual([A, 3]);
});

test("a click too many right after the window was closed does not bring it back", () => {
  now().arrive(A, 1000);
  now().done();
  now().arrive(A, 1000 + AGAIN_MS - 1);
  expect(now().link).toBeNull();
  now().arrive(A, 1000 + AGAIN_MS);
  expect(now().link).toBe(A);
});

test("a second link takes over an open window", () => {
  now().arrive(A, 0);
  now().arrive(B, 1);
  expect([now().link, now().seq, now().queue]).toEqual([B, 2, []]);
});

test("while the window installs, a newer link waits its turn", () => {
  now().arrive(A, 0);
  now().setBusy(true);
  now().arrive(B, 1);
  now().arrive(C, 2);
  now().arrive(B, 2 + AGAIN_MS);
  expect([now().link, now().queue]).toEqual([A, [C, B]]);
  now().done();
  expect([now().link, now().busy, now().queue]).toEqual([C, false, [B]]);
  now().done();
  now().done();
  expect(now().link).toBeNull();
});

test("a window closed while it installs leaves the next link free to take over", () => {
  now().arrive(A, 0);
  now().setBusy(true);
  now().done();
  now().arrive(B, 1);
  now().arrive(C, 2);
  expect([now().link, now().queue]).toEqual([C, []]);
});

test("a link that waits for Kiln leaves its window, and a new link ends the wait", () => {
  now().arrive(A, 0);
  const target = { kind: "profile" as const, id: "target" };
  const older = { newest: "2.0", stay: true };
  now().waitForKiln(A, null, target, older);
  expect(now().link).toBeNull();
  expect(now().forKiln).toMatchObject({ link: A, had: null, target, older });
  now().open(A);
  expect([now().link, now().forKiln]).toEqual([A, null]);
});

test("the newest version of a link is the link without its version", () => {
  expect(newestOf(`${A}/mv_0123456789abcdef`)).toBe(A);
  expect(newestOf(A)).toBe(A);
});
