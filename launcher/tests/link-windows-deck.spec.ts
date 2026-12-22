// The windows a kiln:// link opens (src/shell/ModLinkHost.tsx) on the Deck, with a controller alone: they are mounted
// beside the app, over whatever screen is there, and must have the controller while they are open. One picture (SHOTS=0
// skips it).
import { mkdirSync } from "node:fs";
import { join } from "node:path";
import { expect, test, type Page } from "@playwright/test";

type W = { __kilnMock: { emit: (n: string, v: unknown) => void }; __linkWindow?: string };
type Kind = "unknown" | "review" | "locked";

const SHOTS = process.env.SHOTS_DIR || join(import.meta.dirname, "..", "..", ".out", "launcher", "link-windows");

const emit = (page: Page, button: string, pressed: boolean) => page.evaluate(([b, p]) =>
  (window as unknown as W).__kilnMock.emit("kiln://gamepad", { kind: "button", button: b, pressed: p, repeat: false, device: "event9" }), [button, pressed] as const);
async function tap(page: Page, button: string) { await emit(page, button, true); await emit(page, button, false); await page.waitForTimeout(60); }
/** A press by someone who has seen what is there (src/deck/settle.ts). */
async function pad(page: Page, button: string) { await page.waitForTimeout(500); await tap(page, button); }

async function open(page: Page, kind: Kind) {
  await page.setViewportSize({ width: 1280, height: 800 });
  await page.goto("/?look=new&deck=steamdeck#/");
  await expect(page.locator("[data-deck-screen='home']")).toBeVisible();
  await expect.poll(() => page.evaluate(() => !!document.activeElement?.closest("[data-deck-screen='home']"))).toBe(true);
  await page.evaluate(async (k) => { (await import("/tests/fixtures/linkWindows.tsx")).open(k, true); }, kind);
  await expect(dialog(page)).toBeVisible();
}
const dialog = (page: Page) => page.locator(".deck-overlays").getByRole("dialog");
const outcome = (page: Page) => page.evaluate(() => (window as unknown as W).__linkWindow);
const inside = (page: Page) => page.evaluate(() => !!document.activeElement?.closest("[role='dialog']"));

for (const button of ["a", "b"]) {
  test(`a link Kiln can't open: ${button.toUpperCase()} closes it, and the screen has the controller again`, async ({ page }) => {
    await open(page, "unknown");
    await expect.poll(() => inside(page)).toBe(true);
    await pad(page, button);
    await expect(dialog(page)).toHaveCount(0);
    expect(await outcome(page)).toBe("closed");
    await expect.poll(() => page.evaluate(() => !!document.activeElement?.closest("[data-deck-screen='home']"))).toBe(true);
  });
}

test("a mod by link: the box is ticked and Install pressed with the controller", async ({ page }) => {
  await open(page, "review");
  await expect.poll(() => inside(page)).toBe(true);
  const at = (testid: string) => page.evaluate((x) => (document.activeElement as HTMLElement | null)?.dataset.testid === x, testid);
  for (let i = 0; i < 8 && !(await at("mod-link-trust")); i++) await tap(page, "up");
  expect(await at("mod-link-trust")).toBe(true);
  await pad(page, "a");
  await expect(page.getByTestId("mod-link-trust")).toBeChecked();
  if (process.env.SHOTS !== "0") {
    mkdirSync(SHOTS, { recursive: true });
    await page.screenshot({ path: join(SHOTS, "deck-mod-link.png") });
  }
  for (const way of ["down", "right"]) if (!(await at("mod-link-install"))) await tap(page, way);
  expect(await at("mod-link-install")).toBe(true);
  await pad(page, "a");
  expect(await outcome(page)).toBe("installed");
});

test("while it works, B leaves it open", async ({ page }) => {
  await open(page, "locked");
  await pad(page, "b");
  await expect(dialog(page)).toBeVisible();
  expect(await outcome(page)).toBeUndefined();
});
