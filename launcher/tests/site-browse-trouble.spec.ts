// When kiln.nexus is closed, away, slow, asks for a break or answers oddly: one calm page that says what happened, Try
// again, an older answer with its time, and never "nothing found". A build without Browse has none of it.
import { expect, test, type Page } from "@playwright/test";
import { calls, card, cards, names, open, ready, seed } from "./browse";

const CASES: [string, string, RegExp][] = [
  ["offline", "No connection to kiln.nexus", /internet connection/], ["server", "kiln.nexus has a problem", /few minutes/], ["closed", "kiln.nexus isn't open yet", /nothing to browse/],
  ["bad-answer", "Kiln can't read the answer", /doesn't understand/],
];
for (const look of ["new", "classic"] as const) for (const [why, title, text] of CASES) {
  test(`${look}, ${why}: said plainly, never as nothing found; Try again brings the list`, async ({ page }) => {
    await open(page, { look, seed: { off: why } });
    const said = page.getByTestId("browse-trouble");
    await expect(said).toHaveAttribute("data-why", why);
    await expect(said).toContainText(title);
    await expect(said).toContainText(text);
    await expect(page.getByTestId("browse-nothing")).toHaveCount(0);
    await seed(page, { off: null });
    await page.getByTestId("browse-retry").click();
    await ready(page);
    await expect(said).toHaveCount(0);
  });
}

test("too many questions: Try again waits as long as the site asked, counting down", async ({ page }) => {
  await open(page, { seed: { off: "wait", retryAfter: 4 } });
  const said = page.getByTestId("browse-trouble");
  await expect(said).toContainText(/try again in [1-4] seconds?/);
  await expect(page.getByTestId("browse-retry")).toBeDisabled();
  await expect(page.getByTestId("browse-retry")).toBeEnabled({ timeout: 8000 });
  await expect(said).toContainText("Try again now.");
});

test("a site that needs a newer Kiln says which", async ({ page }) => {
  await open(page, { seed: { off: "update-kiln", min: "1.2.0" } });
  await expect(page.getByTestId("browse-trouble")).toContainText("kiln.nexus works with Kiln 1.2.0 and newer");
  await expect(page.getByTestId("browse-retry")).toHaveCount(0);
});

test("an answer from earlier stays on screen with its time", async ({ page }) => {
  await open(page, { seed: { off: "offline", old: new Date(Date.now() - 7_200_000).toISOString() } });
  await expect(page.getByTestId("browse-old")).toContainText("No connection to kiln.nexus");
  await expect(page.getByTestId("browse-old")).toContainText(/This is from .*2/);
  await expect(card(page, "ember-ui")).toBeVisible();
});

test("only the search fails: the page keeps its words and filters, and Try again asks just that", async ({ page }) => {
  await open(page, { seed: { fail: { search: "server" } } });
  await expect(page.getByTestId("browse-trouble")).toContainText("kiln.nexus has a problem");
  await expect(page.getByTestId("browse-search")).toBeVisible();
  await expect(page.getByTestId("browse-filter-panel")).toBeVisible();
  await seed(page, { fail: {} });
  await page.getByTestId("browse-retry").click();
  await ready(page);
});

test("the next page fails: what is there stays, the button asks again", async ({ page }) => {
  await page.setViewportSize({ width: 1360, height: 640 });
  await open(page);
  await ready(page);
  await seed(page, { fail: { search: "offline" } });
  const list = page.getByTestId("browse-list");
  await expect.poll(async () => { await list.evaluate((e) => { e.scrollTop = e.scrollHeight; }); return page.getByText("The next ones didn't load.").count(); }).toBe(1);
  const n = await cards(page).count();
  expect(n).toBeGreaterThanOrEqual(20);
  // its end is still in view: the site is not asked again and again
  const asked = (await calls(page, "mod_browse_search")).length;
  await page.waitForTimeout(700);
  expect((await calls(page, "mod_browse_search")).length).toBe(asked);
  await seed(page, { fail: {} });
  await page.getByTestId("browse-more").click();
  await expect.poll(async () => cards(page).count()).toBe(38);
});

/** To the end of the list, as a player scrolls on. */
const down = (page: Page) => page.getByTestId("browse-list").evaluate((e) => { e.scrollTop = e.scrollHeight; });
const asks = async (page: Page) => (await calls(page, "mod_browse_search")).length;

test("the site lost the place in the list: it starts over by itself, and nothing shows twice", async ({ page }) => {
  // (low enough that the next page is not asked for yet)
  await page.setViewportSize({ width: 1360, height: 640 });
  await open(page, { seed: { ms: 80 } });
  await ready(page);
  const before = await asks(page);
  await seed(page, { era: 1 });
  await expect.poll(async () => { await down(page); return cards(page).count(); }).toBe(38);
  const all = await names(page);
  expect(new Set(all).size).toBe(all.length);
  // the lost place, the first page again, the next one (which the list was at already, or not)
  expect((await asks(page)) - before).toBeLessThanOrEqual(4);
  await expect(page.getByText("The next ones didn't load.")).toHaveCount(0);
});

test("a site that takes none of its own places is asked again once, then only by the button", async ({ page }) => {
  await page.setViewportSize({ width: 1360, height: 640 });
  await open(page, { seed: { era: "never" } });
  await ready(page);
  await expect(async () => { await down(page); await expect(page.getByText("The next ones didn't load.")).toBeVisible({ timeout: 500 }); }).toPass();
  const stopped = await asks(page);
  expect(stopped).toBeLessThanOrEqual(5);
  for (let i = 0; i < 5; i++) { await down(page); await page.waitForTimeout(200); }
  expect(await asks(page)).toBe(stopped);
  expect(await cards(page).count()).toBe(20);
  // the site is right again: the button starts the list over
  await seed(page, { era: 2 });
  await page.getByTestId("browse-more").click();
  await expect.poll(async () => { await down(page); return cards(page).count(); }).toBe(38);
});

for (const [slug, seedOf, title] of [["nothing-here", {}, "This page isn't there"], ["map-pins", { fail: { project: "gone" } }, "This one was taken down"]] as const) {
  test(`a mod's page that ${title === "This page isn't there" ? "isn't there" : "was taken down"} leads back to Browse`, async ({ page }) => {
    await open(page, { path: `/browse/mod/${slug}`, seed: seedOf });
    await expect(page.getByTestId("browse-trouble")).toContainText(title);
    await page.getByRole("button", { name: "Go to Browse" }).click();
    await ready(page);
  });
}

test("a slow site shows the shape of the list, and the rest of the launcher works meanwhile", async ({ page }) => {
  await open(page, { seed: { ms: 20_000 } });
  await expect(page.getByTestId("browse-waiting")).toBeVisible();
  await expect(page.getByTestId("browse-nothing")).toHaveCount(0);
  await page.getByRole("navigation").getByRole("link", { name: "Play", exact: true }).click();
  await expect(page.getByTestId("mods-add")).toBeVisible();
});

test("a launcher that says it is the Nexus Mods one shows no Browse and asks nothing", async ({ page }) => {
  await open(page, { path: "/", query: "&dist=nexus" });
  await expect(page.getByTestId("mods-add")).toBeVisible();
  await expect(page.getByRole("navigation").getByRole("link", { name: "Browse", exact: true })).toHaveCount(0);
  await expect(page.getByTestId("row-home")).toHaveCount(0);
  await page.getByTestId("mods-add").click();
  await expect(page.getByTestId("mods-add-menu")).toHaveCount(0);
  expect(await calls(page)).toEqual([]);
});

for (const era of ["cycle", "repeat"]) test("a successful page that goes in circles stops at the button (" + era + ")", async ({ page }) => {
  await page.setViewportSize({ width: 1360, height: 640 });
  await open(page, { seed: { era } });
  await ready(page);
  await down(page);
  await expect(page.getByText("The next ones didn't load.")).toBeVisible();
  for (let i = 0; i < 3; i++) { await down(page); await page.waitForTimeout(200); }
  expect(await asks(page)).toBe(2);
  await expect(cards(page)).toHaveCount(20);
});
