// Kiln is installed, but another dinput8.dll has the place of its own (or it is gone), so Kiln can't start: the "Kiln
// Runtime" row beside Play and on the Deck's Home says what is in the way with Kiln Doctor's words, never "Ready"
// (shell/kilnInTheWay.ts). And the mod count beside it counts mods only: a folder that is no mod has a row, no place in it.
import { expect, test, type Page } from "@playwright/test";

type Mock = { __kilnMock: { setShroudforge: (s: string) => void; setProxy: (k: string) => void; setMissing: (f: string[]) => void } };
const sf = (page: Page, s: string) => page.evaluate((x) => (window as unknown as Mock).__kilnMock.setShroudforge(x), s);
const proxy = (page: Page, k: string) => page.evaluate((x) => (window as unknown as Mock).__kilnMock.setProxy(x), k);
const stat = (page: Page) => page.getByTestId("kiln-runtime-stat");
const SF = "ShroudForge took the place of Kiln's dinput8.dll";
const OTHER = "Another mod's installer replaced Kiln's dinput8.dll";

async function open(page: Page, url = "/?look=new#/") {
  await page.goto(url);
  await page.locator(".k-splash").waitFor({ state: "detached" });
  await expect(stat(page)).toContainText("Ready");
}

/** The language, as Settings sets it (kept in the mock's settings, so a later settings read keeps it) and at once. */
async function language(page: Page, tag: string) {
  await page.evaluate(async (t) => {
    const api = (await import("/src/api/commands.ts")) as unknown as { appSettingsGet: () => Promise<Record<string, unknown>>; appSettingsSet: (s: unknown) => Promise<unknown> };
    await api.appSettingsSet({ ...(await api.appSettingsGet()), language: t });
    const i18n = (await import("/src/i18n/index.ts")) as unknown as { ensureLanguage: (p: string) => Promise<void>; setLanguage: (p: string) => void };
    await i18n.ensureLanguage(t);
    i18n.setLanguage(t);
  }, tag);
  await expect.poll(() => page.evaluate(() => document.documentElement.lang.toLowerCase())).toBe(tag.toLowerCase());
}

test("Play: another dinput8.dll is said beside Kiln Runtime, and a click opens Runtime with its Repair", async ({ page }) => {
  await open(page);
  await sf(page, "old");
  await expect(stat(page)).toContainText(SF);
  await expect(stat(page)).not.toContainText("Ready");
  await expect(stat(page)).toHaveAttribute("title", /^Kiln and its mods don't start now\. This ShroudForge version can't run beside Kiln/);
  await expect(stat(page).locator(".k-d6-dot")).toHaveClass(/\berr\b/);
  await sf(page, "beside");
  await expect(stat(page)).toHaveAttribute("title", /this ShroudForge keeps running its mods beside Kiln\.$/);
  // ShroudForge that starts Kiln itself is in nobody's way
  await sf(page, "starts-kiln");
  await expect(stat(page)).toContainText("Ready");
  await proxy(page, "reshade");
  await expect(stat(page)).toContainText(OTHER);
  await expect(stat(page)).toHaveAttribute("title", /isn't Kiln's now \(ReShade\), so Kiln doesn't start/);
  await stat(page).click();
  await expect(page).toHaveURL(/#\/runtime/);
});

test("Play: Kiln's dinput8.dll is gone", async ({ page }) => {
  await open(page);
  await page.evaluate(() => (window as unknown as Mock).__kilnMock.setMissing(["dinput8.dll"]));
  await expect(stat(page)).toContainText("Some of Kiln's files are missing");
});

for (const [w, h, lang] of [[1024, 700, "en"], [1024, 700, "ru"], [1280, 800, "de"], [1600, 900, "pl"]] as const) {
  test(`the sentence stays inside its row (${lang}, ${w} px)`, async ({ page }) => {
    await page.setViewportSize({ width: w, height: h });
    await open(page);
    await language(page, lang);
    await sf(page, "old");
    await expect(stat(page)).toHaveClass(/in-way/);
    await (lang === "en" ? expect(stat(page)) : expect(stat(page)).not).toContainText(SF);
    const fit = await stat(page).evaluate((el) => {
      const row = el.getBoundingClientRect(), val = el.querySelector(".k-d6-stat-val")!.getBoundingClientRect(), label = el.querySelector(".k-d6-stat-label")!.getBoundingClientRect();
      return { inside: val.right <= row.right + 1 && val.top >= row.top - 1 && val.bottom <= row.bottom + 1, apart: label.right <= val.left + 1, card: el.closest(".k-d6-card")!.scrollWidth <= el.closest(".k-d6-card")!.clientWidth + 1 };
    });
    expect(fit).toEqual({ inside: true, apart: true, card: true });
    await page.screenshot({ path: `test-results/kiln-in-the-way-${lang}-${w}.png` });
  });
}

test("the mod count counts mods: a folder in the game's mods folder that is none has a row and no place in it", async ({ page }) => {
  await open(page);
  const rows = page.locator(".k-d6-load li.k-mod");
  await expect(rows.filter({ hasText: "screenshots" })).toHaveCount(1, { timeout: 10_000 });
  await expect(page.getByTestId("lit-count")).toHaveText(/^\d+ of \d+ on$/);
  const [, total] = (await page.getByTestId("lit-count").innerText()).match(/of (\d+) on/)!;
  expect(Number(total)).toBe((await rows.count()) - 1);
});

test.describe("the Deck's Home", () => {
  test.use({ viewport: { width: 1280, height: 800 } });
  test("says it too", async ({ page }) => {
    await page.goto("/?deck=steamdeck&look=new#/deck");
    const kiln = page.getByTestId("deck-kiln-state");
    await expect(kiln).toHaveText("Ready", { timeout: 10_000 });
    await sf(page, "old");
    await expect(kiln).toHaveText(SF);
    await page.screenshot({ path: "test-results/kiln-in-the-way-deck.png" });
    await sf(page, "starts-kiln");
    await expect(kiln).toHaveText("Ready");
  });
});
