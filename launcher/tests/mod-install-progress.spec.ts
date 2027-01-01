// Live install progress in "Install from kiln.nexus", the background TaskTray, and Browse cards:
// step names, amount, speed & ETA, resume offset, 10 s silence stall, Library copy without download,
// multi-place live ticks, Deck accessibility (progressbar + quiet step-only aria-live), and screenshots.
import { expect, test, type Page } from "@playwright/test";
import { mkdirSync } from "node:fs";
import { join } from "node:path";
import type { LinkSeed } from "../src/modInstall/site/installMock";

const A = "kiln://crucible/mod/refined-bodies";
const SHOTS = join(import.meta.dirname, "..", "..", ".out", "launcher", "mod-install-progress");
const MB = 1024 * 1024;

type Seed = LinkSeed & { deck?: boolean; query?: string };

const frame = (page: Page) => page.getByRole("dialog").filter({ has: page.getByTestId("install-window") });
const inside = (page: Page, id: string) => frame(page).getByTestId(id);

async function open(page: Page, seed: Seed = {}) {
  const { deck, query = "", ...links } = seed;
  await page.addInitScript((s) => { (window as unknown as { __kilnInstallSeed?: unknown }).__kilnInstallSeed = { links: s }; }, links);
  await page.goto(`/${query ? `?${query.replace(/^\?/, "")}` : ""}${deck ? "#/deck" : "#/mods"}`);
  await page.locator(".k-splash").waitFor({ state: "detached" });
  await page.waitForFunction(() => !!(window as unknown as { __kilnInstallMock?: unknown }).__kilnInstallMock);
  if (deck) {
    await page.waitForFunction(() => !document.querySelector(".deck-screen")?.hasAttribute("inert") || !!document.querySelector('[data-testid="install-window"]'));
  }
}

/** The amount and the speed stand side by side in one size. */
async function sameSize(page: Page) {
  const size = (id: string) => inside(page, id).evaluate((e) => getComputedStyle(e).fontSize);
  expect(await size("mi-act-amount")).toBe(await size("mi-act-rate"));
}

const arrive = (page: Page, link: string) =>
  page.evaluate((l) => (window as unknown as { __kilnInstallMock: { link: (x: string) => void } }).__kilnInstallMock.link(l), link);

test("shows downloading step, amount, speed, time left, unpacking, putting into place, and quiet step-only aria-live", async ({ page }) => {
  const errs: string[] = [];
  page.on("pageerror", (e) => errs.push(e.message));
  await open(page, {
    start: [A],
    cases: {
      [A]: {
        look: { title: "Refined Bodies", maker: "Felup", version: "1.1.0", size: 157 * MB },
        view: { row: "new", downloadBytes: 157 * MB },
        transfer: { bytes: 157 * MB, chunks: 6, chunkMs: 350, unpackMs: 1_500, placeMs: 1_500 },
      },
    },
  });
  await expect(inside(page, "mi-row")).toBeAttached();
  await inside(page, "mi-go").click();

  // Downloading: step, determinate progressbar, amount, speed, ETA.
  await expect(inside(page, "mi-act-step")).toHaveText("Downloading");
  const bar = inside(page, "mi-act-bar");
  await expect(bar).toHaveAttribute("role", "progressbar");
  await expect(inside(page, "mi-act-amount")).toContainText("of 157 MB");
  await expect(inside(page, "mi-act-rate")).toContainText(/MB\/s/, { timeout: 5_000 });
  await expect(inside(page, "mi-act-rate")).toContainText(/left/);
  await sameSize(page);
  await expect(bar).toHaveAttribute("aria-valuenow", /\d+/);
  // Quiet aria-live announces the step ONLY (never byte/speed numbers).
  await expect(inside(page, "mi-act-live")).toHaveText("Downloading");

  // Unpacking: indeterminate bar (no aria-valuenow, never stuck at 100%).
  await expect(inside(page, "mi-act-step")).toHaveText("Unpacking", { timeout: 8_000 });
  await expect(bar).not.toHaveAttribute("aria-valuenow");
  await expect(inside(page, "mi-act-live")).toHaveText("Unpacking");

  // Putting it into place.
  await expect(inside(page, "mi-act-step")).toHaveText("Putting it into Ember run", { timeout: 8_000 });
  await expect(bar).not.toHaveAttribute("aria-valuenow");
  await expect(inside(page, "mi-act-live")).toHaveText("Putting it into Ember run");

  await expect(frame(page)).toHaveCount(0, { timeout: 8_000 });
  expect(errs).toEqual([]);
});

test("resumed download shows 'Continues at 40 MB' and counts only new bytes for speed", async ({ page }) => {
  await open(page, {
    start: [A],
    cases: {
      [A]: {
        look: { title: "Refined Bodies", maker: "Felup", version: "1.1.0", size: 157 * MB },
        view: { row: "new", downloadBytes: 157 * MB },
        transfer: { bytes: 157 * MB, resumed: 40 * MB, checkMs: 600, chunks: 5, chunkMs: 400, placeMs: 300 },
      },
    },
  });
  await expect(inside(page, "mi-row")).toBeAttached();
  await inside(page, "mi-go").click();

  await expect(inside(page, "mi-act-step")).toHaveText("Checking the download");
  await expect(inside(page, "mi-act-step")).toHaveText("Downloading", { timeout: 5_000 });
  await expect(inside(page, "mi-act-resumed")).toHaveText("Continues at 40 MB");
  await expect(inside(page, "mi-act-amount")).toContainText("of 157 MB");
  await expect(inside(page, "mi-act-rate")).toContainText(/MB\/s/, { timeout: 5_000 });
  await expect(frame(page)).toHaveCount(0, { timeout: 10_000 });
});

test("multi-mod download shows '1 of 2' and multi-place ticks finished places at once", async ({ page }) => {
  await open(page, {
    start: [A],
    cases: {
      [A]: {
        look: { title: "Refined Bodies", maker: "Felup", version: "1.1.0", size: 80 * MB },
        view: { row: "new", downloadBytes: 80 * MB },
        transfer: {
          items: [
            { name: "Refined Bodies", bytes: 50 * MB },
            { name: "Body Core", bytes: 30 * MB },
          ],
          chunks: 3,
          chunkMs: 250,
          placeMs: 600,
        },
      },
    },
  });
  await expect(inside(page, "mi-row")).toBeAttached();
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await expect(inside(page, "mi-go")).toHaveText("Install in 2 places");
  await inside(page, "mi-go").click();

  // First mod, then second mod labeled "1 of 2" / "2 of 2".
  await expect(inside(page, "mi-act-item")).toContainText("1 of 2");
  await expect(inside(page, "mi-act-item")).toContainText("2 of 2", { timeout: 5_000 });
  // Once Ember run finishes, its row gets a check mark right away while Vanilla plus runs.
  await expect(inside(page, "mi-place-profile-ember-run").locator(".k-mi-place-ok")).toBeVisible({ timeout: 8_000 });
  await expect(inside(page, "mi-summary")).toBeVisible({ timeout: 12_000 });
});

test("silent for 10 seconds shows stall message instead of a frozen speed", async ({ page }) => {
  test.setTimeout(30_000);
  await open(page, {
    start: [A],
    cases: {
      [A]: {
        look: { title: "Refined Bodies", maker: "Felup", version: "1.1.0", size: 157 * MB },
        view: { row: "new", downloadBytes: 157 * MB },
        transfer: { bytes: 157 * MB, chunks: 3, chunkMs: 600, stallAfterChunk: 2, stallMs: 12_000, placeMs: 200 },
      },
    },
  });
  await expect(inside(page, "mi-row")).toBeAttached();
  await inside(page, "mi-go").click();

  // First gets speed normally.
  await expect(inside(page, "mi-act-rate")).toContainText(/MB\/s/, { timeout: 5_000 });
  // After 10 seconds with no arriving bytes: speed gone, stall notice shown.
  await expect(inside(page, "mi-act-stall")).toContainText(/No data from kiln\.nexus for \d+ seconds, still trying/, { timeout: 16_000 });
  await expect(inside(page, "mi-act-rate")).toHaveCount(0);
  // Once data resumes, download finishes cleanly.
  await expect(frame(page)).toHaveCount(0, { timeout: 15_000 });
});

test("Library copy shows no download step", async ({ page }) => {
  await open(page, {
    start: [A],
    cases: {
      [A]: {
        look: { title: "Refined Bodies", maker: "Felup", version: "1.1.0", size: 157 * MB },
        view: { row: "in-library", downloadBytes: 0 },
        transfer: { placeMs: 1_200 },
      },
    },
  });
  await expect(inside(page, "mi-row")).toHaveAttribute("data-row", "in-library");
  await inside(page, "mi-go").click();

  await expect(inside(page, "mi-act-step")).toHaveText("Putting it into Ember run");
  await expect(inside(page, "mi-act-amount")).toHaveCount(0);
  await expect(inside(page, "mi-act-rate")).toHaveCount(0);
  await expect(inside(page, "mi-act-bar")).not.toHaveAttribute("aria-valuenow");
  await expect(frame(page)).toHaveCount(0, { timeout: 8_000 });
});

test("Keep going in the background: TaskTray shows step, amount, and speed via shared progress", async ({ page }) => {
  await open(page, {
    start: [A],
    cases: {
      [A]: {
        look: { title: "Refined Bodies", maker: "Felup", version: "1.1.0", size: 157 * MB },
        view: { row: "new", downloadBytes: 157 * MB },
        transfer: { bytes: 157 * MB, chunks: 10, chunkMs: 500, placeMs: 500 },
      },
    },
  });
  await expect(inside(page, "mi-row")).toBeAttached();
  await inside(page, "mi-go").click();
  await expect(inside(page, "mi-act-step")).toHaveText("Downloading");
  await expect(inside(page, "mi-close")).toHaveText("Keep going in the background");
  await inside(page, "mi-close").click();
  await expect(frame(page)).toHaveCount(0);

  // Open the header TaskTray and inspect the live background task line.
  const trayBtn = page.locator(".k-tray-btn");
  await expect(trayBtn).toBeVisible();
  await trayBtn.click();
  const msg = page.locator(".k-tray-pop .k-task-msg").first();
  await expect(msg).toContainText("Downloading");
  await expect(msg).toContainText("of 157 MB");
  await expect(msg).toContainText(/MB\/s/, { timeout: 5_000 });
});

test("Browse card Installing 45% shows step, amount, and speed on hover and focus", async ({ page }) => {
  await page.addInitScript(() => {
    (window as unknown as { __kilnBrowseSeed?: unknown }).__kilnBrowseSeed = { installMs: 700 };
  });
  await page.goto("/#/browse/mod/lantern-glow");
  await page.locator(".k-splash").waitFor({ state: "detached" });
  const btn = page.getByTestId("browse-mod").getByTestId("browse-do");
  await expect(btn).toBeVisible();
  await btn.click();

  await expect(btn).toHaveAttribute("data-state", "going");
  await expect(btn).toContainText(/Installing \d+%/, { timeout: 5_000 });
  const tip = page.getByTestId("browse-mod").getByTestId("browse-do-detail");

  // Hover reveals live step + amount + speed.
  await btn.hover();
  await expect(tip).toBeVisible();
  await expect(tip).toContainText("Downloading");
  await expect(tip).toContainText(/of .*MB/);
  await expect(tip).toContainText(/\/s/, { timeout: 5_000 });

  // Focus also reveals the same tooltip for keyboard users.
  await page.mouse.move(0, 0);
  await btn.focus();
  await expect(tip).toBeVisible();
  await expect(tip).toContainText("Downloading");
});

test("Deck look: progressbar with real values and quiet step-only aria-live while downloading", async ({ page }) => {
  await open(page, {
    start: [],
    deck: true,
    cases: {
      [A]: {
        look: { title: "Refined Bodies", maker: "Felup", version: "1.1.0", size: 157 * MB },
        view: { row: "new", downloadBytes: 157 * MB },
        transfer: { bytes: 157 * MB, chunks: 6, chunkMs: 400, placeMs: 500 },
      },
    },
  });
  await arrive(page, A);
  await expect(inside(page, "mi-row")).toBeAttached();
  await page.waitForTimeout(550); // past Deck settle guard
  await inside(page, "mi-go").click();

  await expect(inside(page, "mi-act-step")).toHaveText("Downloading");
  await expect(inside(page, "mi-act-bar")).toHaveAttribute("role", "progressbar");
  await expect(inside(page, "mi-act-bar")).toHaveAttribute("aria-valuenow", /\d+/, { timeout: 5_000 });
  await expect(inside(page, "mi-act-rate")).toContainText(/MB\/s/, { timeout: 5_000 });
  await sameSize(page);
  await expect(inside(page, "mi-act-live")).toHaveText("Downloading");
  await expect(frame(page)).toHaveCount(0, { timeout: 12_000 });
});

// ---------------------------------------------------------------- pictures while downloading (desktop and Deck)

test("picture: desktop while downloading", async ({ page }) => {
  test.skip(process.env.SHOTS === "0", "pictures are off");
  await page.setViewportSize({ width: 1280, height: 800 });
  await open(page, {
    start: [],
    query: "servers=3",
    cases: {
      [A]: {
        look: {
          title: "Refined Bodies - Nude Add-on",
          maker: "Felup",
          version: "1.1.0",
          size: 157 * MB,
          adult: true,
          summary: "Optional 18+ add-on for Refined Bodies 1.1.0: bare female and male 4K bodies with contour sliders.",
        },
        view: { row: "new", downloadBytes: 157 * MB },
        // ~8.4 MB/s steady chunks so ~62 MB of 157 MB with calm speed & ETA is visible for the screenshot.
        transfer: { bytes: 157 * MB, chunks: 19, chunkMs: 950, placeMs: 500 },
      },
    },
  });
  await arrive(page, A);
  await expect(inside(page, "mi-row")).toBeAttached();
  await inside(page, "mi-go").click();
  await expect(inside(page, "mi-act-step")).toHaveText("Downloading");
  await expect(inside(page, "mi-act-rate")).toContainText(/MB\/s/, { timeout: 6_000 });
  // Wait a couple chunks so the progress bar is cleanly ~35-45% filled.
  await page.waitForTimeout(2_200);
  mkdirSync(SHOTS, { recursive: true });
  await page.screenshot({ path: join(SHOTS, "progress-desktop.png") });
});

test("picture: Deck while downloading", async ({ page }) => {
  test.skip(process.env.SHOTS === "0", "pictures are off");
  await page.setViewportSize({ width: 1280, height: 800 });
  await open(page, {
    start: [],
    deck: true,
    cases: {
      [A]: {
        look: {
          title: "Refined Bodies - Nude Add-on",
          maker: "Felup",
          version: "1.1.0",
          size: 157 * MB,
          adult: true,
          summary: "Optional 18+ add-on for Refined Bodies 1.1.0: bare female and male 4K bodies with contour sliders.",
        },
        view: { row: "new", downloadBytes: 157 * MB },
        transfer: { bytes: 157 * MB, chunks: 19, chunkMs: 950, placeMs: 500 },
      },
    },
  });
  await arrive(page, A);
  await expect(inside(page, "mi-row")).toBeAttached();
  await page.waitForTimeout(550);
  await inside(page, "mi-go").click();
  await expect(inside(page, "mi-act-step")).toHaveText("Downloading");
  await expect(inside(page, "mi-act-rate")).toContainText(/MB\/s/, { timeout: 6_000 });
  await page.waitForTimeout(2_200);
  mkdirSync(SHOTS, { recursive: true });
  await page.screenshot({ path: join(SHOTS, "progress-deck.png") });
});
