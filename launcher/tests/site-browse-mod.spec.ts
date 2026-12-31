// A mod's page in Browse: its text (shown, never run), pictures with their viewer, versions and the older one that stays,
// the changelog, what stands beside it, and the ways out.
import { expect, test } from "@playwright/test";
import { calls, doOf, inProfile, open, opened, says } from "./browse";

const PAGE = "/browse/mod/busy-hands";

test("everything a player looks for is on the page: makers, numbers, what it needs, what the checks found, links", async ({ page }) => {
  const left = await open(page, { path: PAGE });
  const hero = page.getByTestId("browse-mod");
  await expect(hero.getByRole("heading", { level: 1 })).toHaveText("Busy Hands");
  await expect(hero).toContainText("by Frostdev");
  await expect(says(hero)).toHaveText("Install");
  await expect(page.getByRole("tab")).toHaveText([/^Description/, /^Pictures/, /^Versions/, /^Changelog/]);
  await expect(page.getByTestId("browse-needs").getByRole("link")).toHaveText("Ember UI Library");
  await expect(page.getByTestId("browse-needs")).toContainText("Installs along with it");
  await expect(page.getByTestId("browse-checks")).not.toContainText(/safe/i);
  const side = page.getByRole("complementary", { name: "Facts about it" });
  for (const fact of ["Runs on", "Version", "Mod API", "Game update", "Download", "Published", "Updated", "Licence"]) await expect(side.locator("dt").filter({ hasText: new RegExp(`^${fact}$`) })).toHaveCount(1);
  await expect(side).toContainText("Made by");
  // both open the mod's page on the site, in the browser
  await page.getByTestId("browse-site").click();
  await page.getByTestId("browse-report").click();
  await expect.poll(() => opened(page)).toEqual(["https://kiln.nexus/mods/busy-hands", "https://kiln.nexus/mods/busy-hands"]);
  // what it needs opens here
  await page.getByTestId("browse-needs").getByRole("link").click();
  await expect(hero).toHaveAttribute("data-mod", "ember-ui");
  await page.getByTestId("browse-back").click();
  await expect(hero).toHaveAttribute("data-mod", "busy-hands");
  expect(left).toEqual([]);
});

test("a mod's optional files stand on its page, and Install opens the window to pick them", async ({ page }) => {
  await open(page, { path: "/browse/mod/cozy-camp" });
  const files = page.getByTestId("browse-files");
  await expect(files.getByRole("heading")).toHaveText("Optional files");
  await expect(files.getByRole("listitem")).toHaveCount(6);
  await expect(files.getByRole("listitem").first()).toContainText(/More cats.*Three more, and none of them listens\..*8\.0 MB/);
  await expect(files.getByRole("listitem").first()).not.toContainText("Get it by hand");
  await expect(files.getByRole("listitem").last()).toContainText(/Rug patterns.*Get it by hand/);
  await doOf(page.getByTestId("browse-mod")).click();
  const picker = page.getByTestId("install-window");
  await expect(picker.getByTestId("mi-file")).toHaveCount(5);
  await expect(picker.getByTestId("mi-by-hand")).toBeVisible();
  await picker.getByTestId("mi-file").filter({ hasText: "Cat baskets" }).click();
  await page.getByTestId("mi-go").click();
  await expect(picker).toHaveCount(0);
  expect(await inProfile(page, "cozy-camp-baskets")).toBeTruthy();
  expect(await inProfile(page, "cozy-camp-cats")).toBeTruthy();
});

test("a mod's add-ons are on its page: what each is, whose, and its own Install; each leads back to its main mod", async ({ page }) => {
  await open(page, { path: "/browse/mod/weather-plus", seed: { addonOf: { "velvet-wardrobe": "weather-plus" } } });
  await page.getByRole("tab", { name: /^Add-ons/ }).click();
  const tab = page.getByTestId("browse-tab-addons");
  await expect(tab).toContainText("Extras for Weather Plus. Each is a mod of its own and works only with it.");
  const row = (slug: string) => tab.locator(`[data-testid="browse-addon"][data-mod="${slug}"]`);
  await expect(tab.getByTestId("browse-addon")).toHaveCount(3);
  await expect(row("deep-winter")).toContainText("Snow that settles on roofs");
  await expect(row("deep-winter").locator(".k-bw-version-facts > span")).toHaveText(["1.0.0", /MB$/, "by Wren"]);
  await expect(row("whispering-shroud")).toContainText("Beta");
  await expect(row("velvet-wardrobe").getByTestId("adult-chip")).toHaveText("Adult");
  // the same button as on a card: it goes to the place named at the top, and stays on this page
  await expect(says(row("deep-winter"))).toHaveText("Install");
  await doOf(row("deep-winter")).click();
  await expect(doOf(row("deep-winter"))).toHaveAttribute("data-state", "installed");
  await expect(says(row("deep-winter"))).toHaveText("Installed");
  expect(await inProfile(page, "deep-winter")).toBe("1.0.0");
  await expect(page.getByTestId("browse-mod")).toHaveAttribute("data-mod", "weather-plus");

  await row("deep-winter").getByRole("link", { name: "Deep Winter" }).click();
  await expect(page.getByTestId("browse-mod")).toHaveAttribute("data-mod", "deep-winter");
  await expect(page.getByRole("tab", { name: /^Add-ons/ })).toHaveCount(0);
  await expect(page.getByTestId("browse-main")).toHaveText("Add-on for Weather Plus");
  await page.getByTestId("browse-main").click();
  await expect(page.getByTestId("browse-mod")).toHaveAttribute("data-mod", "weather-plus");
  await expect(page.getByTestId("browse-main")).toHaveCount(0);
});

test("Adult add-ons follow the list's switch", async ({ page }) => {
  await page.addInitScript(() => localStorage.setItem("kiln.browse", JSON.stringify({ shape: "grid", hideAdult: true })));
  await open(page, { path: "/browse/mod/weather-plus?tab=addons", seed: { addonOf: { "velvet-wardrobe": "weather-plus" } } });
  await expect(page.getByTestId("browse-addon")).toHaveCount(2);
  await expect(page.getByRole("tab", { name: /^Add-ons/ })).toContainText("2");
  await expect(page.getByTestId("adult-chip")).toHaveCount(0);
});

test("a site that knows no add-ons: neither page says anything of them", async ({ page }) => {
  await open(page, { path: "/browse/mod/weather-plus?tab=addons", seed: { addonOf: null } });
  await expect(page.getByTestId("browse-tab-about")).toBeVisible();
  await expect(page.getByRole("tab")).toHaveText([/^Description/, /^Pictures/, /^Versions/, /^Changelog/]);
  await page.goto("/?look=new#/browse/mod/deep-winter");
  await expect(page.getByTestId("browse-mod")).toHaveAttribute("data-mod", "deep-winter");
  await expect(page.getByTestId("browse-main")).toHaveCount(0);
});

test("the maker's text is shown, never run: tags, scripts, pictures from elsewhere and odd links stay words", async ({ page }) => {
  const evil = "# Hello <img src=x onerror=\"window.__ran = 1\">\n\n<script>window.__ran = 2</script>\n\n![pixel](https://tracker.example/p.png) and [go](javascript:window.__ran=3) and [file](file:///etc/passwd) and [web](https://example.com/a)\n\n<!-- hidden **note** -->Seen.\n";
  const left = await open(page, { path: "/browse/mod/map-pins", seed: { body: { "map-pins": evil } } });
  const text = page.getByTestId("browse-tab-about");
  await expect(text.getByRole("heading")).toHaveText("Hello");
  await expect(text).toContainText("Seen.");
  await expect(text).not.toContainText("hidden");
  await expect(text.locator("img, script, iframe, a")).toHaveCount(0);
  // the two web addresses are links that open the browser; the others are plain words
  await expect(text.getByRole("button")).toHaveText(["pixel", "web"]);
  await text.getByRole("button", { name: "web" }).click();
  await expect.poll(() => opened(page)).toEqual(["https://example.com/a"]);
  expect(await page.evaluate(() => (window as unknown as { __ran?: number }).__ran)).toBeUndefined();
  expect(left).toEqual([]);
});

test("pictures: the viewer goes with the arrow keys, round the end; Escape closes it alone", async ({ page }) => {
  await open(page, { path: PAGE });
  await page.getByRole("tab", { name: /Pictures/ }).click();
  const shots = page.getByTestId("browse-shot");
  await expect(shots.first()).toBeVisible();
  const n = await shots.count();
  expect(n).toBeGreaterThan(1);
  await shots.first().click();
  const viewer = page.getByTestId("browse-viewer");
  await expect(viewer).toContainText(`1 of ${n}`);
  await page.keyboard.press("ArrowRight");
  await expect(viewer).toContainText(`2 of ${n}`);
  await page.keyboard.press("ArrowLeft");
  await page.keyboard.press("ArrowLeft");
  await expect(viewer).toContainText(`${n} of ${n}`);
  await page.keyboard.press("Escape");
  await expect(viewer).toHaveCount(0);
  await expect(page.getByTestId("browse-mod")).toBeVisible();
  await expect(shots.first()).toBeFocused();
});

test("versions: what each is, which fits, and the one that is here; the newest installs at once", async ({ page }) => {
  await open(page, { path: "/browse/mod/night-sky?tab=versions" });
  const rows = page.getByTestId("browse-version");
  await expect(rows.first()).toContainText("0.9.4");
  await expect(rows.first()).toContainText("Works with your Kiln");
  await expect(rows.first()).toContainText(/Mod API/);
  await expect(rows.first()).toContainText(/MB|KB/);
  const here = page.locator('[data-testid="browse-version"][data-here]');
  await expect(here).toHaveAttribute("data-version", "0.9.0");
  await expect(here).toContainText("You have this");
  await expect(here.getByTestId("browse-version-do")).toHaveCount(0);
  await rows.first().getByTestId("browse-version-do").click();
  await expect(page.locator('[data-testid="browse-version"][data-here]')).toHaveAttribute("data-version", "0.9.4");
  expect((await calls(page, "mod_browse_install")).at(-1)!.args).toMatchObject({ stay: false, target: { kind: "profile", id: "ember-run" } });
  expect(await inProfile(page, "night-sky")).toBe("0.9.4");
});

for (const stays of [false, true]) {
  test(`an older version is asked about first; ${stays ? "it stays on it when the player says so" : "it only stays when the player says so"}`, async ({ page }) => {
    await open(page, { path: "/browse/mod/lantern-glow?tab=versions" });
    const old = page.getByTestId("browse-version").nth(1);
    const version = (await old.getAttribute("data-version"))!;
    await old.getByTestId("browse-version-do").click();
    const ask = page.getByRole("dialog", { name: `Install the older ${version}?` });
    await expect(ask).toContainText(`Ember run gets Lantern Glow ${version}. The newest version is 1.2.0.`);
    await expect(ask).toContainText("The next update takes it to 1.2.0.");
    if (stays) {
      await ask.getByText("Stay on this version").click();
      await expect(ask).toContainText("Kiln leaves it alone until you say otherwise.");
    }
    await page.getByTestId("browse-older-go").click();
    await expect(page.locator('[data-testid="browse-version"][data-here]')).toHaveAttribute("data-version", version);
    expect((await calls(page, "mod_browse_install")).at(-1)!.args).toMatchObject({ stay: stays });
    await expect(says(page.getByTestId("browse-mod"))).toHaveText(stays ? "Installed" : "Update 1.2.0");
  });
}

test("an older version waiting for the game carries Stay without pinning the current copy", async ({ page }) => {
  await open(page, { path: "/browse/mod/lantern-glow?tab=versions", seed: { waits: ["lantern-glow"] } });
  await page.getByTestId("browse-version-do").nth(1).click();
  await page.getByRole("dialog").getByText("Stay on this version").click();
  await page.getByTestId("browse-older-go").click();
  await expect(doOf(page.getByTestId("browse-mod"))).toHaveAttribute("data-state", "waiting");
  expect((await calls(page, "mod_browse_install")).at(-1)!.args).toMatchObject({ stay: true, version: "mv_lanternglow110" });
  expect(await inProfile(page, "lantern-glow")).toBeNull();
  await expect(page.locator(".k-toast").filter({ hasText: /couldn't keep/ })).toHaveCount(0);
});

test("the install window keeps an older version on the chosen server only after the server accepts it", async ({ page }) => {
  await page.addInitScript(() => {
    Object.assign(window, { __kilnInstallSeed: { links: { cases: {
      "kiln://crucible/mod/lantern-glow/mv_lanternglow110": {
        look: { title: "Lantern Glow", version: "1.1.0" },
        mod: { kind: "kiln", id: "lantern-glow", version: "1.1.0" },
        views: { "server/lab": { row: "newer", have: "1.2.0" } },
      },
    } } } });
  });
  await open(page, { path: "/browse/mod/lantern-glow?tab=versions", seed: { marks: {
    "server/lab lantern-glow": { have: "installed", version: "1.2.0", versionId: "mv_lanternglow120" },
  } } });
  await page.getByTestId("browse-place").click();
  await page.getByTestId("browse-place-list").getByText("Lab server").click();
  await expect(page.getByTestId("browse-version").first()).toHaveAttribute("data-here", "");
  await page.getByTestId("browse-version").nth(1).getByTestId("browse-version-do").click();
  await expect(page.getByTestId("mi-into-server-lab")).toHaveAttribute("aria-pressed", "true");
  await expect(page.getByTestId("mi-row")).toHaveAttribute("data-row", "newer");
  await page.getByTestId("mi-stay").getByText("Stay on this version").click();
  await page.getByTestId("mi-use").click();
  const stop = page.getByRole("button", { name: "Stop, install, start again" });
  await expect.poll(async () => {
    if (await stop.isVisible()) await stop.click();
    return page.evaluate(() => (window as unknown as { __kilnInstallMock: { calls: () => { command: string; args: Record<string, unknown> }[] } })
      .__kilnInstallMock.calls().filter((x) => ["mod_install_added", "mod_updates_set"].includes(x.command))
      .map((x) => x.args.server ?? x.args.change));
  }, { timeout: 30_000 }).toEqual(["lab", { what: "mod", kind: "kiln", id: "lantern-glow", choice: "stay" }]);
  expect(await inProfile(page, "lantern-glow")).toBeNull();
});

test("a newer copy is there: the install window alone asks, and keeps the older version when the player says so", async ({ page }) => {
  await open(page, { path: "/browse/mod/lantern-glow?tab=versions" });
  const hero = page.getByTestId("browse-mod");
  await doOf(hero).click();
  await expect(doOf(hero)).toHaveAttribute("data-state", "installed");
  const old = page.getByTestId("browse-version").nth(1);
  const version = (await old.getAttribute("data-version"))!;
  await old.getByTestId("browse-version-do").click();
  const window = page.getByRole("dialog");
  await expect(window).toHaveCount(1);
  await expect(window.getByTestId("mi-row")).toHaveAttribute("data-row", "newer");
  const stay = window.getByTestId("mi-stay");
  await expect(stay.getByRole("switch")).not.toBeChecked();
  await expect(stay).toContainText("The next update takes it to 1.2.0.");
  await stay.getByText("Stay on this version").click();
  await expect(stay).toContainText("Kiln leaves it alone until you say otherwise.");
  await page.waitForTimeout(700); // (the window's own guard against a press that was meant for the page)
  await window.getByTestId("mi-use").click();
  await expect(window).toHaveCount(0);
  await expect(page.locator('[data-testid="browse-version"][data-here]')).toHaveAttribute("data-version", version);
  await expect(says(hero)).toHaveText("Installed");
  // the next window of a mod offers it only for an older version
  await page.goto("/?look=new#/browse/mod/velvet-wardrobe");
  await doOf(page.getByTestId("browse-mod")).click();
  await expect(page.getByTestId("install-window")).toContainText("Velvet Wardrobe");
  await expect(page.getByTestId("mi-row")).toBeAttached();
  await expect(page.getByTestId("mi-stay")).toHaveCount(0);
});

test("the changelog has every version, newest first, and says when one has nothing or didn't load", async ({ page }) => {
  await open(page, { path: `${PAGE}?tab=changes` });
  const all = page.getByTestId("browse-change");
  await expect(all.first()).toContainText("1.4.0");
  await expect(all.first().locator("li").first()).toContainText("New: a slider");
  await expect(all.nth(2)).toContainText("Its makers wrote nothing about this version.");
});

test("a long name and a mod with nothing keep the page whole at 900 px and at 1920", async ({ page }) => {
  for (const width of [900, 1920]) {
    await page.setViewportSize({ width, height: 860 });
    for (const slug of ["the-extraordinarily-complete-overhaul", "a", "yun-shan-jian-zhu"]) {
      await open(page, { path: `/browse/mod/${slug}` });
      const h1 = page.getByTestId("browse-mod").getByRole("heading", { level: 1 });
      await expect(h1).toBeVisible();
      expect(await h1.evaluate((e) => e.scrollWidth - e.clientWidth), `${slug} at ${width}`).toBeLessThanOrEqual(1);
      expect(await page.evaluate(() => document.documentElement.scrollWidth - innerWidth), `${slug} at ${width}`).toBeLessThanOrEqual(0);
      await expect(doOf(page.getByTestId("browse-mod"))).toBeInViewport();
    }
  }
});

test("a mod that is there leads on: to the Mods list, and to its other versions", async ({ page }) => {
  await open(page, { path: "/browse/mod/weather-plus" });
  await expect(doOf(page.getByTestId("browse-mod"))).toHaveText(/^Installed/);
  await page.getByTestId("browse-others").click();
  await expect(page.getByTestId("browse-tab-versions")).toBeVisible();
  await page.getByTestId("browse-show").click();
  await expect(page.getByTestId("mod-details")).toHaveAttribute("data-mod-key", /weather-plus/);
});

test("Stay is offered when the newest compatible version replaces a newer incompatible copy", async ({ page }) => {
  await page.addInitScript(() => {
    Object.assign(window, { __kilnInstallSeed: { links: { cases: {
      "kiln://crucible/mod/siege-of-the-hollow/mv_siegeofthehollow040": {
        look: { title: "Siege of the Hollow", version: "0.4.0" },
        mod: { kind: "kiln", id: "siege-of-the-hollow", version: "0.4.0" },
        view: { row: "newer", have: "0.4.2" },
      },
    } } } });
  });
  await open(page, { path: "/browse/mod/siege-of-the-hollow?tab=versions", seed: { marks: {
    "siege-of-the-hollow": { have: "installed", version: "0.4.2", versionId: "mv_siegeofthehollow042" },
  } } });
  const lines = page.getByTestId("browse-version");
  await expect(lines.first()).toHaveAttribute("data-here", "");
  await expect(lines.first()).toHaveAttribute("data-fit", "incompatible");
  await expect(lines.nth(1)).toHaveAttribute("data-fit", "compatible");
  await lines.nth(1).getByTestId("browse-version-do").click();
  await expect(page.getByTestId("mi-stay")).toContainText("Stay on this version");
});

test("bug reporting uses the author's opt-in and sends only reviewed text", async ({ page }) => {
  const left = await open(page, { path: PAGE, seed: { bugReports: "on" } });
  await page.getByTestId("mod-bug-open").click();
  const form = page.getByRole("dialog");
  await expect(form.getByTestId("mod-bug-send")).toBeDisabled();
  await form.locator("input").first().fill("Item disappears");
  await form.locator("input").last().fill("1.2.3");
  await form.locator("textarea").fill("Equip it twice.");
  expect((await calls(page, "mod_browse_feedback")).filter(c => c.args.report)).toHaveLength(0);
  await form.getByTestId("mod-bug-send").click();
  await expect(form.getByRole("status")).toContainText("Report sent");
  const sent = (await calls(page, "mod_browse_feedback")).filter(c => c.args.report);
  expect(sent).toHaveLength(1);
  expect(sent[0].args.report).toEqual({ title: "Item disappears", description: "Equip it twice.", version: "1.2.3" });
  expect(left).toEqual([]);
});

test("disabled bug reporting keeps the normal moderation link", async ({ page }) => {
  await open(page, { path: PAGE });
  await expect(page.getByTestId("browse-report")).toBeVisible();
  await expect.poll(async () => (await calls(page,"mod_browse_feedback")).length).toBeGreaterThan(0);
  await expect(page.getByTestId("mod-bug-open")).toHaveCount(0);
});

test("failed bug reporting preserves the draft for the player", async ({ page }) => {
  await open(page, { path: PAGE, seed: { bugReports: "fail" } });
  await page.getByTestId("mod-bug-open").click();
  const form = page.getByRole("dialog");
  await form.locator("input").first().fill("Missing item");
  await form.locator("textarea").fill("Reopen inventory");
  await form.getByTestId("mod-bug-send").click();
  await expect(form.getByRole("alert")).toBeVisible();
  await expect(form.locator("textarea")).toHaveValue("Reopen inventory");
});

test("reporting while signed out opens sign-in before asking for any text", async ({ page }) => {
  const left = await open(page, { path: PAGE, seed: { bugReports: "signed-out" } });
  await page.getByTestId("mod-bug-open").click();
  await expect(page.getByTestId("kc-signin-dialog")).toBeVisible();
  await expect(page.getByTestId("mod-bug-send")).toHaveCount(0);
  expect((await calls(page, "mod_browse_feedback")).filter(c => c.args.report)).toHaveLength(0);
  expect(left).toEqual([]);
});
