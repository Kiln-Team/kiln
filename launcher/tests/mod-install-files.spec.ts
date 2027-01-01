// The optional files of a mod of kiln.nexus in its install window (browser mock: src/modInstall/site/installMock.ts): what
// stands beside each, what a tick takes along, one install and one Undo for all of it, adding and taking one away later, a
// server, several places at once with one list for all of them, and the Deck with a controller.
import { mkdirSync } from "node:fs";
import { join } from "node:path";
import { expect, test, type Page } from "@playwright/test";

/** Where the pictures of several places go (the others only when a folder is named). */
const SHOTS = process.env.SHOTS_DIR || join(import.meta.dirname, "..", "..", ".out", "launcher", "mod-install-files");

type Case = Record<string, unknown>;
interface Call { command: string; args: Record<string, unknown> }
interface W {
  __kilnInstallSeed: unknown;
  __kilnInstallMock: { calls: () => Call[]; downloads: () => Record<string, number>; link: (l: string) => void };
  __kilnMock: { emit: (n: string, v: unknown) => void; serverMods: { put: (mods: unknown[]) => void; list: (server: string) => { id: string }[] } };
}

const LINK = "kiln://crucible/mod/night-lamp";
const file = (id: string, title: string, more: Case = {}) => ({ id, title, size: 2_000_000, mods: [`kiln/lamp-${id}`], ...more });
const FILES = [
  file("chimes", "Wind chimes", { about: "Glass chimes for the porch." }),
  file("songs", "Night songs", { needs: ["chimes"] }),
  file("shades", "Lamp shades", { size: 5_000_000, also: [{ name: "Cloth Core", version: "4.2.0", neededBy: "Lamp shades" }] }),
  file("moths", "Moths", { instead: [{ name: "Moths", version: "0.8.0", from: "file" }] }),
  file("oil", "Lamp oil", { cannot: { row: "needs-kiln" } }),
];

interface Open { files?: Case[]; more?: Case; deck?: boolean; look?: "new" | "classic"; start?: string[]; site?: Case }
async function open(page: Page, { files = FILES, more = {}, deck = false, look = "new", start = [LINK], site }: Open = {}) {
  await page.addInitScript((s) => { (window as unknown as W).__kilnInstallSeed = s; }, { site, links: { start, cases: { [LINK]: { files, ...more } } } });
  await page.goto(`/?look=${look}${deck ? "&deck=steamdeck" : ""}#/`);
  if (!deck) await page.locator(".k-splash").waitFor({ state: "detached" });
}
const frame = (page: Page) => page.getByRole("dialog").filter({ has: page.getByTestId("install-window") });
const inside = (page: Page, testid: string) => frame(page).getByTestId(testid);
const line = (page: Page, title: string) => inside(page, "mi-file").filter({ has: page.locator(".k-mi-file-title", { hasText: title }) });
const box = (page: Page, title: string) => line(page, title).getByRole("checkbox");
const ticked = (page: Page) => inside(page, "mi-file").evaluateAll((all) => all.filter((l) => l.querySelector("input")!.checked).map((l) => l.querySelector(".k-mi-file-title")!.textContent));
const toast = (page: Page, text: string) => page.locator(".k-toast").filter({ hasText: text });
const calls = async (page: Page, command: string) =>
  (await page.evaluate(() => (window as unknown as W).__kilnInstallMock.calls())).filter((c) => c.command === command);
const arrive = (page: Page) => page.evaluate((x) => (window as unknown as W).__kilnInstallMock.link(x), LINK);
const kilnMods = (page: Page, profile = "ember-run") => page.evaluate(async (p) => {
  const api = (await import("/src/api/commands.ts")) as unknown as { profileGet: (p: string) => Promise<{ mods: Record<string, { id: string }[]> }> };
  return (await api.profileGet(p)).mods.kiln.map((m) => m.id);
}, profile);
/** The mods of the lamp's in the profile. */
const lamps = async (page: Page, profile?: string) => (await kilnMods(page, profile)).filter((id) => id.includes("lamp-") || id === "night-lamp").sort();
const list = (page: Page) => page.locator(".k-hero, .k-d6-load");
const menu = async (page: Page, item: string | RegExp) => {
  await list(page).getByRole("list", { name: "Mods" }).getByRole("listitem").filter({ has: page.getByText("night-lamp", { exact: true }).or(page.getByText("Night Lamp", { exact: true })) }).first()
    .getByRole("button", { name: /^More for / }).click();
  await page.getByRole("menuitem", { name: item }).click();
};
const history = async (page: Page) => {
  await list(page).locator("button.k-mods-more").click();
  await page.getByRole("menuitem", { name: "What changed" }).click();
  return page.getByTestId("history-entry");
};

for (const look of ["new", "classic"] as const) {
  test(`every optional file says what it is and what a tick does, and none is ticked (${look} look)`, async ({ page }) => {
    await open(page, { look, more: { view: { byHand: true } } });
    await expect(inside(page, "mi-file")).toHaveCount(5);
    expect(await ticked(page)).toEqual([]);
    await expect(inside(page, "mi-optional")).toContainText("Optional files");
    await expect(line(page, "Wind chimes")).toContainText("Glass chimes for the porch.");
    await expect(line(page, "Lamp shades")).toContainText(/4\.8 MB|5 MB|5\.0 MB/);
    await expect(line(page, "Night songs")).toContainText("Needs Wind chimes");
    await expect(line(page, "Moths")).toContainText("Replaces Moths 0.8.0 from a file.");
    await expect(line(page, "Lamp oil")).toContainText("Needs a newer Kiln.");
    await expect(box(page, "Lamp oil")).toBeDisabled();
    await expect(inside(page, "mi-by-hand")).toContainText("The mod's page has more files, to download by hand.");

    // a file takes along the one it needs, and goes with it
    const size = await inside(page, "mi-size").textContent();
    await box(page, "Night songs").focus();
    await page.keyboard.press("Space");
    expect(await ticked(page)).toEqual(["Wind chimes", "Night songs"]);
    await expect(inside(page, "mi-size")).not.toHaveText(size!);
    await expect(inside(page, "mi-size")).toContainText(/\d/);
    await line(page, "Wind chimes").click();
    expect(await ticked(page)).toEqual([]);
    await expect(inside(page, "mi-size")).toHaveText(size!);

    // what one needs from elsewhere is named like the main mod's needs
    await line(page, "Lamp shades").click();
    await expect(inside(page, "mi-also")).toContainText("Cloth Core 4.2.0 · needed by Lamp shades");
  });
}

test("the mod and what is ticked go in as one, and one Undo takes all of it back", async ({ page }) => {
  await open(page);
  await line(page, "Night songs").click();
  await line(page, "Moths").click();
  await inside(page, "mi-go").click();
  await expect(frame(page)).toHaveCount(0);
  expect(await lamps(page)).toEqual(["lamp-chimes", "lamp-moths", "lamp-songs", "night-lamp"]);
  expect(await calls(page, "mod_install_start")).toHaveLength(1);
  await toast(page, "Night Lamp installed").getByRole("button", { name: "Undo" }).click();
  await expect.poll(() => lamps(page)).toEqual([]);
});

test("two ticks in a row install both, however slow the first answer is", async ({ page }) => {
  await open(page, { more: { viewMs: [0, 900, 0] } });
  await line(page, "Wind chimes").click();
  await line(page, "Lamp shades").click();
  await inside(page, "mi-go").click();
  await expect(frame(page)).toHaveCount(0);
  expect(await lamps(page)).toEqual(["lamp-chimes", "lamp-shades", "night-lamp"]);
});

test("later a file is added and taken away from the mod's entry, without the mod itself", async ({ page }) => {
  await open(page, { site: { optional: [{ mods: ["kiln/night-lamp", "kiln/lamp-chimes"], link: LINK }] } });
  await inside(page, "mi-go").click();
  await expect(frame(page)).toHaveCount(0);
  await menu(page, "Optional files…");
  await expect(inside(page, "mi-row")).toContainText("You have this version.");
  // nothing is changed yet: nothing to save
  await expect(inside(page, "mi-go")).toHaveCount(0);
  await line(page, "Wind chimes").click();
  await expect(inside(page, "mi-go")).toHaveText("Save");
  await line(page, "Wind chimes").click();
  await expect(inside(page, "mi-go")).toHaveCount(0);
  await line(page, "Wind chimes").click();
  await inside(page, "mi-go").click();
  await expect(frame(page)).toHaveCount(0);
  await expect(toast(page, "Optional files of Night Lamp changed")).toBeVisible();
  expect(await lamps(page)).toEqual(["lamp-chimes", "night-lamp"]);

  await menu(page, "Optional files…");
  await expect(box(page, "Wind chimes")).toBeChecked();
  await line(page, "Wind chimes").click();
  await inside(page, "mi-go").click();
  await expect(frame(page)).toHaveCount(0);
  expect(await lamps(page)).toEqual(["night-lamp"]);

  const entries = await history(page);
  await expect(entries).toHaveCount(3);
  await expect(entries.first()).toContainText("Wind chimes removed");
  await entries.first().getByRole("button", { name: "Undo: Wind chimes" }).click();
  await expect.poll(() => lamps(page)).toEqual(["lamp-chimes", "night-lamp"]);
});

test("what the site says of them could not be had: the mod alone can go in", async ({ page }) => {
  await open(page, { files: undefined, more: { files: undefined, view: { unknownFiles: true } } });
  await expect(inside(page, "mi-files-unknown")).toHaveText("Couldn't check the optional files just now.");
  await expect(inside(page, "mi-optional")).toHaveCount(0);
  await expect(inside(page, "mi-go")).toHaveText("Install");
});

test("on a running server they come and go at its next restart, and What changed names them", async ({ page }) => {
  await open(page, { start: [], more: { views: { "server/lab": { update: true, running: true } } } });
  const has = (id: string, name: string) => ({ id, name, version: "1.0.0", folder: id, enabled: true, source: { kind: "kiln", id, version: "1.0.0", hash: "1".repeat(64) }, clients: "none", state: null, kind: "kiln" });
  await page.evaluate((mods) => (window as unknown as W).__kilnMock.serverMods.put(mods), [has("night-lamp", "Night Lamp"), has("lamp-chimes", "Wind chimes")]);
  await arrive(page);
  await inside(page, "mi-into-server-lab").click();
  await inside(page, "mi-into-profile-ember-run").click();
  await expect(box(page, "Wind chimes")).toBeChecked();
  await expect(box(page, "Moths")).not.toBeChecked();
  await line(page, "Wind chimes").click();
  await line(page, "Moths").click();
  await inside(page, "mi-go").click();
  await expect(frame(page)).toHaveCount(0);
  await expect(toast(page, "Ready. Live at the next restart.")).toBeVisible();
  await page.evaluate(() => { location.hash = "#/servers/lab/mods"; });
  await page.getByTestId("what-changed").click();
  const entry = page.getByTestId("history-entry").first();
  await expect(entry).toContainText("Wind chimes removed");
  await expect(entry).not.toContainText("No longer part of it");
  await expect(entry).toContainText(/lamp-moths|Moths/);
});

// ---------------------------------------------------------------- several places

/** What the profile has of the lamp's, instead of what it had. */
const holds = (page: Page, profile: string, ids: string[]) => page.evaluate(async ([p, mods]) => {
  const api = (await import("/src/api/commands.ts")) as unknown as {
    profileGet: (p: string) => Promise<{ mods: Record<string, Record<string, unknown>[]> }>; profileSave: (p: unknown) => Promise<unknown>;
  };
  const was = await api.profileGet(p);
  const kiln = [...was.mods.kiln.filter((m) => !String(m.id).includes("lamp")), ...mods.map((id) => ({ id, version: "1.0.0", hash: "2".repeat(64), enabled: true }))];
  await api.profileSave({ ...was, mods: { ...was.mods, kiln } });
}, [profile, ids] as const);
const downloads = (page: Page) => page.evaluate(() => (window as unknown as W).__kilnInstallMock.downloads());
const place = (page: Page, id: string) => inside(page, `mi-place-profile-${id}`);
/** Ember run, where the mod is new, and Vanilla plus, which has it with these files. */
async function both(page: Page, has: string[], more: Case = {}, also: Open = {}) {
  await open(page, { start: [], more, ...also });
  await holds(page, "vanilla-plus", has);
  await arrive(page);
  await expect(inside(page, "mi-file")).toHaveCount(5, { timeout: 15_000 });
  // (on the Deck a press right after the window filled does nothing)
  if (also.deck) await page.waitForTimeout(550);
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await expect(place(page, "vanilla-plus")).toHaveAttribute("data-row", has.includes("night-lamp") ? "same" : "new");
}

test("several places: each keeps the files it has until a tick is changed, and one line says where they differ", async ({ page }) => {
  await both(page, ["night-lamp", "lamp-chimes", "lamp-moths"]);
  await expect(inside(page, "mi-files-differ")).toHaveText("Not in every place: Wind chimes, Moths. Each place keeps the files it has until you change a tick. Then the ticks count for all of them.");
  expect(await box(page, "Wind chimes").evaluate((e: HTMLInputElement) => [e.checked, e.indeterminate])).toEqual([false, true]);
  await expect(place(page, "vanilla-plus")).toContainText("Already there");
  await expect(inside(page, "mi-go")).toHaveText("Install in 1 place");
  await inside(page, "mi-go").click();
  await expect(inside(page, "mi-summary-already")).toContainText("Vanilla plus");
  expect(await lamps(page)).toEqual(["night-lamp"]);
  expect(await lamps(page, "vanilla-plus")).toEqual(["lamp-chimes", "lamp-moths", "night-lamp"]);
  expect((await calls(page, "mod_install_view")).filter((c) => c.args.optional)).toEqual([]);
});

test("the ticks hold for every place: one download, a place with the version gets what it lacks, and each has its own Undo", async ({ page }) => {
  await both(page, ["night-lamp", "lamp-moths"]);
  await expect(inside(page, "mi-files-differ")).toContainText("Moths");
  await line(page, "Night songs").click();
  // from here on the ticks on screen are what every place gets
  expect(await ticked(page)).toEqual(["Wind chimes", "Night songs", "Moths"]);
  await expect(inside(page, "mi-files-differ")).toHaveCount(0);
  await expect(place(page, "vanilla-plus")).toContainText("You have this version. · Also installs: Wind chimes, Night songs");
  await expect(inside(page, "mi-go")).toHaveText("Install in 2 places");
  await line(page, "Moths").click();
  await expect(place(page, "vanilla-plus")).toContainText("Takes out: Moths");
  await expect(place(page, "ember-run")).not.toContainText("Takes out");
  await inside(page, "mi-go").click();

  await expect(inside(page, "mi-summary-done")).toContainText("Installed in 2 places", { timeout: 15_000 });
  await expect(inside(page, "mi-result-profile-vanilla-plus")).toContainText("Optional files of Night Lamp changed");
  for (const p of ["ember-run", "vanilla-plus"]) expect(await lamps(page, p)).toEqual(["lamp-chimes", "lamp-songs", "night-lamp"]);
  expect(await downloads(page)).toEqual({ "kiln/night-lamp@1.0.0": 1, "kiln/lamp-chimes@1.0.0": 1, "kiln/lamp-songs@1.0.0": 1 });

  await inside(page, "mi-undo-profile-vanilla-plus").click();
  await expect.poll(() => lamps(page, "vanilla-plus")).toEqual(["lamp-moths", "night-lamp"]);
  expect(await lamps(page)).toEqual(["lamp-chimes", "lamp-songs", "night-lamp"]);
  await inside(page, "mi-undo-profile-ember-run").click();
  await expect.poll(() => lamps(page)).toEqual([]);
});

test("a press on a file that only some places have brings it to all of them", async ({ page }) => {
  await both(page, ["night-lamp", "lamp-chimes"]);
  await line(page, "Wind chimes").click();
  await expect(box(page, "Wind chimes")).toBeChecked();
  await expect(place(page, "vanilla-plus")).toContainText("Already there");
  await inside(page, "mi-go").click();
  await expect(inside(page, "mi-summary-done")).toBeVisible({ timeout: 15_000 });
  expect(await lamps(page)).toEqual(["lamp-chimes", "night-lamp"]);
});

test("a place alone that was not picked with the ticks starts with its own files", async ({ page }) => {
  await both(page, ["night-lamp", "lamp-moths"]);
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await line(page, "Wind chimes").click();
  await inside(page, "mi-into-profile-vanilla-plus").click();
  expect(await ticked(page)).toEqual(["Wind chimes"]);
  await expect(place(page, "vanilla-plus")).toContainText("Takes out: Moths");
  await inside(page, "mi-into-profile-ember-run").click();
  await expect(box(page, "Moths")).toBeChecked();
  expect(await ticked(page)).toEqual(["Moths"]);
  await expect(inside(page, "mi-go")).toHaveCount(0);
});

test("Replace takes part as it is: its copy is linked and its optional files stay, the other place gets the ticked ones", async ({ page }) => {
  await open(page, { more: { views: { "profile/ember-run": { row: "same", key: "kiln/night-lamp", from: "github" } } } });
  await expect(inside(page, "mi-go")).toHaveText("Replace");
  await expect(inside(page, "mi-file")).toHaveCount(0);
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await line(page, "Wind chimes").click();
  await expect(place(page, "ember-run")).toContainText("Its optional files stay as they are.");
  await expect(place(page, "vanilla-plus")).not.toContainText("Its optional files stay as they are.");
  await expect(inside(page, "mi-go")).toHaveText("Install in 2 places");
  await inside(page, "mi-go").click();
  await expect(inside(page, "mi-summary-done")).toContainText("Installed in 2 places", { timeout: 15_000 });
  await expect(inside(page, "mi-summary-failed")).toHaveCount(0);
  expect(await lamps(page)).toEqual([]);
  expect(await lamps(page, "vanilla-plus")).toEqual(["lamp-chimes", "night-lamp"]);
});

test("a place whose optional files changed meanwhile is left as it is, and Look again keeps the ticks", async ({ page }) => {
  await both(page, ["night-lamp", "lamp-moths"], { installMs: 1500 });
  await line(page, "Wind chimes").click();
  await expect(inside(page, "mi-go")).toHaveText("Install in 2 places");
  await inside(page, "mi-go").click();
  await expect.poll(async () => (await calls(page, "mod_install_start")).length).toBe(1);
  await holds(page, "vanilla-plus", ["night-lamp"]);
  await expect(inside(page, "mi-summary-failed")).toContainText("Something changed here", { timeout: 15_000 });
  expect(await lamps(page, "vanilla-plus")).toEqual(["night-lamp"]);
  expect(await lamps(page)).toEqual(["lamp-chimes", "lamp-moths", "night-lamp"]);
  await inside(page, "mi-look-again-profile-vanilla-plus").click();
  await expect(inside(page, "mi-row")).toHaveAttribute("data-row", "same");
  expect(await ticked(page)).toEqual(["Wind chimes", "Moths"]);
  await inside(page, "mi-go").click();
  await expect(frame(page)).toHaveCount(0, { timeout: 15_000 });
  expect(await lamps(page, "vanilla-plus")).toEqual(["lamp-chimes", "lamp-moths", "night-lamp"]);
});

test("Cancel, Try again and closing the window keep the ticks, and the progress names the optional files", async ({ page }) => {
  await both(page, [], { transfer: { chunks: 4, chunkMs: 300, placeMs: 300 }, failByTarget: { "profile/vanilla-plus": { start: 1 } } });
  await line(page, "Wind chimes").click();
  await line(page, "Lamp shades").click();
  await inside(page, "mi-go").click();
  await expect(inside(page, "mi-act-item")).toContainText("2 of 3");
  await expect(inside(page, "mi-act-item")).toContainText("Wind chimes");
  await page.evaluate(async () => {
    const api = (await import("/src/api/commands.ts")) as unknown as { taskList: () => Promise<{ id: string; kind: string; state: string }[]>; taskCancel: (id: string) => Promise<void> };
    await api.taskCancel((await api.taskList()).find((x) => x.kind === "mod_install" && x.state === "running")!.id);
  });
  await expect(inside(page, "mi-summary-skipped")).toBeVisible({ timeout: 15_000 });
  for (const p of ["ember-run", "vanilla-plus"]) expect(await lamps(page, p)).toEqual([]);

  await inside(page, "mi-retry-profile-ember-run").click();
  await expect(inside(page, "mi-act-item")).toContainText("3 of 3", { timeout: 15_000 });
  await expect(inside(page, "mi-act-item")).toContainText("Lamp shades");
  await expect(inside(page, "mi-result-profile-ember-run")).toContainText("Installed", { timeout: 15_000 });
  expect(await lamps(page)).toEqual(["lamp-chimes", "lamp-shades", "night-lamp"]);
  // (the first try for this one finds no network)
  await inside(page, "mi-retry-profile-vanilla-plus").click();
  await expect(inside(page, "mi-summary-failed")).toContainText("kiln.nexus can't be reached.");
  await inside(page, "mi-retry-profile-vanilla-plus").click();
  await inside(page, "mi-close").click();
  await expect(frame(page)).toHaveCount(0);
  await expect.poll(() => lamps(page, "vanilla-plus"), { timeout: 15_000 }).toEqual(["lamp-chimes", "lamp-shades", "night-lamp"]);
});

test("a profile and a server of this PC get the same files", async ({ page }) => {
  await open(page);
  await expect(inside(page, "mi-file")).toHaveCount(5);
  await inside(page, "mi-into-server-lab").click();
  await line(page, "Wind chimes").click();
  await expect(inside(page, "mi-go")).toHaveText("Install in 2 places");
  await inside(page, "mi-go").click();
  await expect(inside(page, "mi-summary")).toBeVisible({ timeout: 15_000 });
  await expect(inside(page, "mi-summary-done")).toContainText("Installed in 2 places");
  expect(await lamps(page)).toEqual(["lamp-chimes", "night-lamp"]);
  const on = await page.evaluate(() => (window as unknown as W).__kilnMock.serverMods.list("lab").map((m) => m.id));
  expect(on).toEqual(expect.arrayContaining(["night-lamp", "lamp-chimes"]));
});

test("picture: several places with ticked files", async ({ page }) => {
  await page.setViewportSize({ width: 1280, height: 960 });
  await both(page, ["night-lamp", "lamp-moths"]);
  await line(page, "Night songs").click();
  await expect(inside(page, "mi-go")).toHaveText("Install in 2 places");
  await expect(inside(page, "mi-go")).toBeEnabled();
  mkdirSync(SHOTS, { recursive: true });
  await inside(page, "mi-places").scrollIntoViewIfNeeded();
  await page.waitForTimeout(450);
  await page.screenshot({ path: join(SHOTS, "places-files-desktop.png") });
});

test.describe("Deck", () => {
  test.use({ viewport: { width: 1280, height: 800 } });

  const emit = (page: Page, event: Record<string, unknown>) =>
    page.evaluate((e) => (window as unknown as W).__kilnMock.emit("kiln://gamepad", { ...e, device: "event9" }), event);
  async function pad(page: Page, button: string) {
    if (button === "a") await page.waitForTimeout(500);
    await emit(page, { kind: "button", button, pressed: true, repeat: false });
    await emit(page, { kind: "button", button, pressed: false, repeat: false });
    await page.waitForTimeout(80);
  }
  const on = (page: Page) => page.evaluate(() => {
    const el = document.activeElement as HTMLElement | null;
    return el?.closest("[data-testid='mi-file']")?.querySelector(".k-mi-file-title")?.textContent ?? el?.dataset.testid ?? el?.dataset.deckId ?? null;
  });
  async function seek(page: Page, what: string, way: "down" | "up" = "down") {
    for (let i = 0; i < 14 && (await on(page)) !== what; i++) {
      const was = await on(page);
      await pad(page, way);
      if ((await on(page)) === was) await pad(page, "right");
    }
    expect(await on(page)).toBe(what);
  }

  test("a controller ticks a file and installs it with the mod", async ({ page }) => {
    await open(page, { deck: true });
    await expect(inside(page, "mi-file")).toHaveCount(5, { timeout: 15_000 });
    await seek(page, "Night songs");
    await pad(page, "a");
    expect(await ticked(page)).toEqual(["Wind chimes", "Night songs"]);
    await seek(page, "mi-go");
    await pad(page, "a");
    await expect(frame(page)).toHaveCount(0);
    expect(await lamps(page)).toEqual(["lamp-chimes", "lamp-songs", "night-lamp"]);
  });

  test("a controller ticks a file for two places, and both get it", async ({ page }) => {
    await both(page, ["night-lamp", "lamp-moths"], {}, { deck: true });
    await expect(inside(page, "mi-files-differ")).toContainText("Moths");
    // (from a place further right too the list is on the way down)
    await seek(page, "mi-into-profile-vanilla-plus", "up");
    await pad(page, "down");
    expect(await on(page)).toBe("Wind chimes");
    await seek(page, "Night songs");
    await pad(page, "a");
    expect(await ticked(page)).toEqual(["Wind chimes", "Night songs", "Moths"]);
    // (the answer for the tick is no reason to lose the place)
    await expect(inside(page, "mi-go")).toHaveText("Install in 2 places");
    expect(await on(page)).toBe("Night songs");
    mkdirSync(SHOTS, { recursive: true });
    await page.waitForTimeout(450);
    await page.screenshot({ path: join(SHOTS, "places-files-deck.png") });
    await seek(page, "mi-go");
    await pad(page, "a");
    await expect(inside(page, "mi-summary-done")).toContainText("Installed in 2 places", { timeout: 15_000 });
    for (const p of ["ember-run", "vanilla-plus"]) expect(await lamps(page, p)).toEqual(["lamp-chimes", "lamp-moths", "lamp-songs", "night-lamp"]);
  });
});

// ---------------------------------------------------------------- every language, and pictures when a folder is named

/** The language, as Settings sets it (as mod-install.spec.ts). */
async function language(page: Page, tag: string) {
  await page.evaluate(async (t) => {
    const api = (await import("/src/api/commands.ts")) as unknown as { appSettingsGet: () => Promise<Record<string, unknown>>; appSettingsSet: (s: unknown) => Promise<unknown> };
    await api.appSettingsSet({ ...(await api.appSettingsGet()), language: t });
    const i18n = (await import("/src/i18n/index.ts")) as unknown as { ensureLanguage: (p: string) => Promise<void>; setLanguage: (p: string) => void };
    await i18n.ensureLanguage(t);
    i18n.setLanguage(t);
    localStorage.setItem("kiln.language", t);
  }, tag);
  await expect.poll(() => page.evaluate(() => document.documentElement.lang)).toBe(tag);
}
const LONG = [...FILES, file("long", "The very long name of a file that says everything about what is in it, twice", { about: "And-one-line-about-it-with-a-word-that-has-no-place-to-break-in-the-middle-of-the-window. ".repeat(2), needs: ["chimes", "shades"] })];

for (const look of ["new", "classic", "deck"] as const) {
  test(`the list fits the smallest window in every language (${look})`, async ({ page }) => {
    test.slow();
    await page.setViewportSize(look === "deck" ? { width: 1280, height: 800 } : { width: 1024, height: 640 });
    await open(page, { files: LONG, more: { view: { byHand: true } }, ...(look === "deck" ? { deck: true } : { look }) });
    await expect(inside(page, "mi-file")).toHaveCount(6, { timeout: 15_000 });
    await line(page, "Night songs").click();
    const bad: string[] = [];
    for (const lang of ["en", "de", "es", "fr", "it", "ja", "ko", "pl", "pt-BR", "ru", "zh-CN"]) {
      await language(page, lang);
      bad.push(...(await inside(page, "mi-optional").evaluate((d) => [...d.querySelectorAll("*")].filter((e) => e.clientWidth > 0 && (e.getBoundingClientRect().right > d.getBoundingClientRect().right + 1 || e.scrollWidth > e.clientWidth + 1))
        .map((e) => `${e.tagName}.${e.className}: ${e.textContent?.slice(0, 40)}`))).map((x) => `${lang} ${x}`));
      if (process.env.SHOTS_DIR && ["en", "de", "ru"].includes(lang)) {
        await inside(page, "mi-optional").scrollIntoViewIfNeeded();
        await page.waitForTimeout(450);
        await page.screenshot({ path: `${process.env.SHOTS_DIR}/files-${look}-${lang}.png` });
        await inside(page, "mi-row").scrollIntoViewIfNeeded();
        await page.screenshot({ path: `${process.env.SHOTS_DIR}/files-${look}-${lang}-end.png` });
      }
    }
    expect(bad).toEqual([]);
  });
}

test("an update that only takes a mod out can be pressed, says what went, and has its Undo", async ({ page }) => {
  await page.addInitScript((s) => { (window as unknown as W).__kilnInstallSeed = s; },
    { mods: { "kiln/weather-plus": { offer: "1.5.0" } }, site: { from: { "kiln/weather-plus": { gone: true } } } });
  await page.goto("/?look=new#/");
  await page.locator(".k-splash").waitFor({ state: "detached" });
  const row = list(page).getByRole("list", { name: "Mods" }).getByRole("listitem").filter({ has: page.getByText("Weather Plus", { exact: true }) });
  // (the list also shows what is only in the Library)
  const has = async () => (await kilnMods(page)).includes("weather-plus");
  const running = (on: boolean) => page.evaluate((x) => (window as unknown as { __kilnInstallMock: { running: (on: boolean) => void } }).__kilnInstallMock.running(x), on);
  const update = async () => {
    await row.getByTestId("row-update").click();
    const window = page.getByTestId("update-window");
    await expect(window.getByTestId("site-leaves")).toHaveText("Takes out Weather Plus: the new version no longer has it.");
    await expect(page.getByRole("dialog", { name: "Update Weather Plus" })).toBeVisible();
    await page.getByTestId("update-go").click();
  };
  await update();
  await expect.poll(has).toBe(false);
  await toast(page, "Weather Plus removed").getByRole("button", { name: "Undo" }).click();
  await expect(toast(page, "Weather Plus is back on 1.4.2")).toBeVisible();
  expect(await has()).toBe(true);

  // while the game runs: the row says what will become of it, with Cancel
  await running(true);
  await update();
  await expect(toast(page, "Removed when you close the game.")).toContainText("Weather Plus");
  await expect(row.getByTestId("row-waiting")).toContainText("Removed when you close the game.");
  await row.getByTestId("row-waiting").getByRole("button", { name: "Cancel" }).click();
  await expect(row.getByTestId("row-update")).toBeVisible();
  await update();
  await expect(row.getByTestId("row-waiting")).toBeVisible();
  await running(false);
  await expect.poll(has).toBe(false);
  await expect(toast(page, "Weather Plus removed").last()).toBeVisible();
});
