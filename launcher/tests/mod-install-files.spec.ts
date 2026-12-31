// The optional files of a mod of kiln.nexus in its install window (browser mock: src/modInstall/site/installMock.ts): what
// stands beside each, what a tick takes along, one install and one Undo for all of it, adding and taking one away later, a
// server, and the Deck with a controller.
import { expect, test, type Page } from "@playwright/test";

type Case = Record<string, unknown>;
interface Call { command: string; args: Record<string, unknown> }
interface W {
  __kilnInstallSeed: unknown;
  __kilnInstallMock: { calls: () => Call[]; link: (l: string) => void };
  __kilnMock: { emit: (n: string, v: unknown) => void; serverMods: { put: (mods: unknown[]) => void } };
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
const kilnMods = (page: Page) => page.evaluate(async () => {
  const api = (await import("/src/api/commands.ts")) as unknown as { profileGet: (p: string) => Promise<{ mods: Record<string, { id: string }[]> }> };
  return (await api.profileGet("ember-run")).mods.kiln.map((m) => m.id);
});
/** The mods of the lamp's in the profile. */
const lamps = async (page: Page) => (await kilnMods(page)).filter((id) => id.includes("lamp-") || id === "night-lamp").sort();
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
  async function seek(page: Page, what: string) {
    for (let i = 0; i < 14 && (await on(page)) !== what; i++) {
      const was = await on(page);
      await pad(page, "down");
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
