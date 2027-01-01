// Browse's list: where it is in the header, that nothing is asked before it is opened, the search, sorting, filters and
// chips, the two shapes, loading on, the way back from a mod, the keyboard, and the narrow window.
import { expect, test } from "@playwright/test";
import { calls, card, cards, doOf, lastQuery, names, open, opened, ready } from "./browse";

for (const look of ["new", "classic"] as const) {
  test(`${look}: Browse stands after Play, and nothing is asked until it is opened`, async ({ page }) => {
    const left = await open(page, { path: "/", look });
    const tabs = page.getByRole("navigation").getByRole("link");
    await expect(tabs.filter({ hasText: /^Browse$/ })).toHaveCount(1);
    const all = (await tabs.allTextContents()).map((x) => x.trim());
    expect(all.indexOf("Browse"), all.join(", ")).toBe(all.indexOf("Play") + 1);
    await page.waitForTimeout(500);
    // (which mods of the list are the site's is read on this PC: the one question the Mods list has)
    expect((await calls(page)).map((c) => c.command).filter((c) => c !== "mod_browse_pages")).toEqual([]);
    await tabs.filter({ hasText: /^Browse$/ }).click();
    await expect(page.getByRole("heading", { level: 1, name: "Browse" })).toBeVisible();
    await ready(page);
    expect(left).toEqual([]);
  });
}

test("no question names the player's mods: only the site's own ids go to the marks, and those stay on this PC", async ({ page }) => {
  await open(page);
  await ready(page);
  await page.getByText("Hide what I have", { exact: true }).click();
  await expect(card(page, "fps-unlock")).toHaveCount(0);
  for (const c of await calls(page)) if (["mod_browse_search", "mod_browse_facets"].includes(c.command)) {
    const said = JSON.stringify(c.args);
    for (const mine of ["new-items", "more-hotbars", "night-sky", "weather-plus", "fps-unlock", "hideHave"]) expect(said, c.command).not.toContain(mine);
  }
});

test("search: one question once the typing stops, within 250 ms; the words are a chip and Clear takes them away", async ({ page }) => {
  // (by the page's own clock, which stands still here: a busy test computer says nothing about it)
  await page.clock.install();
  await open(page);
  await ready(page);
  const before = (await calls(page, "mod_browse_search")).length;
  const asked = async () => (await calls(page, "mod_browse_search")).slice(before).map((c) => (c.args.query as { q?: string }).q);
  const box = page.getByTestId("browse-search");
  await page.clock.pauseAt(Date.now() + 3_600_000);
  for (const key of "winter") { await box.press(key); await page.clock.runFor(100); }
  expect(await asked()).toEqual([]);
  // the last key was 100 ms ago
  await page.clock.runFor(150);
  await expect.poll(asked).toEqual(["winter"]);
  await page.clock.resume();
  await expect(card(page, "deep-winter")).toBeVisible();
  // with words the best match comes first
  await expect(page.getByTestId("browse-sort")).toContainText("Best match");
  await expect(page.getByTestId("browse-chips")).toContainText("winter");
  await page.getByTestId("browse-clear").click();
  await expect(box).toHaveValue("");
  await ready(page);
  // Escape in the box empties it
  await box.fill("winter");
  await expect(card(page, "deep-winter")).toBeVisible();
  await box.press("Escape");
  await expect(box).toHaveValue("");
});

test("sorting is a picker, and the list follows it", async ({ page }) => {
  await open(page);
  await ready(page);
  expect((await names(page)).slice(0, 3)).toEqual(["ember-ui", "busy-hands", "fps-unlock"]);
  await page.getByTestId("browse-sort").click();
  const list = page.getByRole("menu", { name: "Sort by" });
  await expect(list.getByRole("menuitemradio")).toHaveText(["Trending", "Most downloaded", "Most upvoted", "Recently updated", "Newest", "Name"]);
  await list.getByText("Most upvoted").click();
  await expect.poll(async () => (await names(page))[0]).toBe("busy-hands");
  expect((await lastQuery(page)).sort).toBe("upvotes");
});

test("filters: counts, several at once, a chip each; Clear goes back to the defaults, where Works with my Kiln is on", async ({ page }) => {
  await open(page);
  await ready(page);
  const chips = page.getByTestId("browse-chips");
  // only what is on by default: its chip, and nothing to clear
  await expect(chips).toHaveText("Works with my Kiln");
  await expect(page.getByTestId("browse-clear")).toHaveCount(0);
  expect(await lastQuery(page)).toMatchObject({ works: true });
  const world = page.getByTestId("browse-category-world");
  const n = Number(await world.locator("b").textContent());
  expect(n).toBeGreaterThan(3);
  await world.click();
  await expect(world).toHaveAttribute("aria-checked", "true");
  await expect(cards(page)).toHaveCount(n);
  await page.getByTestId("browse-side-server").click();
  await page.getByTestId("browse-kind-kiln").click();
  await expect.poll(async () => lastQuery(page)).toMatchObject({ category: ["world"], side: "server", kind: ["kiln"], works: true });
  await expect(chips.getByRole("button")).toHaveText(["Your server", "World", "Kiln mod", "Works with my Kiln", "Clear"].map((x) => (x === "Your server" ? "Server" : x)));
  // one chip goes, the others stay
  await chips.getByRole("button", { name: "Remove World" }).click();
  await expect(world).toHaveAttribute("aria-checked", "false");
  await page.getByTestId("browse-clear").click();
  await expect(chips).toHaveText("Works with my Kiln");
  await ready(page);
  // taking that one off is its own switch, or its own x
  await expect(card(page, "photo-frames")).toHaveCount(0);
  await chips.getByRole("button", { name: "Remove Works with my Kiln" }).click();
  await expect(chips).toHaveCount(0);
  await page.getByTestId("browse-search").fill("photo frames");
  await expect(card(page, "photo-frames")).toBeVisible();
  await expect(doOf(card(page, "photo-frames"))).toHaveText("Update Kiln first");
});

test("Hide Adult mods is remembered, and Clear leaves it on; the shape of the list is remembered too", async ({ page }) => {
  await open(page);
  await ready(page);
  await page.getByTestId("browse-search").fill("velvet");
  await expect(card(page, "velvet-wardrobe")).toBeVisible();
  await expect(card(page, "velvet-wardrobe").getByTestId("adult-chip")).toHaveText("Adult");
  await page.getByText("Hide Adult mods", { exact: true }).click();
  await expect(page.getByTestId("browse-nothing")).toContainText("No mods for “velvet”");
  await page.getByTestId("browse-clear").click();
  await expect(page.getByTestId("browse-chips")).toContainText("Hide Adult mods");
  await page.getByTestId("browse-shape-list").click();
  await expect(page.locator(".k-bw-cards.list")).toBeVisible();
  await page.reload();
  await page.locator(".k-splash").waitFor({ state: "detached" });
  await expect(page.locator(".k-bw-cards.list")).toBeVisible();
  await expect(page.getByTestId("browse-chips")).toContainText("Hide Adult mods");
  await expect(page.getByTestId("browse-shape-list")).toHaveAttribute("aria-checked", "true");
});

test("Hide what I have: worked out here, for the place mods go to; all hidden is said as it is", async ({ page }) => {
  await open(page);
  await ready(page);
  await page.getByText("Hide what I have", { exact: true }).click();
  await expect(card(page, "fps-unlock")).toHaveCount(0);
  await page.getByTestId("browse-search").fill("darker nights");
  await expect(page.getByTestId("browse-nothing")).toContainText("You have every mod that fits");
  // another place has other mods
  await page.getByTestId("browse-search").fill("");
  await expect(card(page, "ember-ui")).toBeVisible();
  await expect(card(page, "fps-unlock")).toHaveCount(0);
  await page.getByTestId("browse-place").click();
  await page.getByTestId("browse-place-list").getByText("Vanilla plus").click();
  await expect(card(page, "fps-unlock")).toBeVisible();
});

test("nothing found: says so, and offers the mods for other Kilns while the list leaves them out", async ({ page }) => {
  await open(page);
  await ready(page);
  await page.getByTestId("browse-search").fill("siege");
  const none = page.getByTestId("browse-nothing");
  await expect(none).toContainText("No mods for “siege”");
  await page.getByTestId("browse-any-kiln").click();
  await expect(card(page, "siege-of-the-hollow")).toBeVisible();
});

test("more mods come while scrolling; the button does it without a mouse; no mod twice", async ({ page }) => {
  await open(page);
  await ready(page);
  await expect.poll(async () => (await names(page)).length).toBeGreaterThanOrEqual(20);
  const list = page.getByTestId("browse-list");
  await expect.poll(async () => { await list.evaluate((e) => { e.scrollTop = e.scrollHeight; }); return (await names(page)).length; }).toBe(38);
  const all = await names(page);
  expect(new Set(all).size).toBe(all.length);
  await expect(page.getByTestId("browse-more")).toHaveCount(0);
});

test("words, filters, place in the list and the card itself are there again after a mod's page", async ({ page }) => {
  await open(page);
  await ready(page);
  await page.getByTestId("browse-category-building").click();
  await expect(card(page, "cozy-camp")).toBeVisible();
  const list = page.getByTestId("browse-list");
  await expect(card(page, "old-roads")).toHaveCount(0);
  const last = cards(page).last();
  await expect(() => last.scrollIntoViewIfNeeded({ timeout: 1000 })).toPass(); // (the cards of the wider list go just now)
  const slug = (await last.getAttribute("data-mod"))!;
  const at = await list.evaluate((e) => e.scrollTop);
  await last.getByRole("link").click();
  await expect(page.getByTestId("browse-mod")).toHaveAttribute("data-mod", slug);
  await page.getByTestId("browse-back").click();
  await expect(page.getByTestId("browse-chips")).toContainText("Building");
  await expect(card(page, slug).getByRole("link")).toBeFocused();
  expect(Math.abs((await list.evaluate((e) => e.scrollTop)) - at)).toBeLessThan(4);
});

test("the keyboard alone: arrows go from card to card, Enter opens one, Tab reaches its button", async ({ page }) => {
  await open(page);
  await ready(page);
  const first = cards(page).nth(0).getByRole("link");
  await first.focus();
  await page.keyboard.press("ArrowRight");
  await expect(cards(page).nth(1).getByRole("link")).toBeFocused();
  await page.keyboard.press("ArrowDown");
  const cols = await cards(page).evaluateAll((els) => els.filter((e) => (e as HTMLElement).offsetTop === (els[0] as HTMLElement).offsetTop).length);
  await expect(cards(page).nth(1 + cols).getByRole("link")).toBeFocused();
  await page.keyboard.press("ArrowUp");
  await page.keyboard.press("ArrowLeft");
  await expect(first).toBeFocused();
  // the ring is seen
  expect(await first.evaluate((e) => { const c = getComputedStyle(e.closest("article")!); const s = getComputedStyle(e); return s.outlineStyle !== "none" || c.outlineStyle !== "none" || c.boxShadow !== "none"; })).toBe(true);
  await page.keyboard.press("Tab");
  await expect(doOf(cards(page).nth(0))).toBeFocused();
  await first.focus();
  await page.keyboard.press("Enter");
  await expect(page.getByTestId("browse-mod")).toBeVisible();
});

for (const look of ["new", "classic"] as const) {
  test(`${look}, 900 px: the filters are a drawer; Escape closes the drawer alone; nothing runs over the side`, async ({ page }) => {
    await page.setViewportSize({ width: 900, height: 860 });
    await open(page, { look });
    await ready(page);
    await expect(page.getByTestId("browse-filter-panel")).toHaveCount(0);
    const button = page.getByTestId("browse-filters");
    await button.click();
    const drawer = page.getByTestId("browse-drawer");
    await drawer.getByTestId("browse-category-world").click();
    await page.keyboard.press("Escape");
    await expect(drawer).toHaveCount(0);
    await expect(button).toBeFocused();
    await expect(button.locator("b")).toHaveText("1");
    await expect(page.getByRole("heading", { level: 1, name: "Browse" })).toBeVisible();
    expect(await page.evaluate(() => document.documentElement.scrollWidth - innerWidth)).toBeLessThanOrEqual(0);
  });
}

test("a picture that arrives late moves nothing, and a mod without one has its own", async ({ page }) => {
  let send = () => {};
  const go = new Promise<void>((r) => { send = r; });
  const pic = `https://cdn.frostdev.io/im/${"a".repeat(64)}`;
  await open(page, { path: "/", seed: { art: { "ember-ui": { cover: pic } } } });
  let referred = false;
  await page.route(pic, async (r) => { referred = !!r.request().headers().referer; await go; await r.fulfill({ contentType: "image/svg+xml", body: '<svg xmlns="http://www.w3.org/2000/svg" width="640" height="360"><rect width="640" height="360" fill="#456"/></svg>' }); });
  await page.getByRole("navigation").getByRole("link", { name: "Browse", exact: true }).click();
  await ready(page);
  const image = card(page, "ember-ui").locator(".k-bw-cover img").first();
  const box = () => cards(page).evaluateAll((els) => els.slice(0, 6).map((e) => { const r = e.getBoundingClientRect(); return [Math.round(r.top), Math.round(r.height)]; }));
  const before = await box();
  send();
  await expect(image).toHaveAttribute("data-there", "");
  expect(referred).toBe(false);
  expect(await box()).toEqual(before);
  expect(await opened(page)).toEqual([]);
});

test("reduced motion: nothing on the page moves by itself", async ({ page }) => {
  await page.emulateMedia({ reducedMotion: "reduce" });
  await open(page, { seed: { ms: 1500 } });
  await expect(page.getByTestId("browse-waiting")).toBeVisible();
  const moving = () => page.evaluate(() => document.getAnimations().filter((a) => a.playState === "running" && (a.effect as KeyframeEffect).target?.closest(".k-bw-page")).length);
  expect(await moving()).toBe(0);
  await ready(page);
  expect(await moving()).toBe(0);
});

test("hiding a full page changes neither picture requests nor the number of pages fetched", async ({ page }) => {
  await page.setViewportSize({ width: 1360, height: 640 });
  const url = "https://cdn.frostdev.io/im/" + "a".repeat(64);
  const left = await open(page, { seed: { art: { "fps-unlock": { icon: url } } } });
  await ready(page);
  const before = await names(page);
  await expect.poll(() => left.filter((x) => x === url).length).toBe(1);
  await page.evaluate((names) => {
    const mock = (window as unknown as { __kilnBrowseMock: { set: (patch: unknown) => void } }).__kilnBrowseMock;
    mock.set({ marks: Object.fromEntries(names.map((n) => [n, { have: "installed" }])) });
  }, before);
  await page.getByTestId("browse-place").click();
  await page.getByTestId("browse-place-list").getByText("Vanilla plus").click();
  await expect(doOf(card(page, "ember-ui"))).toHaveAttribute("data-state", "installed");
  const n = (await calls(page, "mod_browse_search")).length;
  await page.getByText("Hide what I have", { exact: true }).click();
  await expect(cards(page)).toHaveCount(0);
  await expect(page.getByTestId("browse-more")).toBeVisible();
  await page.waitForTimeout(600);
  expect((await calls(page, "mod_browse_search")).length).toBe(n);
  expect(left.filter((x) => x === url)).toHaveLength(1);
});

for (const look of ["new", "classic"] as const) {
  test(look + ": counts and Install stay separate with doubled text", async ({ page }) => {
    await open(page, { look });
    await ready(page);
    const overlap = await page.locator(".k-bw-page").evaluate(async (root) => {
      await document.fonts.ready;
      const sizes = [root, ...root.querySelectorAll("*")].filter((el): el is HTMLElement => el instanceof HTMLElement)
        .map((el) => [el, parseFloat(getComputedStyle(el).fontSize)] as const);
      for (const [el, size] of sizes) el.style.fontSize = (2 * size) + "px";
      return [...root.querySelectorAll(".k-bw-card-foot")].some((foot) => {
        const button = foot.querySelector(".k-bw-do")!.getBoundingClientRect();
        return [...foot.querySelectorAll(".k-bw-stat")].some((stat) => {
          const r = stat.getBoundingClientRect();
          return r.left < button.right && r.right > button.left && r.top < button.bottom && r.bottom > button.top;
        });
      });
    });
    expect(overlap).toBe(false);
  });
}

for (const look of ["new", "classic"] as const) {
  test(look + ": a card's button is as high as the same button elsewhere in both shapes, and no card jumps from the press to the tick", async ({ page }) => {
    await open(page, { look, seed: { installMs: 800 } });
    await ready(page);
    const want = await page.locator(".k-bw-page").evaluate((root) => {
      const b = root.appendChild(Object.assign(document.createElement("button"), { className: "k-btn k-btn-s", textContent: "Install" }));
      const { height } = b.getBoundingClientRect();
      b.remove();
      return height;
    });
    expect(want).toBeGreaterThanOrEqual(30);
    const sizes = () => cards(page).evaluateAll((els) => els.map((e) => Math.round(e.getBoundingClientRect().height)));
    for (const [shape, slug] of [["grid", "map-pins"], ["list", "wolf-companions"]] as const) {
      await page.getByTestId(`browse-shape-${shape}`).click();
      await expect(page.locator(`.k-bw-cards.${shape}`)).toBeVisible();
      expect(await page.locator(".k-bw-card-foot .k-bw-do").evaluateAll((els) => [...new Set(els.map((e) => e.getBoundingClientRect().height))]), shape).toEqual([want]);
      const before = await sizes();
      const button = doOf(card(page, slug));
      await button.click();
      for (const state of ["going", "installed"]) {
        await expect(button).toHaveAttribute("data-state", state, { timeout: 15_000 });
        expect((await button.boundingBox())!.height, `${shape}, ${state}`).toBe(want);
        expect(await sizes(), `${shape}, ${state}`).toEqual(before);
      }
    }
  });
}
