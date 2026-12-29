// What the Mods lists know of Browse: the Add menu, the sign of a mod from the site, its name as the way to its page,
// Other versions, and the way back; on a server's Mods page too.
import { expect, test } from "@playwright/test";
import { calls, open, ready } from "./browse";

for (const look of ["new", "classic"] as const) {
  test(`${look}: Add opens a menu with Browse mods first and Add from a file second; Escape gives the focus back`, async ({ page }) => {
    await open(page, { path: "/", look });
    const add = page.getByTestId("mods-add");
    await add.focus();
    await page.keyboard.press("Enter");
    const menu = page.getByTestId("mods-add-menu");
    await expect(menu.getByRole("menuitem")).toContainText(["Browse mods", "Add from a file"]);
    await expect(menu.getByTestId("mods-add-browse")).toBeFocused();
    // Either the mods list or the launcher frame may finish scrolling after the menu opens.
    await page.locator(".k-mod").first().dispatchEvent("scroll");
    await page.locator(".k-app").dispatchEvent("scroll");
    await expect(menu).toBeVisible();
    await page.keyboard.press("Escape");
    await expect(menu).toHaveCount(0);
    await expect(add).toBeFocused();
    await page.keyboard.press("Enter");
    await page.keyboard.press("Enter");
    await expect(page.getByRole("heading", { level: 1, name: "Browse" })).toBeVisible();
    await ready(page);
    await expect(page.getByTestId("browse-place")).toHaveAttribute("data-place", "profile/ember-run");
  });

  test(`${look}: a mod from the site shows it, its name opens its page, Other versions opens those`, async ({ page }) => {
    await open(page, { path: "/", look });
    const row = page.locator(".k-mod").filter({ has: page.locator('[data-mod-key$="weather-plus"]') });
    const sign = row.getByTestId("row-home");
    await expect(sign).toHaveAccessibleName("Weather Plus is from kiln.nexus. Open its page");
    // one from elsewhere shows nothing
    await expect(page.locator(".k-mod").filter({ has: page.locator('[data-mod-key$="more-hotbars"]') }).getByTestId("row-home")).toHaveCount(0);
    await row.locator(".k-mod-name").click();
    const details = page.getByTestId("mod-details");
    await expect(details.getByTestId("details-from")).toContainText("From kiln.nexus");
    await details.getByTestId("details-versions").click();
    await expect(page.getByTestId("browse-tab-versions")).toBeVisible();
    await expect(page.getByTestId("browse-mod")).toHaveAttribute("data-mod", "weather-plus");
    await page.getByTestId("browse-back").click();
    await row.locator(".k-mod-name").click();
    await details.getByTestId("details-home").click();
    await expect(page.getByTestId("browse-tab-about")).toBeVisible();
    await page.getByTestId("browse-back").click();
    await sign.click();
    await expect(page.getByTestId("browse-mod")).toHaveAttribute("data-mod", "weather-plus");
    // and back to the list, with its details open
    await page.getByTestId("browse-show").click();
    await expect(details).toHaveAttribute("data-mod-key", /weather-plus/);
  });
}

test("the Mods list asks only this PC which mods have a page", async ({ page }) => {
  const left = await open(page, { path: "/" });
  await expect(page.getByTestId("row-home").first()).toBeVisible();
  expect([...new Set((await calls(page)).map((c) => c.command))]).toEqual(["mod_browse_pages"]);
  expect(left).toEqual([]);
});

test("a server's Mods page: Add leads to Browse with that server picked, and a mod's page leads back to its row", async ({ page }) => {
  await open(page, { path: "/servers/lab/mods", seed: { marks: { "server/lab fps-unlock": { have: "installed", version: "2.0.0", versionId: "mv_fpsunlock200", update: false, on: false } } } });
  await page.getByTestId("server-mods-add").click();
  await page.getByTestId("mods-add-browse").click();
  await expect(page.getByTestId("browse-place")).toHaveAttribute("data-place", "server/lab");
  const card = page.locator('[data-testid="browse-card"][data-mod="fps-unlock"]');
  await expect(card.getByTestId("browse-do")).toHaveAttribute("data-state", "installed");
  await card.getByRole("link").click();
  await page.getByTestId("browse-show").click();
  await expect(page).toHaveURL(/servers\/lab\/mods/);
  await expect(page.getByRole("complementary", { name: "Selected mod" })).toContainText("fps-unlock");
});

test("the header's own Browse goes to the profile in use, whatever a server's page picked before", async ({ page }) => {
  await open(page, { path: "/servers/lab/mods" });
  await page.getByTestId("server-mods-add").click();
  await page.getByTestId("mods-add-browse").click();
  await expect(page.getByTestId("browse-place")).toHaveAttribute("data-place", "server/lab");
  await page.goto("/?look=new#/");
  await page.locator(".k-splash").waitFor({ state: "detached" }).catch(() => {});
  await page.getByTestId("mods-add").click();
  await page.getByTestId("mods-add-browse").click();
  await expect(page.getByTestId("browse-place")).toHaveAttribute("data-place", "profile/ember-run");
});

test("the command palette finds Browse, and the Nexus page goes by its own name beside it", async ({ page }) => {
  await open(page, { path: "/" });
  await page.keyboard.press("Control+k");
  const box = page.getByTestId("command-palette").getByRole("combobox");
  await box.fill("browse");
  await expect(page.getByRole("option", { name: /^Browse/ }).first()).toBeVisible();
  await box.fill("nexus mods");
  await expect(page.getByRole("option", { name: /Nexus Mods/ }).first()).toBeVisible();
});
