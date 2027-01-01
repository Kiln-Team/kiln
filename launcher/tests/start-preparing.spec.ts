// What preparing mods shows from the first second (src/shell/StartPanel.tsx StartClock, CookMods, CalmLine;
// src/shell/startProgress.ts): the checking before the first mod with its own count, one mod with its tool's number,
// several side by side by name, the sentence about large mods and the running time; the Play page and the Deck's Home,
// each while no mod has finished yet. Screenshots: START_SHOTS (default .out/start-progress/shots).
import { expect, test, type Page } from "@playwright/test";
import { mkdirSync } from "node:fs";
import { join } from "node:path";

const SHOTS = process.env.START_SHOTS ?? join(import.meta.dirname, "..", "..", ".out", "start-progress", "shots");
const shots = process.env.SHOTS !== "0";
if (shots) mkdirSync(SHOTS, { recursive: true });
const shot = async (page: Page, name: string) => { if (shots) await page.screenshot({ path: join(SHOTS, `${name}.png`) }); };

type Mock = { __kilnMock: { stopGame: () => void; scriptStart: (o: unknown) => void; clearStartHistory: () => void } };
const script = (page: Page, o: unknown) => page.evaluate((x) => (window as unknown as Mock).__kilnMock.scriptStart(x), o);

const NAMES = ["Castle Builder's Collection", "Kiln Equipment", "Wildlife and Creatures", "BetterDummies", "Large Watering Can",
  "Garden Furniture", "Old Kingdom Armor", "Hearth and Home", "Lantern Pack", "Stonework", "Banners", "Tavern Props"];
/** `n` large mods: each counts 14 models and more, and none is done for a long while. */
const mods = (n: number, ms = 600_000) => Array.from({ length: n }, (_, i) => ({ key: `mod-${i}@kdh1:${i}`, name: NAMES[i], ms, models: 14 + i }));

async function open(page: Page, route = "/", query = "") {
  await page.goto(`/${query}#${route}`);
  await page.locator(".k-splash").waitFor({ state: "detached" });
  await page.evaluate(() => (window as unknown as Mock).__kilnMock.clearStartHistory());
}

const mouth = (page: Page) => page.locator(".k-door");
const line = (page: Page) => page.locator(".k-start-line[role=status]");
const rows = (page: Page) => page.getByTestId("start-mods").getByRole("listitem");
const clockText = (page: Page) => page.getByTestId("start-clock");
const value = async (page: Page) => Number(await page.getByRole("progressbar", { name: "Starting the game" }).getAttribute("aria-valuenow"));
const fits = async (page: Page, what: string) => {
  const over = await page.evaluate(() => ({ x: document.documentElement.scrollWidth > innerWidth + 1, y: document.documentElement.scrollHeight > innerHeight + 1 }));
  expect(over, what).toEqual({ x: false, y: false });
};
/** The list stands clear of the mouth and inside the window. */
async function clearOfMouth(page: Page, what: string) {
  const list = await page.getByTestId("start-mods").boundingBox();
  const door = await mouth(page).boundingBox();
  const size = page.viewportSize()!;
  expect(list && door && (list.x + list.width <= door.x + 1 || list.y + list.height <= door.y + 1), `${what}: clear of the mouth`).toBeTruthy();
  expect(list && list.y + list.height <= size.height + 1, `${what}: inside the window`).toBeTruthy();
}

test("from the first second: the checking with its count, then three large mods by name, none done yet", async ({ page }) => {
  test.setTimeout(90_000);
  await page.setViewportSize({ width: 1280, height: 800 });
  await open(page);
  await script(page, { scale: 1, checking: { mods: 41, ms: 9_000 }, cook: mods(3), parallel: true });
  await mouth(page).click();
  // within moments of Play: what is being done, with a count and the running time
  await expect(line(page)).toHaveText(/^Checking your mods, \d+ of 41$/, { timeout: 4_000 });
  await expect(clockText(page)).toHaveText(/^00:0\d$/);
  await expect(page.getByTestId("start-mods")).toHaveCount(0);
  await expect(page.getByTestId("start-calm")).toHaveCount(0);
  await page.waitForTimeout(900); // the panel rises in
  await shot(page, "after-first-second");
  const early = await line(page).innerText(), at = await clockText(page).innerText();
  await expect.poll(() => line(page).innerText(), { timeout: 4_000 }).not.toBe(early);
  await expect.poll(() => clockText(page).innerText(), { timeout: 4_000 }).not.toBe(at);
  await page.waitForTimeout(2_000);
  await shot(page, "after-checking");
  // the mods, each with its own count, while none is done
  await expect(line(page)).toHaveText(/^Preparing 3 mods \(0 of 3 done\)/, { timeout: 15_000 });
  await expect(rows(page)).toHaveCount(3);
  await expect(rows(page).nth(0)).toContainText("Castle Builder's Collection");
  await expect(rows(page).nth(0)).toContainText(/model \d+ of 14/);
  await expect(rows(page).nth(1)).toContainText(/Kiln Equipment.*model \d+ of 15/s);
  await expect(page.getByTestId("start-calm")).toHaveText("Large mods can take several minutes the first time. Later starts are quicker.");
  // no room for the step list under the rows at this height: no sliver of it
  await expect(page.getByRole("list", { name: "Steps of the start" })).toBeHidden();
  await clearOfMouth(page, "3 mods 1280x800");
  await fits(page, "3 mods 1280x800");
  await shot(page, "after-3-mods-0-done");
  // the pill on another page: the running time while no number is known
  await page.evaluate(() => { location.hash = "#/settings"; });
  await expect(page.locator(".k-head-state")).toHaveText(/^00:\d\d · Preparing 3 mods/);
});

test("the bar and the rows move with the work inside the mods, long before one is done; a long start says so", async ({ page }) => {
  test.setTimeout(90_000);
  await page.setViewportSize({ width: 1280, height: 800 });
  await open(page);
  // 50 times the speed: 100 s and more of preparing in a few seconds, no mod done (10 minutes each)
  await script(page, { scale: 0.02, cook: mods(3), parallel: true });
  await mouth(page).click();
  await expect(rows(page)).toHaveCount(3, { timeout: 10_000 });
  const first = await value(page);
  await expect.poll(() => value(page), { timeout: 20_000 }).toBeGreaterThan(first);
  await expect(clockText(page)).toHaveText(/^0[2-9]:\d\d$/, { timeout: 20_000 });
  await expect(line(page)).toHaveText(/^Preparing 3 mods \(0 of 3 done\)/);
  await expect(rows(page).nth(0)).toContainText(/model ([2-9]|1\d) of 14/);
  expect(await value(page), "never further than the work: no mod is done").toBeLessThan(25);
  await shot(page, "after-long-running");
});

test("one mod says its tool's number on the line, and a retry gets no sentence about the first time", async ({ page }) => {
  test.setTimeout(60_000);
  await page.setViewportSize({ width: 1280, height: 800 });
  await open(page);
  await script(page, { scale: 1, cook: mods(1, 28_000), retry: true });
  await mouth(page).click();
  await expect(line(page)).toHaveText(/^Preparing Castle Builder's Collection: model 1 of 14$/, { timeout: 10_000 });
  await expect(page.getByTestId("start-mods")).toHaveCount(0);
  await expect(page.getByTestId("start-calm")).toHaveCount(0);
  await expect(line(page)).toHaveText(/: model [2-9] of 14$/, { timeout: 10_000 });
  await shot(page, "after-1-mod");
});

test("twelve mods at once stay calm: the first four and how many more, also at 1024×640", async ({ page }) => {
  test.setTimeout(90_000);
  await page.setViewportSize({ width: 1280, height: 800 });
  await open(page);
  await script(page, { scale: 1, cook: mods(12), parallel: true });
  await mouth(page).click();
  await expect(line(page)).toHaveText(/^Preparing 12 mods \(0 of 12 done\)/, { timeout: 10_000 });
  await expect(rows(page)).toHaveCount(5);
  await expect(rows(page).nth(4)).toHaveText("and 8 more");
  // the rows keep their places: the same names a few seconds later
  const names = await page.locator(".k-start-modname").allInnerTexts();
  await page.waitForTimeout(3_000);
  expect(await page.locator(".k-start-modname").allInnerTexts()).toEqual(names);
  await clearOfMouth(page, "12 mods 1280x800");
  await fits(page, "12 mods 1280x800");
  await shot(page, "after-12-mods-0-done");
  await page.setViewportSize({ width: 1024, height: 640 });
  await expect(rows(page)).toHaveCount(5);
  await page.waitForTimeout(600);
  await clearOfMouth(page, "12 mods 1024x640");
  await fits(page, "12 mods 1024x640");
  await shot(page, "after-12-mods-1024x640");
});

for (const [n, shown] of [[1, 0], [3, 3], [12, 4]] as const) {
  test(`the Deck's Home with ${n} large mod${n === 1 ? "" : "s"}, none done yet`, async ({ page }) => {
    test.setTimeout(90_000);
    await page.setViewportSize({ width: 1280, height: 800 });
    await page.goto("/?deck=steamdeck#/");
    await expect(page.locator('[data-deck-screen="home"]')).toBeVisible();
    await page.evaluate(() => (window as unknown as Mock).__kilnMock.clearStartHistory());
    await script(page, { scale: 1, checking: { mods: 41, ms: 4_000 }, cook: mods(n), parallel: true });
    await page.locator(".deck-mouth").click();
    const deck = page.getByTestId("deck-start");
    await expect(deck.locator(".deck-start-line")).toHaveText(/^Checking your mods, \d+ of 41$/, { timeout: 4_000 });
    await expect(deck.getByTestId("start-clock")).toHaveText(/^00:0\d$/);
    await expect(page.getByTestId("deck-state")).toHaveText(/^Starting · 00:0\d$/);
    if (n === 3) await shot(page, "after-deck-checking");
    await expect(deck.locator(".deck-start-line")).toHaveText(n === 1 ? /^Preparing Castle Builder's Collection: model 1 of 14$/ : new RegExp(`^Preparing ${n} mods \\(0 of ${n} done\\)`), { timeout: 10_000 });
    await expect(deck.getByTestId("start-mods").getByRole("listitem")).toHaveCount(shown);
    if (n === 12) await expect(deck.getByTestId("start-mods").getByRole("listitem").nth(3)).toHaveText("and 9 more");
    await expect(deck.getByTestId("start-calm")).toBeVisible();
    await fits(page, `deck ${n} mods`);
    const box = await deck.boundingBox();
    expect(box && box.y + box.height <= 800, `deck ${n} mods: inside the screen`).toBeTruthy();
    await shot(page, `after-deck-${n}-mods-0-done`);
  });
}
