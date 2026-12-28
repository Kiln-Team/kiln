// Modpacks in Browse: their own search, sorting and filters, a pack's page, Install through the launcher's pack window,
// and a pack onto a server through the server's own window.
import { expect, test } from "@playwright/test";
import { calls, open, ready } from "./browse";

const PACK = "/browse/pack/builders-delight";

test("Modpacks are a tab of their own: search, sort, size, tags and servers", async ({ page }) => {
  await open(page);
  await ready(page);
  await page.getByRole("tab", { name: "Modpacks" }).click();
  const packs = page.getByTestId("browse-pack");
  await expect(packs.first()).toBeVisible();
  // (a pack gets a profile of its own: there is no place to pick)
  await expect(page.getByTestId("browse-place")).toHaveCount(0);
  await page.getByTestId("browse-search").fill("wild");
  await expect(packs).toHaveCount(1);
  await expect(packs).toContainText("Wild Hunt");
  await expect(packs).toContainText("5 mods");
  await page.getByTestId("browse-clear").click();
  await page.getByText("Also for servers", { exact: true }).click();
  await expect.poll(async () => (await calls(page, "mod_browse_packs")).at(-1)!.args.query).toMatchObject({ server: true });
  await expect(packs.filter({ hasText: "Admin's Toolbox" })).toHaveCount(1);
  await expect(packs.filter({ hasText: "First Steps" })).toHaveCount(0);
  await page.getByTestId("browse-sort").click();
  await page.getByRole("menu", { name: "Sort by" }).getByText("Most installed").click();
  await expect.poll(async () => (await calls(page, "mod_browse_packs")).at(-1)!.args.query).toMatchObject({ sort: "installs" });
  // the mods tab kept its own words
  await page.getByRole("tab", { name: "Mods", exact: true }).click();
  await expect(page.getByTestId("browse-search")).toHaveValue("");
});

test("a pack's page: its text, five of its mods beside it and all of them in their tab, its versions", async ({ page }) => {
  await open(page, { path: PACK });
  await expect(page.getByTestId("browse-pack-page").getByRole("heading", { level: 1 })).toHaveText("Builder's Delight");
  const side = page.getByRole("complementary", { name: "Facts about it" });
  await expect(side.getByTestId("browse-pack-mod")).toHaveCount(5);
  await page.getByTestId("browse-pack-all").click();
  const all = page.getByTestId("browse-tab-mods").getByTestId("browse-pack-mod");
  await expect(all).toHaveCount(6);
  await expect(side.getByTestId("browse-pack-mod")).toHaveCount(0);
  await expect(side).toContainText("Details");
  await page.getByRole("tab", { name: "Versions" }).click();
  await expect(page.getByTestId("browse-pack-version")).toHaveCount(3);
  await expect(page.getByTestId("browse-pack-version").first()).toContainText("Two mods joined");
  // a mod of the pack has its page here
  await page.getByRole("tab", { name: /^Mods/ }).click();
  await all.first().getByRole("button").click();
  await expect(page.getByTestId("browse-mod")).toBeVisible();
  await page.getByTestId("browse-back").click();
  await expect(page.getByTestId("browse-pack-page")).toBeVisible();
});

test("a mod for adults has its label in the pack's list and in the pack window", async ({ page }) => {
  await open(page, { path: "/browse/pack/spellbound?tab=mods" });
  const mods = page.getByTestId("browse-tab-mods").getByTestId("browse-pack-mod");
  await expect(mods).toHaveCount(5);
  await expect(mods.filter({ hasText: "Velvet Wardrobe" }).getByTestId("adult-chip")).toHaveText("Adult");
  await expect(page.getByTestId("adult-chip")).toHaveCount(1);
  await page.getByTestId("browse-pack-do").click();
  await page.getByRole("dialog").getByTestId("crucible-mods-toggle").click();
  const list = page.getByRole("dialog").getByTestId("crucible-mods");
  await expect(list.locator("li").filter({ hasText: "Velvet Wardrobe" }).getByTestId("crucible-mod-adult")).toHaveText("Adult");
  await expect(list.getByTestId("crucible-mod-adult")).toHaveCount(1);
});

test("a pack with many mods still shows its details beside it", async ({ page }) => {
  await open(page, { path: "/browse/pack/long-winter" });
  const side = page.getByRole("complementary", { name: "Facts about it" });
  await expect(side.getByTestId("browse-pack-mod")).toHaveCount(5);
  await expect(page.getByTestId("browse-pack-all")).toHaveText(/^All \d+ mods$/);
  await expect(side.getByRole("heading", { name: "Details" })).toBeInViewport();
});

test("Install opens the launcher's own pack window with this pack", async ({ page }) => {
  await open(page, { path: PACK });
  await page.getByTestId("browse-pack-do").click();
  const window = page.getByRole("dialog");
  await expect(window).toContainText("Builder's Delight");
  await expect(window).toContainText("Mortar");
  await page.keyboard.press("Escape");
  await expect(window).toHaveCount(0);
  await expect(page.getByTestId("browse-pack-page")).toBeVisible();
});

test("a pack with a server part goes onto a server through that server's own window; others don't offer it", async ({ page }) => {
  await open(page, { path: "/browse/pack/admins-toolbox" });
  await page.getByTestId("browse-pack-server").click();
  const servers = page.getByTestId("browse-pack-servers");
  await expect(servers.getByRole("menuitem")).toContainText(["Lab server"]);
  await servers.getByText("Lab server").click();
  await expect(page).toHaveURL(/servers\/lab\/mods\?pack=pv_browse/);
  // (which pack that window shows is the launcher's own mock's business; it was asked for this one, and no code was typed)
  const window = page.getByRole("dialog");
  await expect(window).toBeVisible();
  await page.keyboard.press("Escape");
  await expect(window).toHaveCount(0);
  await expect(page).toHaveURL(/servers\/lab\/mods$/);
  await open(page, { path: PACK });
  await expect(page.getByTestId("browse-pack-do")).toBeVisible();
  await expect(page.getByTestId("browse-pack-server")).toHaveCount(0);
});
