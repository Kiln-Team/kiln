// Browse on the Steam Deck (1280x800), with the controller: the list, search, filters, where mods go, a mod's page and its
// install, a modpack, and what happens when the site is away. B closes only what is on top.
import { expect, test, type Page } from "@playwright/test";
import { calls, inProfile, open, press, seed } from "./browse";

test.use({ viewport: { width: 1280, height: 800 } });
const at = (page: Page) => page.evaluate(() => (document.activeElement as HTMLElement | null)?.dataset.deckId ?? null);
/** Presses a direction until that control has the cursor. */
async function seek(page: Page, id: string, button = "down", most = 24) {
  for (let i = 0; i < most; i++) { if ((await at(page)) === id) return; await press(page, button); await page.waitForTimeout(60); }
  expect(await at(page), `${id} is reached with ${button}`).toBe(id);
}
const deck = (page: Page, path: string, s: Record<string, unknown> = {}, look: "new" | "classic" = "new") => open(page, { path, look, seed: s, deck: true });
const id = (page: Page, x: string) => page.locator(`[data-deck-id="${x}"]`);

for (const look of ["new", "classic"] as const) {
  test(`${look}: Browse is the tab after Home, R1 goes there, and every tab has room`, async ({ page }) => {
    await deck(page, "/deck", {}, look);
    await expect(page.locator("[data-deck-root]")).toBeVisible();
    await page.waitForTimeout(500);
    await press(page, "rb");
    await expect(page.locator('[data-testid="browse-card"]').first()).toBeVisible();
    const out = await page.evaluate(() => {
      const tabs = [...document.querySelectorAll<HTMLElement>(".deck-tabs a, .deck-tabs button, .deck-tab")].filter((e) => e.offsetWidth > 0);
      const at = (x: string) => document.querySelector(x)!.getBoundingClientRect();
      const [l, r] = [...document.querySelectorAll(".deck-tab-glyph")].map((e) => e.getBoundingClientRect());
      const bad = tabs.filter((e) => { const x = e.getBoundingClientRect(); return x.left < l.right - 1 || x.right > r.left + 1 || e.scrollWidth > e.clientWidth + 1; }).map((e) => e.textContent);
      // LB leaves the name of the launcher alone, RB the state's word
      return [...bad, ...(l.left < at(".deck-logo > :last-child").right ? ["LB lies on the name"] : []), ...(r.right > at("[data-testid=deck-state]").left ? ["RB lies on the state"] : [])];
    });
    expect(out).toEqual([]);
  });

  test(`${look}: the cursor alone opens a mod and installs it; B goes back to the same card`, async ({ page }) => {
    await deck(page, "/deck/browse", { installMs: 300 }, look);
    await expect(id(page, "bw-map-pins")).toBeVisible();
    await seek(page, "bw-ember-ui");
    await seek(page, "bw-map-pins", "right", 4).catch(async () => { await press(page, "down"); await seek(page, "bw-map-pins", "left", 6).catch(() => seek(page, "bw-map-pins", "right", 6)); });
    await press(page, "a");
    await expect(id(page, "bw-do")).toBeFocused();
    await expect(page.getByTestId("browse-do")).toHaveText("Install");
    await page.waitForTimeout(500);
    await press(page, "a");
    await expect(page.getByTestId("browse-do")).toHaveAttribute("data-state", "installed", { timeout: 15_000 });
    await expect(id(page, "bw-do")).toBeFocused();
    expect(await inProfile(page, "map-pins")).toBe("1.6.0");
    await press(page, "b");
    await expect(id(page, "bw-map-pins")).toBeVisible();
    await expect(id(page, "bw-map-pins")).toContainText("Installed");
    await expect(id(page, "bw-map-pins")).toBeFocused();
  });
}

test("X searches, Y filters; B closes the dialog alone, and what was picked stays", async ({ page }) => {
  await deck(page, "/deck/browse");
  await expect(page.getByTestId("browse-card").first()).toBeVisible();
  await page.waitForTimeout(400);
  await press(page, "x");
  const box = page.getByTestId("browse-search");
  await expect(box).toBeFocused();
  await page.keyboard.type("winter");
  await page.keyboard.press("Enter");
  await expect(id(page, "bw-deep-winter")).toBeVisible();
  await page.waitForTimeout(400);
  await press(page, "y");
  const filters = page.locator('[data-deck-dialog="browse-filters"]');
  await expect(filters).toBeVisible();
  await page.waitForTimeout(400);
  await id(page, "bw-c-world").click();
  await expect(id(page, "bw-c-world")).toHaveAttribute("aria-pressed", "true");
  await press(page, "b");
  await expect(filters).toHaveCount(0);
  await expect(id(page, "bw-filters")).toContainText("1");
  await expect.poll(async () => (await calls(page, "mod_browse_search")).at(-1)!.args.query).toMatchObject({ q: "winter", category: ["world"], works: true });
  // Y in the dialog clears to the defaults
  await page.waitForTimeout(400);
  await press(page, "y");
  await page.waitForTimeout(400);
  await press(page, "y");
  await expect.poll(async () => (await calls(page, "mod_browse_search")).at(-1)!.args.query).toMatchObject({ works: true });
  await expect(id(page, "bw-c-world")).toHaveAttribute("aria-pressed", "false");
});

test("where mods go is a list of profiles, and the cards follow it", async ({ page }) => {
  await deck(page, "/deck/browse");
  await expect(id(page, "bw-fps-unlock")).toContainText("Installed");
  await id(page, "bw-place").click();
  const list = page.locator('[data-deck-dialog="browse-place"]');
  await expect(list).toContainText("Vanilla plus");
  await expect(list).not.toContainText("Lab server");
  await list.getByText("Vanilla plus").click();
  await expect(id(page, "bw-fps-unlock")).not.toContainText("Installed");
  await expect(id(page, "bw-place")).toContainText("Vanilla plus");
});

test("a mod's page: pictures go with the buttons, an older version is asked about, what it needs opens", async ({ page }) => {
  await deck(page, "/deck/browse/mod/busy-hands");
  await id(page, "bw-tab-pictures").click();
  await id(page, "bw-pic-0").click();
  const viewer = page.locator('[data-deck-dialog="browse-picture"]');
  await expect(viewer).toContainText("The first evening");
  await id(page, "bw-next").click();
  await expect(viewer).not.toContainText("The first evening");
  await page.waitForTimeout(400);
  await press(page, "b");
  await expect(viewer).toHaveCount(0);
  await expect(id(page, "bw-tab-pictures")).toBeVisible();
  await id(page, "bw-tab-versions").click();
  await id(page, "bw-v-1.3.2").click();
  const older = page.locator('[data-deck-dialog="browse-older"]');
  await expect(older).toContainText("The newest version is 1.4.0.");
  await page.waitForTimeout(400);
  await press(page, "b");
  await expect(older).toHaveCount(0);
  await id(page, "bw-tab-about").click();
  await id(page, "bw-need-ember-ui").click();
  await expect(page.getByRole("heading", { name: "Ember UI Library" })).toBeVisible();
});

test("a mod's add-ons are a part of its page, and each leads back to its main mod", async ({ page }) => {
  await deck(page, "/deck/browse/mod/weather-plus");
  await id(page, "bw-tab-addons").click();
  await expect(page.getByTestId("deck-addons").locator(".deck-row")).toHaveCount(2);
  await expect(id(page, "bw-addon-deep-winter")).toContainText(/1\.0\.0 · .* MB · by Wren/);
  await expect(id(page, "bw-addon-whispering-shroud")).toContainText("Beta");
  await seek(page, "bw-addon-deep-winter");
  await press(page, "a");
  await expect(page.getByRole("heading", { name: "Deep Winter", level: 1 })).toBeVisible();
  await expect(id(page, "bw-tab-addons")).toHaveCount(0);
  await expect(id(page, "bw-main")).toHaveText("Add-on for Weather Plus");
  await id(page, "bw-do").click();
  await expect(id(page, "bw-do")).toHaveText("Installed");
  await id(page, "bw-main").click();
  await expect(page.getByRole("heading", { name: "Weather Plus", level: 1 })).toBeVisible();
  await id(page, "bw-tab-addons").click();
  await expect(id(page, "bw-addon-deep-winter")).toContainText("Installed");
});

for (const look of ["new", "classic"] as const) {
  test(`${look}: an older version over a newer copy: the pad reaches "Stay on this version" and the hold`, async ({ page }) => {
    await deck(page, "/deck/browse/mod/lantern-glow", {}, look);
    await id(page, "bw-do").click();
    await expect(page.getByTestId("browse-do")).toHaveAttribute("data-state", "installed");
    await id(page, "bw-tab-versions").click();
    await page.locator('[data-deck-id^="bw-v-"]').nth(1).click();
    const window = page.getByTestId("install-window"), stay = page.getByTestId("mi-stay");
    await expect(stay).toContainText("The next update takes it to 1.2.0.");
    await expect(page.locator("[data-deck-dialog]")).toHaveCount(1);
    await page.waitForTimeout(800);
    const on = () => page.evaluate(() => (document.activeElement?.closest("[data-testid=mi-stay]") ? "stay" : (document.activeElement as HTMLElement | null)?.dataset.deckId === "mi-use" ? "use" : null));
    // down to the buttons at the window's end, and along them; then up to the switch
    const go = async (to: string, ...buttons: string[]) => { for (let i = 0; i < 24 && (await on()) !== to; i++) { await press(page, buttons[Math.floor(i / 6) % buttons.length]); await page.waitForTimeout(60); } expect(await on()).toBe(to); };
    await go("use", "down", "right");
    await go("stay", "up");
    await press(page, "a");
    await expect(stay.getByRole("switch")).toBeChecked();
    const fits = await stay.evaluate((e) => { const x = e.getBoundingClientRect(); return x.left >= 0 && x.right <= innerWidth && e.scrollWidth <= e.clientWidth + 1; });
    expect(fits).toBe(true);
    await press(page, "b");
    await expect(window).toHaveCount(0);
  });
}

test("a question opens the install window over the page, and B closes it alone", async ({ page }) => {
  await deck(page, "/deck/browse/mod/busy-hands");
  await expect(page.getByTestId("browse-do")).toHaveAttribute("data-state", "install");
  await page.waitForTimeout(500);
  await press(page, "a");
  await expect(page.getByTestId("install-window")).toContainText("Ember UI Library");
  await page.waitForTimeout(800);
  await press(page, "b");
  await expect(page.getByTestId("install-window")).toHaveCount(0);
  await expect(page.getByTestId("browse-do")).toBeVisible();
});

test("a modpack's mod for adults has the word in its list and in the pack window", async ({ page }) => {
  await deck(page, "/deck/browse/pack/spellbound");
  await expect(id(page, "bw-in-velvet-wardrobe")).toContainText("Nightshade · Adult");
  await expect(id(page, "bw-in-more-spells")).not.toContainText("Adult");
  await id(page, "bw-pack-do").click();
  await expect(page.getByText(/Velvet Wardrobe \(Nightshade\) · Adult/)).toBeVisible();
});

test("a modpack's page opens the pack window", async ({ page }) => {
  await deck(page, "/deck/browse");
  await id(page, "bw-packs").click();
  await id(page, "bw-builders-delight").click();
  await expect(page.getByRole("heading", { name: "Builder's Delight" }).first()).toBeVisible();
  await expect(id(page, "bw-pack-do")).toBeFocused();
  await page.waitForTimeout(500);
  await press(page, "a");
  await expect(page.locator(".deck-overlays, [role=dialog]").first()).toContainText("Builder's Delight");
});

test("the site is away: said on the screen, Try again has the cursor", async ({ page }) => {
  await deck(page, "/deck/browse", { off: "offline" });
  await expect(page.getByTestId("browse-trouble")).toContainText("No connection to kiln.nexus");
  await expect(id(page, "bw-again")).toBeFocused();
  await seed(page, { off: null });
  await page.waitForTimeout(500);
  await press(page, "a");
  await expect(page.getByTestId("browse-card").first()).toBeVisible();
});

test("a mod from the site leads from the Deck's Mods list to its page and its versions, and back", async ({ page }) => {
  await deck(page, "/deck/browse/mod/weather-plus");
  await id(page, "bw-show").click();
  await expect(page.getByTestId("deck-home")).toBeVisible();
  // (a press right after a dialog of updates opens does nothing: src/deck/settle.ts)
  await page.waitForTimeout(700);
  await id(page, "mi-versions").click();
  await expect(id(page, "bw-tab-versions")).toHaveAttribute("aria-pressed", "true");
});

test("the Deck also respects the site's wait before retrying", async ({ page }) => {
  await deck(page, "/deck/browse", { off: "wait", retryAfter: 3 });
  const retry = id(page, "bw-again");
  await expect(retry).toBeDisabled();
  await press(page, "a");
  await expect(retry).toBeEnabled();
  expect(await calls(page, "mod_browse_open")).toHaveLength(1);
  await expect(retry).toBeFocused();
});

test("Deck players can send a private report and return to the mod", async ({ page }) => {
  const left = await deck(page, "/deck/browse/mod/busy-hands", { bugReports: "on" });
  await id(page, "bw-bug").click();
  const form = page.getByRole("dialog", { name: "Report a bug" });
  await expect(id(page, "bw-bug-send")).toBeDisabled();
  await form.locator("input").first().fill("Missing item");
  await form.locator("textarea").fill("Open the bag");
  await id(page, "bw-bug-send").click();
  await expect(form.getByRole("status")).toContainText("Report sent");
  expect((await calls(page, "mod_browse_feedback")).filter(c => c.args.report)).toHaveLength(1);
  await press(page, "b");
  await expect(form).toHaveCount(0);
  await expect(id(page, "bw-bug")).toBeVisible();
  expect(left).toEqual([]);
});

test("Deck offers phone sign-in before a bug report", async ({ page }) => {
  await deck(page, "/deck/browse/mod/busy-hands", { bugReports: "signed-out" });
  await id(page, "bw-bug").click();
  await expect(page.getByTestId("deck-qr")).toBeVisible();
  expect((await calls(page, "mod_browse_feedback")).filter(c => c.args.report)).toHaveLength(0);
});
