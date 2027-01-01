// A mod the player's world has things from is switched off: one question before Play (since 1.0.5). With the mouse,
// the keyboard and a controller: Switch on and play, Play anyway, Cancel, and "Don't ask again for this world".
//   bun x playwright test tests/world-mods.spec.ts   (SHOTS_DIR=... keeps screenshots)
import { expect, test, type Page } from "@playwright/test";
import { mkdirSync } from "node:fs";
import { cutOff, LANGUAGES, speak } from "./deck-languages";

type Mock = Record<string, (...x: unknown[]) => unknown>;
const mock = <T,>(page: Page, fn: string, ...args: unknown[]) =>
  page.evaluate(([f, a]) => (window as unknown as { __kilnMock: Mock }).__kilnMock[f as string](...(a as unknown[])), [fn, args] as const) as Promise<T>;
const running = (page: Page) => mock<boolean>(page, "gameRunning");
const plays = async (page: Page) => (await mock<string[]>(page, "calls")).filter((c) => c === "launch_play").length;
/** Is Big Stacks on in the loaded profile (the mock's own is switched off)? */
const isOn = (page: Page) => page.evaluate(async () => {
  const api = (await import("/src/api/commands.ts")) as unknown as { profileGet: (id: string) => Promise<{ mods: { kiln: { id: string; enabled: boolean }[] } }> };
  return (await api.profileGet("ember-run")).mods.kiln.find((m) => m.id === "big-stacks")!.enabled;
});
/** More Hotbars and New Items, which it needs, both off. */
const hotbarsOff = (page: Page) => page.evaluate(async () => {
  const api = (await import("/src/api/commands.ts")) as unknown as { profileGet: (id: string) => Promise<{ mods: { kiln: { id: string; enabled: boolean }[] } }>; profileSave: (p: unknown) => Promise<unknown> };
  const p = await api.profileGet("ember-run");
  for (const m of p.mods.kiln) if (m.id === "more-hotbars" || m.id === "new-items") m.enabled = false;
  await api.profileSave(p);
});
const kilnOn = (page: Page) => page.evaluate(async () => {
  const api = (await import("/src/api/commands.ts")) as unknown as { profileGet: (id: string) => Promise<{ mods: { kiln: { id: string; enabled: boolean }[] } }> };
  return (await api.profileGet("ember-run")).mods.kiln.filter((m) => m.enabled).map((m) => m.id).sort();
});
const shot = async (page: Page, name: string) => {
  if (!process.env.SHOTS_DIR) return;
  mkdirSync(process.env.SHOTS_DIR, { recursive: true });
  await page.waitForTimeout(400);
  await page.screenshot({ path: `${process.env.SHOTS_DIR}/world-mods-${name}.png` });
};

const WORLD = { world: "6f1c2a3b-0000-4000-8000-00000000000a", name: "Embervale", file: "world0.ksd",
  mods: [{ id: "big-stacks", name: "Big Stacks" }, { id: "new-items", name: "New Items" }] };
const NEEDING = { ...WORLD, mods: [{ id: "more-hotbars", name: "More Hotbars" }] };

test.beforeEach(async ({ context }) => {
  await context.route(/^https?:\/\//, (route) =>
    ["localhost", "127.0.0.1"].includes(new URL(route.request().url()).hostname) ? route.continue() : route.abort());
});

test.describe("on the desktop", () => {
  test.beforeEach(async ({ page }) => {
    await page.goto("/?look=new#/");
    await page.locator(".k-splash").waitFor({ state: "detached" });
    await mock(page, "setWorldNeeds", [WORLD]);
  });
  const play = (page: Page) => page.getByRole("button", { name: "Play", exact: true }).first().click();
  const dialog = (page: Page) => page.getByRole("dialog", { name: "A mod your world needs is switched off" });

  test("with the mouse: names only the mod that is off, Cancel starts nothing, Play anyway plays, and asks again", async ({ page }) => {
    await play(page);
    const d = dialog(page);
    await expect(d).toBeVisible();
    await expect(d.getByRole("listitem")).toHaveText(["Embervale: Big Stacks"]);
    await expect(d.getByTestId("world-mods-also")).toHaveCount(0); // it needs no other
    await shot(page, "desktop");
    await d.getByRole("button", { name: "Cancel" }).click();
    await expect(d).toHaveCount(0);
    expect(await plays(page)).toBe(0);

    await play(page);
    await d.getByRole("button", { name: "Play anyway" }).click();
    await expect.poll(() => running(page), { timeout: 15_000 }).toBe(true);
    expect(await isOn(page)).toBe(false);
    await mock(page, "stopGame");

    // it asked, and nothing was said about not asking again
    await play(page);
    await expect(d).toBeVisible();
    await d.getByTestId("world-mods-quiet").click();
    await d.getByRole("button", { name: "Play anyway" }).click();
    await expect.poll(() => running(page), { timeout: 15_000 }).toBe(true);
    await mock(page, "stopGame");
    await play(page);
    await expect.poll(() => plays(page), { timeout: 15_000 }).toBe(3);
    await expect(d).toHaveCount(0);
    await mock(page, "stopGame");

    // the Saves page says so and takes it back: Play asks again
    await page.evaluate(() => { location.hash = "/saves"; });
    const row = page.getByTestId("saves-ask-again");
    await expect(row).toContainText("Play doesn't ask about switched-off mods for 1 world.");
    await row.scrollIntoViewIfNeeded();
    await shot(page, "saves");
    await row.getByRole("button", { name: "Ask again" }).click();
    await expect(row).toHaveCount(0);
    await page.evaluate(() => { location.hash = "/"; });
    await play(page);
    await expect(d).toBeVisible();
  });

  test("with the keyboard: Escape cancels, Enter switches the mod on and plays", async ({ page }) => {
    await play(page);
    const d = dialog(page);
    await expect(d.getByRole("button", { name: "Switch on and play" })).toBeFocused();
    await page.keyboard.press("Escape");
    await expect(d).toHaveCount(0);
    expect(await plays(page)).toBe(0);
    expect(await isOn(page)).toBe(false);

    await play(page);
    await expect(d.getByRole("button", { name: "Switch on and play" })).toBeFocused();
    await page.keyboard.press("Enter");
    await expect.poll(() => running(page), { timeout: 15_000 }).toBe(true);
    expect(await isOn(page)).toBe(true);
    await mock(page, "stopGame");
    // on now: nothing to ask
    await play(page);
    await expect.poll(() => plays(page), { timeout: 15_000 }).toBe(2);
    await expect(d).toHaveCount(0);
  });

  test("a mod that needs another switched-off one: the question names it, and it goes on too", async ({ page }) => {
    await mock(page, "setWorldNeeds", [NEEDING]);
    const before = await kilnOn(page);
    await hotbarsOff(page);
    await play(page);
    const d = dialog(page);
    await expect(d.getByRole("listitem")).toHaveText(["Embervale: More Hotbars"]);
    await expect(d.getByTestId("world-mods-also")).toHaveText("“Switch on and play” also switches on: New Items");
    await shot(page, "desktop-also");
    await d.getByRole("button", { name: "Switch on and play" }).click();
    await expect.poll(() => running(page), { timeout: 15_000 }).toBe(true);
    expect(await kilnOn(page)).toEqual(before); // both are on again, and no other
  });

  test("a world Kiln knows nothing about, and an answer that never comes, hold no start up", async ({ page }) => {
    await mock(page, "setWorldNeeds", []);
    await play(page);
    await expect.poll(() => running(page), { timeout: 15_000 }).toBe(true);
    await mock(page, "stopGame");
    await mock(page, "planCommand", "saves_world_needs", { error: { code: "io", message: "unreadable" } });
    await play(page);
    await expect.poll(() => plays(page), { timeout: 15_000 }).toBe(2);
    await expect(page.getByTestId("world-mods")).toHaveCount(0);
  });

  test("a mod that can't be switched on says why, and the start ends", async ({ page }) => {
    await mock(page, "planCommand", "profile_save", { error: { code: "io", message: "The disk is full." } });
    await play(page);
    await dialog(page).getByRole("button", { name: "Switch on and play" }).click();
    await expect(page.getByText("The mods could not be switched on, so the game did not start")).toBeVisible();
    await expect(page.getByText("The disk is full.")).toBeVisible();
    expect(await plays(page)).toBe(0);
  });
});

test.describe("on the Deck, with a controller", () => {
  test.use({ viewport: { width: 1280, height: 800 } });
  const pad = async (page: Page, button: string) => {
    for (const pressed of [true, false]) await page.evaluate(([b, p]) => (window as unknown as { __kilnMock: Mock }).__kilnMock
      .emit("kiln://gamepad", { kind: "button", button: b, pressed: p, repeat: false, device: "event9" }), [button, pressed] as const);
    await page.waitForTimeout(60);
  };
  const focused = (page: Page) => page.evaluate(() => { const e = document.activeElement as HTMLElement | null; return e?.tagName === "INPUT" ? "checkbox" : e?.dataset?.deckId ?? e?.textContent ?? ""; });

  /** Home with the focus on Play, then A: the question. */
  const ask = async (page: Page, world = WORLD) => {
    await page.goto("/?deck=steamdeck#/");
    await expect(page.locator('[data-deck-screen="home"]')).toBeVisible();
    await expect.poll(() => focused(page)).toBe("mouth");
    await mock(page, "setWorldNeeds", [world]);
    if (world === NEEDING) await hotbarsOff(page);
    await pad(page, "a");
    const d = page.locator('[data-deck-dialog="world-mods"]');
    await expect(d).toContainText(`Embervale: ${world.mods[0].name}`);
    await expect.poll(() => focused(page)).toBe("Switch on and play");
    return d;
  };

  test("B cancels, and A on the first button switches the mod on and plays", async ({ page }) => {
    const d = await ask(page);
    await shot(page, "deck");
    const box = await d.boundingBox();
    expect(box && box.x >= 0 && box.y >= 0 && box.x + box.width <= 1280 && box.y + box.height <= 800, JSON.stringify(box)).toBeTruthy();
    await pad(page, "b");
    await expect(d).toHaveCount(0);
    expect(await plays(page)).toBe(0);

    await expect.poll(() => focused(page)).toBe("mouth");
    await pad(page, "a");
    await expect.poll(() => focused(page)).toBe("Switch on and play");
    await pad(page, "a");
    await expect.poll(() => running(page), { timeout: 15_000 }).toBe(true);
    expect(await isOn(page)).toBe(true);
  });

  test("in every language nothing of the question is cut off, with the line that names the mods that go on too", async ({ page }) => {
    const d = await ask(page, NEEDING);
    await expect(d.getByTestId("world-mods-also")).toContainText("New Items");
    for (const lang of LANGUAGES) {
      await speak(page, lang);
      await shot(page, "deck-" + lang);
      expect(await cutOff(page, "world-mods"), lang).toEqual([]);
    }
  });

  test("the pad ticks the box and reaches Play anyway", async ({ page }) => {
    const d = await ask(page);
    await pad(page, "up");
    await expect.poll(() => focused(page)).toBe("checkbox");
    await pad(page, "a");
    await expect(d.getByRole("checkbox")).toBeChecked();
    await pad(page, "down");
    for (let i = 0; i < 3 && await focused(page) !== "Play anyway"; i++) await pad(page, await focused(page) === "Cancel" ? "right" : "left");
    expect(await focused(page)).toBe("Play anyway");
    await pad(page, "a");
    await expect.poll(() => running(page), { timeout: 15_000 }).toBe(true);
    expect(await isOn(page)).toBe(false);
    expect(await page.evaluate(() => localStorage.getItem("kiln.worldMods.quiet"))).toBe(JSON.stringify([WORLD.world]));
  });
});
