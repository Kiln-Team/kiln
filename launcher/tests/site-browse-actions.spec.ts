// Destination actions stay on the selected project and never activate a different profile. Browser mock only.
import { expect, test, type Page } from "@playwright/test";
import { calls, doOf, inProfile, open, seed, toast } from "./browse";

const active = (page: Page) => page.evaluate(async () => (await (await import("/src/api/commands.ts")).profileActive("client-steam"))?.profileId);
const activate = (page: Page, name: string) => page.evaluate(async (id) => { await (await import("/src/api/commands.ts")).profileActivate(id, "client-steam"); }, name);
const makePack = (page: Page) => page.evaluate(async () => {
  await (await import("/src/api/commands.ts")).studioCreate({ id: "other-pack", name: "My other pack", from: "vanilla-plus" });
});
const confirm = (page: Page) => page.getByTestId("browse-add-confirm");
const choose = async (page: Page, kind: "pack" | "server", name: string) => {
  await page.getByTestId("browse-add-" + kind).click();
  const dialog = page.getByRole("dialog", { name: kind === "pack" ? "Add to pack" : "Add to server" });
  await expect(confirm(page)).toBeDisabled();
  await dialog.getByRole("radio", { name: new RegExp(name) }).check();
  return dialog;
};
const installs = (page: Page) => calls(page, "mod_browse_install");

test("disabled, library-only and alternate destinations follow profile changes without changing the chosen server", async ({ page }) => {
  const left = await open(page, { path: "/browse/mod/big-stacks", seed: { marks: {
    "profile/ember-run big-stacks": { stays: true, update: false },
    "profile/vanilla-plus big-stacks": { have: "library", version: "0.5.0", versionId: "mv_bigstacks050" },
  } } });
  const button = doOf(page.getByTestId("browse-mod"));
  await expect(button).toHaveAttribute("data-state", "installed");
  await expect(button).toContainText("Current profile · Ember run");
  await expect(button).toContainText("Disabled");
  await activate(page, "vanilla-plus");
  await expect(button).toHaveAttribute("data-state", "add");
  await expect(page.getByTestId("browse-current")).toHaveCount(0);
  await page.getByTestId("browse-place").click();
  await page.getByTestId("browse-place-list").getByText("Lab server").click();
  await expect(button).toContainText("Lab server");
  await activate(page, "ember-run");
  await expect(page.getByTestId("browse-current")).toContainText("Current profile · Ember run");
  await expect(button).toHaveAttribute("data-state", "install");
  await expect(page.getByTestId("browse-place")).toHaveAttribute("data-place", "server/lab");
  expect(await installs(page)).toHaveLength(0);
  expect(left).toEqual([]);
});

test("a copy from another source is installed and replacement still requires confirmation", async ({ page }) => {
  await open(page, { path: "/browse/mod/map-pins", seed: { marks: {
    "profile/ember-run map-pins": { have: "elsewhere", from: "github", version: "1.2.0", on: false },
  } } });
  const current = page.getByTestId("browse-current");
  await expect(current).toContainText("Installed");
  await expect(current).toContainText("Current profile · Ember run · 1.2.0 · GitHub · Disabled");
  const button = doOf(page.getByTestId("browse-mod"));
  await expect(button).toHaveAccessibleName(/Replace/);
  await button.click();
  await expect(page.getByTestId("mi-go")).toBeEnabled();
  await page.getByTestId("mi-close").click();
  await expect(page.getByTestId("install-window")).toHaveCount(0);
  await expect(current).toContainText("GitHub");
  expect(await inProfile(page, "map-pins")).toBeNull();
});

test("an installed older version keeps Update, versions and the current-profile label visible", async ({ page }) => {
  await open(page, { path: "/browse/mod/night-sky", seed: { installMs: 35 } });
  const button = doOf(page.getByTestId("browse-mod"));
  await expect(page.getByTestId("browse-current")).toContainText("Installed");
  await expect(page.getByTestId("browse-current")).toContainText("0.9.0");
  await expect(button).toHaveAttribute("data-state", "update");
  await button.click();
  await expect(button).toHaveAttribute("data-state", "installed");
  await expect(button).toContainText("Current profile · Ember run · 0.9.4");
  await page.getByTestId("browse-others").click();
  await expect(page.locator('[data-testid="browse-version"][data-here]')).toHaveAttribute("data-version", "0.9.4");
});

test("choose a Studio source, cancel, add to its backing profile, and prevent a duplicate", async ({ page }) => {
  await page.setViewportSize({ width: 780, height: 750 });
  const left = await open(page, { path: "/browse/mod/map-pins", seed: { installMs: 40 } });
  await makePack(page);
  const first = await choose(page, "pack", "Ember run");
  await expect(first).toContainText("This also changes your current profile");
  await page.keyboard.press("Escape");
  await expect(page.getByTestId("browse-add-pack")).toBeFocused();
  expect(await installs(page)).toHaveLength(0);
  const other = await choose(page, "pack", "My other pack");
  await expect(other).toContainText("Profile · Vanilla plus");
  await expect(other.getByRole("radio")).toHaveCount(2);
  await confirm(page).click();
  await expect(toast(page, "Map Pins is in My other pack")).toBeVisible();
  expect(await inProfile(page, "map-pins", "vanilla-plus")).toBe("1.6.0");
  const copies = await page.evaluate(async () => {
    const pack = await (await import("/src/api/commands.ts")).studioGet("other-pack");
    return pack.mods.filter((m: { id: string }) => m.id === "map-pins").map((m: { version: string }) => m.version);
  });
  expect(copies).toEqual(["1.6.0"]);
  expect(await inProfile(page, "map-pins")).toBeNull();
  expect(await active(page)).toBe("ember-run");
  await expect(page.getByTestId("browse-place")).toHaveAttribute("data-place", "profile/ember-run");
  const again = await choose(page, "pack", "My other pack");
  await expect(again).toContainText("Installed · 1.6.0");
  await expect(confirm(page)).toBeDisabled();
  expect((await installs(page)).map((c) => c.args.target)).toEqual([{ kind: "profile", id: "vanilla-plus" }]);
  await page.keyboard.press("Escape");
  for (const id of ["browse-add-pack", "browse-add-server"]) await expect(page.getByTestId(id)).toBeInViewport();
  expect(await page.getByTestId("browse-mod").evaluate((el) => el.scrollWidth - el.clientWidth)).toBeLessThanOrEqual(1);
  expect(left).toEqual([]);
});

test("the dependency prompt stays on the selected pack, including after cancellation", async ({ page }) => {
  await open(page, { path: "/browse/mod/busy-hands" });
  await makePack(page);
  for (const cancel of [true, false]) {
    await choose(page, "pack", "My other pack");
    await confirm(page).click();
    const prompt = page.getByTestId("install-window");
    await expect(prompt.getByTestId("mi-into-profile-vanilla-plus")).toContainText("My other pack");
    await expect(prompt).toContainText("Ember UI Library");
    await expect(prompt.getByTestId("mi-into-profile-ember-run")).toHaveCount(0);
    await expect(page.getByTestId("mi-go")).toBeEnabled();
    await page.getByTestId(cancel ? "mi-close" : "mi-go").click();
    await expect(prompt).toHaveCount(0);
    expect(await inProfile(page, "busy-hands", "vanilla-plus")).toBe(cancel ? null : "1.4.0");
    expect(await inProfile(page, "busy-hands")).toBeNull();
  }
});

test("choose one eligible server, cancel, add, and prevent a second install", async ({ page }) => {
  const left = await open(page, { path: "/browse/mod/map-pins", query: "&servers=3", seed: { installMs: 30 } });
  const first = await choose(page, "server", "Ember Isles");
  await first.getByRole("button", { name: "Cancel" }).click();
  expect(await installs(page)).toHaveLength(0);
  await choose(page, "server", "Hollow Lab");
  await confirm(page).click();
  await expect(toast(page, "Map Pins is on Hollow Lab")).toBeVisible();
  const again = await choose(page, "server", "Hollow Lab");
  await expect(again).toContainText("Installed · 1.6.0");
  await expect(confirm(page)).toBeDisabled();
  expect((await installs(page)).map((c) => c.args.target)).toEqual([{ kind: "server", id: "hollow-lab" }]);
  expect(await inProfile(page, "map-pins")).toBeNull();
  expect(await active(page)).toBe("ember-run");
  await expect(page.getByTestId("browse-place")).toHaveAttribute("data-place", "profile/ember-run");
  expect(left).toEqual([]);
});

test("server confirmation can be canceled, failures are visible, and a retry is possible", async ({ page }) => {
  await open(page, { path: "/browse/mod/map-pins", seed: { ask: { "map-pins": "players" } } });
  await choose(page, "server", "Lab server");
  await confirm(page).click();
  await expect(page.getByTestId("mi-into-server-lab")).toContainText("Lab server");
  await expect(page.getByTestId("mi-go")).toBeEnabled();
  await page.getByTestId("mi-close").click();
  await seed(page, { ask: {}, breaks: ["map-pins"], installMs: 30 });
  await choose(page, "server", "Lab server");
  await confirm(page).click();
  await expect(toast(page, "Map Pins wasn't installed")).toContainText("Nothing was installed");
  await choose(page, "server", "Lab server");
  await expect(confirm(page)).toBeEnabled();
  expect(await inProfile(page, "map-pins")).toBeNull();
});

test("empty Studio and panel-only servers offer a way out without writing", async ({ page }) => {
  await page.addInitScript(() => Object.assign(window, { __kilnMockPlans: {
    server_list: Array.from({ length: 20 }, () => ({ result: [{ id: "panel", name: "Panel", runner: "control", kind: "remote", dir: null }] })),
  } }));
  await open(page, { path: "/browse/mod/map-pins", query: "&studio=empty" });
  for (const [kind, text] of [["pack", "No editable packs"], ["server", "No servers can receive mods"]]) {
    await page.getByTestId("browse-add-" + kind).click();
    await expect(page.getByTestId("browse-destination")).toContainText(text);
    await expect(confirm(page)).toHaveCount(0);
    await page.keyboard.press("Escape");
  }
  expect(await installs(page)).toHaveLength(0);
});

test("local site details add the exact installed project version to the chosen server", async ({ page }) => {
  await open(page, { path: "/", seed: { installMs: 30 } });
  await page.locator(".k-mod").filter({ has: page.locator('[data-mod-key$="weather-plus"]') }).locator(".k-mod-name").click();
  await expect(page.getByTestId("details-from").getByTestId("browse-add-pack")).toBeVisible();
  await choose(page, "server", "Lab server");
  await confirm(page).click();
  await expect(toast(page, "Weather Plus is on Lab server")).toBeVisible();
  expect((await installs(page))[0].args).toMatchObject({ project: "prj_weatherplus", version: "mv_weatherplus142", target: { kind: "server", id: "lab" } });
  expect(await active(page)).toBe("ember-run");
});

test("losing a Studio source during confirmation never falls back to another profile", async ({ page }) => {
  await open(page, { path: "/browse/mod/busy-hands" });
  await makePack(page);
  await choose(page, "pack", "My other pack");
  await confirm(page).click();
  await expect(page.getByTestId("mi-go")).toBeEnabled();
  await page.evaluate(async () => { await (await import("/src/api/commands.ts")).studioDelete("other-pack", "client-steam"); });
  await page.getByTestId("mi-go").click();
  await expect(page.getByTestId("install-window")).toContainText(/No pack|changed/);
  expect(await inProfile(page, "busy-hands", "vanilla-plus")).toBeNull();
  expect(await inProfile(page, "busy-hands")).toBeNull();
  expect(await active(page)).toBe("ember-run");
});

test("a client-only mod and an unreachable server explain why nothing can be added", async ({ page }) => {
  await open(page, { path: "/browse/mod/fps-unlock" });
  await page.getByTestId("browse-add-server").click();
  await expect(page.getByTestId("browse-destination")).toContainText("Only the game runs this mod");
  await expect(confirm(page)).toHaveCount(0);
  await page.keyboard.press("Escape");
  await seed(page, { silent: "unreachable" });
  await page.evaluate(() => { location.hash = "/browse/mod/map-pins"; });
  await expect(page.getByTestId("browse-mod")).toHaveAttribute("data-mod", "map-pins");
  const dialog = await choose(page, "server", "Lab server");
  await expect(dialog).toContainText("Lab server doesn't answer");
  await expect(confirm(page)).toBeDisabled();
  await seed(page, { silent: null });
  await dialog.getByRole("button", { name: "Try again" }).click();
  await expect(confirm(page)).toBeEnabled();
  expect(await installs(page)).toHaveLength(0);
});

test("an in-progress server addition can be stopped without touching the profile button", async ({ page }) => {
  await open(page, { path: "/browse/mod/map-pins", seed: { installMs: 1800 } });
  await choose(page, "server", "Lab server");
  await confirm(page).click();
  await expect(page.getByTestId("browse-add-progress")).toHaveRole("progressbar");
  await expect(doOf(page.getByTestId("browse-mod"))).toHaveAttribute("data-state", "install");
  await page.getByRole("button", { name: "Stop installing" }).click();
  await expect(page.getByTestId("browse-add-progress")).toHaveCount(0);
  await expect(page.getByTestId("browse-add-server")).toBeEnabled();
  expect(await inProfile(page, "map-pins")).toBeNull();
  await expect(toast(page, "wasn't installed")).toHaveCount(0);
});

test("reapplying the same profile refreshes disabled status on the open detail page", async ({ page }) => {
  await open(page, { path: "/browse/mod/weather-plus" });
  const current = page.getByTestId("browse-current");
  await expect(current).toContainText("Current profile · Ember run");
  await expect(current).not.toContainText("Disabled");
  await page.evaluate(async () => {
    const api = await import("/src/api/commands.ts");
    const profile = await api.profileGet("ember-run");
    profile.mods.kiln.find((m: { id: string }) => m.id === "weather-plus")!.enabled = false;
    await api.profileSave(profile);
  });
  await expect(current).toContainText("Disabled");
  expect(await installs(page)).toHaveLength(0);
});

test("Deck keeps a disabled current copy visible while offering an update", async ({ page }) => {
  await page.setViewportSize({ width: 1280, height: 800 });
  await open(page, { path: "/deck/browse/mod/big-stacks", deck: true });
  await expect(page.getByTestId("browse-current")).toContainText("Current profile · Ember run");
  await expect(page.getByTestId("browse-current")).toContainText("Disabled");
  await expect(page.getByTestId("browse-do")).toHaveAttribute("data-state", "update");
  expect(await installs(page)).toHaveLength(0);
});

test("a Studio pack using the current profile requires an explicit update and refreshes the main button", async ({ page }) => {
  await open(page, { path: "/browse/mod/night-sky", seed: { installMs: 30 } });
  const dialog = await choose(page, "pack", "Ember run");
  await expect(dialog).toContainText("This also changes your current profile, Ember run.");
  await expect(dialog).toContainText("Installed · 0.9.0");
  await expect(confirm(page)).toHaveText("Update 0.9.4");
  expect(await installs(page)).toHaveLength(0);
  await confirm(page).click();
  const button = doOf(page.getByTestId("browse-mod"));
  await expect(button).toHaveAttribute("data-state", "installed");
  await expect(button).toContainText("Current profile · Ember run · 0.9.4");
  expect(await inProfile(page, "night-sky")).toBe("0.9.4");
  expect(await active(page)).toBe("ember-run");
});
