// The pages of Browse over the launcher's real commands and the real site program on one computer: started by
// scripts/site-e2e.mjs --page (site::e2e s18), skipped without it. The rest of the launcher is the mock; what the mock
// guesses about the site's answers is checked here. The tests share one profile and one site, so they run in order.
import { expect, test, type Page } from "@playwright/test";
import { card, doOf, names, says } from "./browse";

const AT = process.env.KILN_BROWSE_REAL;
test.skip(!AT, "only with the local site: scripts/site-e2e.mjs --page");
test.describe.configure({ mode: "serial" });

async function ask(command: string, args: unknown = {}) {
  const r = await fetch(`http://${AT}/`, { method: "POST", body: JSON.stringify({ command, args }) });
  return (await r.json()) as { ok: unknown } | { error: unknown };
}
const said = async <T,>(command: string, args: unknown = {}) => {
  const r = await ask(command, args);
  if ("error" in r) throw new Error(`${command}: ${JSON.stringify(r.error)}`);
  return r.ok as T;
};
const mods = () => said<string[]>("run_mods");

let stop = () => {};
/** The page, its commands answered by the launcher's own; what those send comes to it as the window's events. */
async function go(page: Page, path: string) {
  await page.route("**/*", (route) => (/^(data:|blob:|https?:\/\/(localhost|127\.0\.0\.1)[:/])/.test(route.request().url()) ? route.continue() : route.abort()));
  await page.exposeFunction("__kilnBrowseReal", ask);
  await page.goto(`/?look=new#${path}`);
  await page.locator(".k-splash").waitFor({ state: "detached", timeout: 45_000 });
  let seen = (await said<unknown[]>("run_events", { since: 0 })).length, on = true;
  const pump = (async () => {
    while (on) {
      const news = await said<{ event: string; payload: unknown }[]>("run_events", { since: seen });
      seen += news.length;
      for (const n of news) await page.evaluate(({ event, payload }) => (window as unknown as { __kilnMock: { emit: (n: string, v: unknown) => void } }).__kilnMock.emit(event, payload), n).catch(() => {});
      await new Promise((r) => setTimeout(r, 50));
    }
  })();
  stop = () => { on = false; void pump.catch(() => {}); };
}
test.afterEach(() => stop());

test("the list: what fits this Kiln, the counts, the search", async ({ page }) => {
  test.setTimeout(120_000);
  await go(page, "/browse");
  await expect(card(page, "wall-lantern")).toBeVisible({ timeout: 45_000 });
  expect((await names(page)).sort()).toEqual(["fancy-lamps", "lamp-clock", "oil-lamps", "wall-lantern"]);
  await expect(says(card(page, "oil-lamps"))).toHaveText("Installed");
  await expect(says(card(page, "wall-lantern"))).toHaveText("Install");
  await expect(card(page, "wall-lantern")).toContainText("Wall Lantern");
  await expect(card(page, "wall-lantern")).toContainText("Kiln mod");
  // the kinds come from the site, with how many there are
  await expect(page.getByTestId("browse-filter-panel")).toContainText(/Kiln mod\s*4/);
  await page.getByTestId("browse-search").fill("clock");
  await expect.poll(() => names(page)).toEqual(["lamp-clock"]);
  await page.getByTestId("browse-search").fill("nothing like it");
  await expect(page.getByTestId("browse-nothing")).toBeVisible();
  await expect(page.getByTestId("browse-trouble")).toHaveCount(0);
});

test("a mod for a newer Kiln says so, and its window opens with the site's word", async ({ page }) => {
  await go(page, "/browse");
  await expect(card(page, "wall-lantern")).toBeVisible();
  await page.getByRole("button", { name: "Remove Works with my Kiln" }).click();
  await expect(says(card(page, "later-lamps"))).toHaveText("Update Kiln first");
  await doOf(card(page, "later-lamps")).click();
  const window = page.getByRole("dialog").filter({ has: page.getByTestId("install-window") });
  await expect(window).toContainText("Later Lamps");
  await page.waitForTimeout(700); // (in its first moment the window takes no key)
  await page.keyboard.press("Escape");
  await expect(window).toHaveCount(0);
  // one that needs another mod names it before anything is loaded
  await doOf(card(page, "fancy-lamps")).click();
  await expect(window).toContainText(/wall.lantern/i);
  expect(await mods()).toEqual(["oil-lamps 1.0.0"]);
});

test("one press installs, and the profile has it", async ({ page }) => {
  await go(page, "/browse");
  await expect(says(card(page, "wall-lantern"))).toHaveText("Install");
  await doOf(card(page, "wall-lantern")).click();
  await expect(doOf(card(page, "wall-lantern"))).toHaveAttribute("data-state", "installed", { timeout: 30_000 });
  await expect(page.locator(".k-toast").filter({ hasText: "Wall Lantern" })).toBeVisible();
  await doOf(card(page, "lamp-clock")).click();
  await expect(doOf(card(page, "lamp-clock"))).toHaveAttribute("data-state", "installed", { timeout: 30_000 });
  expect((await mods()).sort()).toEqual(["lamp-clock 1.0.0", "oil-lamps 1.0.0", "wall-lantern 1.0.0"]);
});

test("a newer version shows as Update, and one press takes it in", async ({ page }) => {
  await said("run_publish", { slug: "lamp-clock", title: "Lamp Clock", version: "1.1.0", range: ">=0.2.0", side: "client", mods: [{ id: "lamp-clock" }] });
  await go(page, "/browse");
  await expect(says(card(page, "lamp-clock"))).toHaveText("Update 1.1.0", { timeout: 20_000 });
  await doOf(card(page, "lamp-clock")).click();
  await expect(doOf(card(page, "lamp-clock"))).toHaveAttribute("data-state", "installed", { timeout: 30_000 });
  expect(await mods()).toContain("lamp-clock 1.1.0");
});

test("a mod's page: its versions and what fits, its changelog, an older version that stays", async ({ page }) => {
  await go(page, "/browse/mod/wall-lantern");
  const hero = page.getByTestId("browse-mod");
  await expect(hero.getByRole("heading", { level: 1 })).toHaveText("Wall Lantern");
  await expect(says(hero)).toHaveText("Installed");
  await expect(page.getByRole("complementary", { name: "Facts about it" })).toContainText("1.0.0");
  await expect(page.getByTestId("browse-checks")).toBeVisible();
  await page.getByRole("tab", { name: /^Changelog/ }).click();
  await expect(page.getByRole("tabpanel")).toContainText("Version 1.0.0.");
  await page.getByRole("tab", { name: /^Versions/ }).click();
  const rows = page.getByTestId("browse-version");
  await expect(rows).toHaveCount(2);
  await expect(rows.first()).toContainText("Works with your Kiln");
  await rows.nth(1).getByTestId("browse-version-do").click();
  // 1.0.0 is there: the install window opens, says so and offers to stay on the older one
  const window = page.getByRole("dialog").filter({ has: page.getByTestId("install-window") });
  await expect(window.getByTestId("mi-row")).toHaveAttribute("data-row", "newer");
  await window.getByText("Stay on this version").click();
  await page.waitForTimeout(700);
  await window.getByTestId("mi-use").click();
  await expect.poll(mods, { timeout: 30_000 }).toContain("wall-lantern 0.9.0");
  await expect(window).toHaveCount(0);
  await expect(page.locator('[data-testid="browse-version"][data-here]')).toHaveAttribute("data-version", "0.9.0");
  await expect(says(hero)).toHaveText("Installed");
});

test("a modpack: found, opened, with its mods and versions", async ({ page }) => {
  await go(page, "/browse?tab=packs");
  await page.getByRole("tab", { name: "Modpacks" }).click();
  const pack = page.getByTestId("browse-pack").first();
  await expect(pack).toContainText("Evening");
  await expect(pack).toContainText("Lamps for a long evening.");
  await expect(pack).toContainText("1 mod");
  await pack.getByRole("link").first().click();
  await expect(page.getByTestId("browse-pack-page").getByRole("heading", { level: 1 })).toHaveText("Evening");
  await page.getByRole("tab", { name: /^Mods/ }).click();
  await expect(page.getByRole("tabpanel")).toContainText(/oil.lamps/i);
  await page.getByRole("tab", { name: /^Versions/ }).click();
  await expect(page.getByRole("tabpanel")).toContainText("1.0.0");
});

test("the site goes away: what it said before stays with its age, a new question says what is wrong", async ({ page }) => {
  await said("run_later", { minutes: 120 }); // (what was asked a minute ago is no old answer)
  await said("run_fault", { side: "api", match: "/", kind: "503", times: 200 });
  try {
    await go(page, "/browse");
    await expect(card(page, "wall-lantern")).toBeVisible({ timeout: 30_000 });
    await expect(page.getByTestId("browse-old")).toContainText("kiln.nexus has a problem");
    await expect(page.getByTestId("browse-old")).toContainText("2 h ago");
    await page.getByTestId("browse-search").fill("never asked before");
    await expect(page.getByTestId("browse-trouble")).toHaveAttribute("data-why", "server");
    await expect(page.getByTestId("browse-nothing")).toHaveCount(0);
    await said("run_clear");
    await page.getByTestId("browse-retry").click();
    await expect(page.getByTestId("browse-nothing")).toBeVisible({ timeout: 20_000 });
  } finally { await said("run_clear"); }
});
