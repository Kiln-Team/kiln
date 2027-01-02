// The one button of a mod in Browse: what it says for the place mods go to, an install with its progress and the ones beside
// it, the questions that open the install window first, a refusal, and another place (a profile, a server).
import { expect, test, type Page } from "@playwright/test";
import { calls, card, doOf, inProfile, open, ready, seed, toast } from "./browse";

const say = (page: Page, slug: string) => doOf(card(page, slug));
const search = async (page: Page, words: string, slug: string) => { await page.getByTestId("browse-search").fill(words); await expect(card(page, slug)).toBeVisible(); };

test("every state says what is true, with the longer word on the button", async ({ page }) => {
  await open(page, { seed: { marks: {
    "map-pins": { have: "installed", version: "1.5.0", versionId: "mv_mappins150", update: true }, "more-spells": { have: "elsewhere", from: "nexus" }, "wolf-companions": { checked: false },
    "storage-terminal": { have: "installed", version: "0.5.2", versionId: "mv_storageterminal052", waiting: true }, "better-blueprints": { have: "installed", version: "2.4.1", versionId: "mv_betterblueprints241", stays: true },
    "cozy-camp": { have: "installed", version: "2.0.0", versionId: "mv_cozycamp200", pack: "Winter pack" }, "ember-ui": { have: "library" },
  } } });
  const want: [string, string, string, RegExp][] = [
    ["busy-hands", "install", "Install", /Add it to Ember run/], ["ember-ui", "add", "Install", /Already downloaded/], ["more-spells", "elsewhere", "Installed", /from Nexus Mods.*asks/],
    ["map-pins", "update", "Update 1.6.0", /Ember run has 1\.5\.0/], ["fps-unlock", "installed", "Installed", /2\.0\.0 is in Ember run/], ["wolf-companions", "unchecked", "Couldn't check", /couldn't check/i],
    ["storage-terminal", "waiting", "After the game", /when the game closes/], ["better-blueprints", "installed", "Installed", /Stays on 2\.4\.1/], ["cozy-camp", "installed", "Installed", /modpack Winter pack/],
  ];
  await ready(page).catch(() => {});
  for (const [slug, state, words, hint] of want) {
    const b = say(page, slug);
    await expect(b, slug).toHaveAttribute("data-state", state);
    await expect(b.locator(".k-bw-face").first(), slug).toHaveText(words);
    await expect(b, slug).toHaveAttribute("title", hint);
  }
  // Installed is no button: there is nothing to press
  await expect(say(page, "fps-unlock")).not.toHaveRole("button");
  // a copy from Nexus Mods says Installed too, and a press still asks to replace it
  await expect(say(page, "more-spells")).toHaveRole("button");
  await say(page, "more-spells").click();
  await expect(page.getByTestId("mi-go")).toBeEnabled();
  await page.getByTestId("mi-close").click();
  await expect(page.getByTestId("install-window")).toHaveCount(0);
  // a newer Kiln first
  await page.getByRole("button", { name: "Remove Works with my Kiln" }).click();
  await search(page, "siege", "siege-of-the-hollow");
  await expect(say(page, "siege-of-the-hollow")).toHaveText("Update Kiln first");
});

test("Install works at once: progress on the button, then Installed, in the profile, with a message", async ({ page }) => {
  await open(page, { seed: { installMs: 1200 } });
  await ready(page);
  await search(page, "lantern", "lantern-glow");
  const b = say(page, "lantern-glow");
  // the list may still be taking in the search: measure once the button stands
  let box = await b.boundingBox();
  await expect.poll(async () => (box = await b.boundingBox())).not.toBeNull();
  await b.click();
  await expect(b).toHaveAttribute("data-state", "going");
  await expect(b).toHaveRole("progressbar");
  await expect.poll(async () => Number(await b.getAttribute("aria-valuenow"))).toBeGreaterThan(20);
  await expect(b).toHaveAttribute("title", /of .*MB/);
  // the button keeps its place and size from the press to the tick
  expect(Math.round((await b.boundingBox())!.width)).toBe(Math.round(box!.width));
  await expect(b).toHaveAttribute("data-state", "installed");
  await expect(toast(page, "Lantern Glow")).toBeVisible();
  expect(await inProfile(page, "lantern-glow")).toBe("1.2.0");
  await expect(page.getByTestId("install-window")).toHaveCount(0);
  expect((await calls(page, "mod_browse_install")).map((c) => c.args)).toEqual([expect.objectContaining({ target: { kind: "profile", id: "ember-run" }, version: null, stay: false })]);
});

test("several go at once, a second press is nothing, and they go on when the page closes", async ({ page }) => {
  await open(page, { seed: { installMs: 500 } });
  await ready(page);
  await say(page, "map-pins").click();
  await say(page, "wolf-companions").click();
  await expect(say(page, "map-pins")).toHaveAttribute("data-state", "going");
  await expect(say(page, "wolf-companions")).toHaveAttribute("data-state", "going");
  await say(page, "map-pins").click({ force: true });
  await expect.poll(async () => (await calls(page, "mod_browse_install")).length).toBe(2);
  // away and back: still going, or done
  await page.getByRole("link", { name: "Play", exact: true }).first().click();
  await expect(toast(page, "Map Pins")).toBeVisible({ timeout: 15_000 });
  await page.getByRole("navigation").getByRole("link", { name: "Browse", exact: true }).click();
  await expect(say(page, "map-pins")).toHaveAttribute("data-state", "installed");
  await expect(say(page, "wolf-companions")).toHaveAttribute("data-state", "installed", { timeout: 15_000 });
  expect(await inProfile(page, "map-pins")).toBe("1.6.0");
  expect(await inProfile(page, "wolf-companions")).toBe("0.8.0");
});

test("on the mod's page an install shows how far it is, and can be stopped", async ({ page }) => {
  await open(page, { path: "/browse/mod/lantern-glow", seed: { installMs: 2000 } });
  const b = doOf(page.getByTestId("browse-mod"));
  await b.click();
  await expect(b).toContainText(/Installing \d+%/);
  await page.getByRole("button", { name: "Stop installing" }).click();
  await expect(b).toHaveText(/^Install/);
  await expect(b).toHaveAttribute("data-state", "install");
  await expect(page.locator(".k-toast").filter({ hasText: "wasn't installed" })).toHaveCount(0);
  expect(await inProfile(page, "lantern-glow")).toBeNull();
});

test("Update takes the new version in and says so", async ({ page }) => {
  await open(page);
  await ready(page);
  await search(page, "night sky", "night-sky");
  await expect(say(page, "night-sky")).toHaveText("Update 0.9.4");
  await say(page, "night-sky").click();
  await expect(say(page, "night-sky")).toHaveAttribute("data-state", "installed");
  expect(await inProfile(page, "night-sky")).toBe("0.9.4");
});

const ASKS: [string, string, string, Record<string, unknown>, RegExp][] = [
  ["another mod comes along", "busy hands", "busy-hands", {}, /Ember UI Library/],
  ["its makers call it Adult", "velvet", "velvet-wardrobe", {}, /Velvet Wardrobe/],
  ["it takes the place of a copy from elsewhere", "map pins", "map-pins", { marks: { "map-pins": { have: "elsewhere", from: "github" } } }, /Map Pins/],
  ["it belongs to a pack", "map pins", "map-pins", { ask: { "map-pins": "pack" } }, /Map Pins/],
  ["the version is on hold", "map pins", "map-pins", { ask: { "map-pins": "held" } }, /Map Pins/],
];
for (const [name, words, slug, s, says] of ASKS) {
  test(`the install window opens first when ${name}`, async ({ page }) => {
    await open(page, { seed: s });
    await ready(page);
    await search(page, words, slug);
    await say(page, slug).click();
    const window = page.getByRole("dialog").filter({ has: page.getByTestId("install-window") });
    await expect(window).toContainText(says);
    expect(await inProfile(page, slug)).toBeNull();
    // Escape closes the window alone; the list is where it was (in its first moment the window takes no key: its own guard)
    await page.waitForTimeout(700);
    await page.keyboard.press("Escape");
    await expect(window).toHaveCount(0);
    await expect(say(page, slug)).toHaveAttribute("data-state", /install|elsewhere/);
  });
}

test("the window starts with this page's place, and what it installs shows on the card", async ({ page }) => {
  await open(page);
  await ready(page);
  await page.getByTestId("browse-place").click();
  await page.getByTestId("browse-place-list").getByText("Vanilla plus").click();
  await say(page, "busy-hands").click();
  const window = page.getByRole("dialog").filter({ has: page.getByTestId("install-window") });
  await expect(window).toContainText("Vanilla plus");
  await window.getByTestId("mi-go").click();
  await expect(say(page, "busy-hands")).toHaveAttribute("data-state", "installed");
  expect(await inProfile(page, "busy-hands", "vanilla-plus")).toBe("1.4.0");
  expect(await inProfile(page, "busy-hands", "ember-run")).toBeNull();
});

test("an install that is refused says why; the button is Install again", async ({ page }) => {
  await open(page, { seed: { breaks: ["map-pins"] } });
  await ready(page);
  await say(page, "map-pins").click();
  await expect(toast(page, "Map Pins wasn't installed")).toContainText("Nothing was installed");
  await expect(say(page, "map-pins")).toHaveAttribute("data-state", "install");
  // the site goes away between the list and the press
  await seed(page, { off: "offline" });
  await say(page, "wolf-companions").click();
  await expect(toast(page, "wasn't installed").last()).toContainText("No connection to kiln.nexus");
  await expect(say(page, "wolf-companions")).toHaveAttribute("data-state", "install");
});

test("another place: every button follows it, and nothing goes anywhere else", async ({ page }) => {
  await open(page);
  await ready(page);
  await expect(page.getByTestId("browse-place")).toContainText("Ember run");
  await expect(say(page, "fps-unlock")).toHaveAttribute("data-state", "installed");
  await page.getByTestId("browse-place").click();
  const list = page.getByTestId("browse-place-list");
  await expect(list.getByRole("group", { name: "Profiles" })).toContainText("In use");
  await expect(list.getByRole("group", { name: "Servers" })).toContainText("Lab server");
  await list.getByText("Lab server").click();
  await expect(page.getByTestId("browse-place")).toHaveAttribute("data-place", "server/lab");
  await expect(say(page, "fps-unlock")).toHaveAttribute("data-state", "install");
  await say(page, "map-pins").click();
  await expect(toast(page, "Map Pins is on Lab server")).toBeVisible();
  await expect(say(page, "map-pins")).toHaveAttribute("data-state", "installed");
  expect((await calls(page, "mod_browse_install")).at(-1)!.args.target).toEqual({ kind: "server", id: "lab" });
  expect(await inProfile(page, "map-pins")).toBeNull();
  // the pick stays on the mod's page
  await card(page, "map-pins").getByRole("link").click();
  await expect(page.getByTestId("browse-place")).toContainText("Lab server");
});

test("a server that doesn't answer is said, and its buttons don't pretend", async ({ page }) => {
  await open(page, { seed: { silent: "no answer", marks: Object.fromEntries(["ember-ui", "busy-hands"].map((s) => [s, { checked: false }])) } });
  await expect(page.getByText("Ember run doesn't answer, so Kiln can't say what is on it.")).toBeVisible();
  await expect(say(page, "ember-ui")).toHaveText("Couldn't check");
});
