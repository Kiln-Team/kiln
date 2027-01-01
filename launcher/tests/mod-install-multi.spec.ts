// Multi-select in "Install from kiln.nexus" (src/modInstall/site/InstallWindow.tsx):
// chips as switches, safe old habit, zero places, three places with one already there + one download + needed mod,
// mid-run change ("Look again"), one failing in the middle with Try again + Undo per profile, two servers where one
// or both ask, duplicate profile names, background close, late view discarded, stay on version, Deck controller,
// and desktop + Deck screenshots with three places picked.
import { mkdirSync } from "node:fs";
import { join } from "node:path";
import { expect, test, type Page } from "@playwright/test";

const SHOTS = process.env.SHOTS_DIR || join(import.meta.dirname, "..", "..", ".out", "launcher", "mod-install-multi");

type Case = Record<string, unknown>;
interface Call { command: string; args: Record<string, unknown> }
interface W {
  __kilnInstallSeed: unknown;
  __kilnInstallMock: { calls: () => Call[]; downloads: () => Record<string, number>; link: (l: string) => void };
  __kilnMock: { emit: (n: string, v: unknown) => void };
}

const link = (slug: string) => `kiln://crucible/mod/${slug}`;
const A = link("night-lamp");

interface Open { start?: string[]; cases?: Record<string, Case>; deck?: boolean; query?: string }
async function open(page: Page, { start = [A], cases = {}, deck = false, query = "" }: Open = {}) {
  await page.addInitScript((s) => { (window as unknown as W).__kilnInstallSeed = s; }, { links: { start, cases } });
  await page.goto(`/?look=new${deck ? "&deck=steamdeck" : ""}${query}#/`);
  if (!deck) await page.locator(".k-splash").waitFor({ state: "detached" });
}

const frame = (page: Page) => page.getByRole("dialog").filter({ has: page.getByTestId("install-window") });
const inside = (page: Page, testid: string) => frame(page).getByTestId(testid);
const toast = (page: Page, text: string) => page.locator(".k-toast").filter({ hasText: text });
const calls = async (page: Page, command: string) =>
  (await page.evaluate(() => (window as unknown as W).__kilnInstallMock.calls())).filter((c) => c.command === command);
const downloads = (page: Page) => page.evaluate(() => (window as unknown as W).__kilnInstallMock.downloads());
const createProfile = (page: Page, name: string) => page.evaluate(async (n) => {
  const api = (await import("/src/api/commands.ts")) as unknown as { profileCreate: (name: string) => Promise<{ id: string }> };
  const p = await api.profileCreate(n);
  document.hasFocus = () => false;
  window.dispatchEvent(new Event("blur"));
  document.hasFocus = () => true;
  window.dispatchEvent(new Event("focus"));
  return p.id;
}, name);
const profileMods = (page: Page, profileId: string) => page.evaluate(async (id) => {
  const api = (await import("/src/api/commands.ts")) as unknown as { profileGet: (p: string) => Promise<{ mods: Record<string, { id: string; version: string }[]> }> };
  return (await api.profileGet(id)).mods.kiln.map((m) => `${m.id}@${m.version}`);
}, profileId);
const arrive = (page: Page, l: string) => page.evaluate((x) => (window as unknown as W).__kilnInstallMock.link(x), l);

test("old habit is safe: clicking a second chip selects two places and installs nothing until pressed", async ({ page }) => {
  await open(page);
  await expect(inside(page, "mi-into-profile-ember-run")).toHaveAttribute("aria-pressed", "true");
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await expect(inside(page, "mi-into-profile-ember-run")).toHaveAttribute("aria-pressed", "true");
  await expect(inside(page, "mi-into-profile-vanilla-plus")).toHaveAttribute("aria-pressed", "true");
  await expect(inside(page, "mi-go")).toHaveText("Install in 2 places");
  expect(await calls(page, "mod_install_start")).toEqual([]);
});

test("turning every place off disables Install and says to pick at least one", async ({ page }) => {
  await open(page);
  await expect(inside(page, "mi-go")).toBeEnabled();
  await inside(page, "mi-into-profile-ember-run").click();
  await expect(inside(page, "mi-into-profile-ember-run")).toHaveAttribute("aria-pressed", "false");
  await expect(inside(page, "mi-pick-one")).toHaveText("Pick at least one place.");
  await expect(inside(page, "mi-go")).toBeDisabled();
  // turning one back on restores today's single-place window
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await expect(inside(page, "mi-row")).toHaveAttribute("data-row", "new");
  await expect(inside(page, "mi-go")).toBeEnabled();
});

test("three places (one already there, one download with a needed mod): fresh view prevents conflict, Undo works per profile", async ({ page }) => {
  await open(page, { start: [], cases: { [A]: {
    alsoAdds: [{ kind: "kiln", id: "moon-core", version: "2.0.0" }],
    view: { also: [{ name: "Moon Core", version: "2.0.0", neededBy: "Night Lamp" }] },
    views: { "profile/third": { row: "same", key: "kiln/night-lamp", also: [] } },
  } } });
  const thirdId = await createProfile(page, "Third");
  // Seed the same-version view under the real generated id too
  await page.evaluate(([url, id]) => {
    const seed = (window as unknown as { __kilnInstallSeed: { links: { cases: Record<string, { views: Record<string, unknown> }> } } }).__kilnInstallSeed;
    seed.links.cases[url].views[`profile/${id}`] = { row: "same", key: "kiln/night-lamp", also: [] };
  }, [A, thirdId]);
  await arrive(page, A);
  await expect(inside(page, "mi-into-profile-ember-run")).toHaveAttribute("aria-pressed", "true");
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await inside(page, `mi-into-profile-${thirdId}`).click();

  await expect(inside(page, "mi-places")).toBeVisible();
  await expect(inside(page, "mi-place-profile-ember-run")).toContainText("New");
  await expect(inside(page, "mi-place-profile-vanilla-plus")).toContainText("New");
  await expect(inside(page, `mi-place-profile-${thirdId}`)).toContainText("Already there");
  // "Also installs" stands once
  await expect(inside(page, "mi-also")).toHaveCount(1);
  await expect(inside(page, "mi-also")).toContainText("Moon Core 2.0.0");
  await expect(inside(page, "mi-go")).toHaveText("Install in 2 places");

  await inside(page, "mi-go").click();
  await expect(inside(page, "mi-summary")).toBeVisible({ timeout: 15_000 });
  await expect(inside(page, "mi-summary-done")).toContainText("Installed in 2 places");
  await expect(inside(page, "mi-summary-already")).toContainText("Third");

  // Both profiles got Night Lamp AND Moon Core, with only ONE download of each
  expect(await profileMods(page, "ember-run")).toEqual(expect.arrayContaining(["night-lamp@1.0.0", "moon-core@2.0.0"]));
  expect(await profileMods(page, "vanilla-plus")).toEqual(expect.arrayContaining(["night-lamp@1.0.0", "moon-core@2.0.0"]));
  expect(await downloads(page)).toEqual({ "kiln/night-lamp@1.0.0": 1, "kiln/moon-core@2.0.0": 1 });
  // Fresh view was asked before the second place (initial 3 + 1 fresh before vanilla-plus = 4)
  expect((await calls(page, "mod_install_view")).length).toBeGreaterThanOrEqual(4);

  // Undo works per profile
  await inside(page, "mi-undo-profile-vanilla-plus").click();
  await expect.poll(() => profileMods(page, "vanilla-plus")).not.toContain("night-lamp@1.0.0");
  expect(await profileMods(page, "ember-run")).toContain("night-lamp@1.0.0");
  await inside(page, "mi-close").click();
  await expect(frame(page)).toHaveCount(0);
});

test("a place that changes mid-run is skipped with Look again while the others finish", async ({ page }) => {
  await open(page, { start: [], cases: { [A]: {
    changeAfter: { "profile/vanilla-plus": { newOwner: true } },
  } } });
  const thirdId = await createProfile(page, "Third");
  await arrive(page, A);
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await inside(page, `mi-into-profile-${thirdId}`).click();
  await expect(inside(page, "mi-go")).toHaveText("Install in 3 places");
  await inside(page, "mi-go").click();

  await expect(inside(page, "mi-summary")).toBeVisible({ timeout: 15_000 });
  await expect(inside(page, "mi-summary-done")).toContainText("Installed in 2 places");
  await expect(inside(page, "mi-summary-failed")).toContainText("Vanilla plus");
  await expect(inside(page, "mi-summary-failed")).toContainText("Something changed here");
  expect(await profileMods(page, "ember-run")).toContain("night-lamp@1.0.0");
  expect(await profileMods(page, "vanilla-plus")).not.toContain("night-lamp@1.0.0");
  expect(await profileMods(page, thirdId)).toContain("night-lamp@1.0.0");

  // Look again opens today's single-place window for that place alone
  await inside(page, "mi-look-again-profile-vanilla-plus").click();
  await expect(inside(page, "mi-into-profile-vanilla-plus")).toHaveAttribute("aria-pressed", "true");
  await expect(inside(page, "mi-into-profile-ember-run")).toHaveAttribute("aria-pressed", "false");
  await expect(inside(page, "mi-row")).toBeVisible();
});

test("one failing in the middle does not stop the others, and Try again installs it", async ({ page }) => {
  await open(page, { start: [], cases: { [A]: {
    failByTarget: { "profile/vanilla-plus": { start: 1 } },
  } } });
  const thirdId = await createProfile(page, "Third");
  await arrive(page, A);
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await inside(page, `mi-into-profile-${thirdId}`).click();
  await inside(page, "mi-go").click();

  await expect(inside(page, "mi-summary")).toBeVisible({ timeout: 15_000 });
  await expect(inside(page, "mi-summary-done")).toContainText("Installed in 2 places");
  await expect(inside(page, "mi-summary-failed")).toContainText("Vanilla plus");
  await expect(inside(page, "mi-summary-failed")).toContainText("kiln.nexus can't be reached.");
  expect(await profileMods(page, "ember-run")).toContain("night-lamp@1.0.0");
  expect(await profileMods(page, "vanilla-plus")).not.toContain("night-lamp@1.0.0");
  expect(await profileMods(page, thirdId)).toContain("night-lamp@1.0.0");

  await inside(page, "mi-retry-profile-vanilla-plus").click();
  await expect(inside(page, "mi-summary-failed")).toHaveCount(0);
  await expect(inside(page, "mi-summary-done")).toContainText("Installed in 3 places");
  expect(await profileMods(page, "vanilla-plus")).toContain("night-lamp@1.0.0");
});

test("places needing their own decision stay out of the common button, while elsewhere is included", async ({ page }) => {
  await open(page, { start: [], cases: { [A]: {
    views: {
      "profile/ember-run": { row: "elsewhere", from: "github", have: "0.8.0" },
      "profile/vanilla-plus": { row: "newer", have: "2.0.0" },
    },
  } } });
  const thirdId = await createProfile(page, "Third");
  await page.evaluate(([url, id]) => {
    const seed = (window as unknown as { __kilnInstallSeed: { links: { cases: Record<string, { views: Record<string, unknown> }> } } }).__kilnInstallSeed;
    seed.links.cases[url].views[`profile/${id}`] = { row: "needs-kiln", needsKiln: ">=1.2.0", has: "1.0.0", kiln: "game" };
  }, [A, thirdId]);
  await arrive(page, A);
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await inside(page, `mi-into-profile-${thirdId}`).click();

  await expect(inside(page, "mi-place-profile-ember-run")).toContainText("Replaces your copy from GitHub");
  await expect(inside(page, "mi-place-profile-vanilla-plus")).toContainText("You have 2.0.0, which is newer.");
  await expect(inside(page, `mi-place-profile-${thirdId}`)).toContainText("Needs Kiln 1.2.0");
  await expect(inside(page, "mi-go")).toHaveText("Install in 1 place");

  // Picking the newer place alone gives today's window for it
  await inside(page, "mi-into-profile-ember-run").click();
  await inside(page, `mi-into-profile-${thirdId}`).click();
  await expect(inside(page, "mi-row")).toHaveAttribute("data-row", "newer");
  await expect(inside(page, "mi-keep")).toBeVisible();
  await expect(inside(page, "mi-use")).toBeVisible();

  // Picking ember-run + vanilla-plus and pressing Install installs only ember-run with confirmed=true
  await inside(page, "mi-into-profile-ember-run").click();
  await expect(inside(page, "mi-go")).toHaveText("Install in 1 place");
  await inside(page, "mi-go").click();
  await expect(inside(page, "mi-summary-done")).toContainText("Ember run");
  await expect(inside(page, "mi-summary-skipped")).toContainText("Vanilla plus");
  expect((await calls(page, "mod_install_start")).map((c) => [c.args.target, c.args.confirmed])).toEqual([
    [{ kind: "profile", id: "ember-run" }, true],
  ]);
});

test("two servers of which one asks: does not jump mid-work, installs the quiet one, offers Look for the asking one", async ({ page }) => {
  // With ?servers=3: Ember Isles is running (shroudforge asks to stop), Hollow Lab is stopped (adds directly).
  await open(page, { query: "&servers=3", cases: { [A]: {
    mod: { kind: "shroudforge", id: "night-lamp", version: "1.0.0" },
  } } });
  const beforeUrl = page.url();
  await inside(page, "mi-into-server-ember-isles").click();
  await inside(page, "mi-into-server-hollow-lab").click();
  await inside(page, "mi-into-profile-ember-run").click(); // leave the two servers picked
  await expect(inside(page, "mi-go")).toHaveText("Install in 2 places");
  await inside(page, "mi-go").click();

  await expect(inside(page, "mi-summary")).toBeVisible({ timeout: 15_000 });
  // Did not jump away in the middle of the work
  expect(page.url()).toBe(beforeUrl);
  await expect(inside(page, "mi-summary-done")).toContainText("Hollow Lab");
  await expect(inside(page, "mi-summary-asks")).toContainText("Ember Isles");
  expect((await calls(page, "mod_install_added")).map((c) => c.args.server)).toEqual(["hollow-lab"]);

  // Clicking Look opens Ember Isles's page and runs its stop/install dialog
  await inside(page, "mi-look-server-ember-isles").click();
  await expect(frame(page)).toHaveCount(0);
  await expect(page).toHaveURL(/#\/servers\/ember-isles\/mods/);
  await page.getByRole("button", { name: "Stop, install, start again" }).click();
  await expect.poll(async () => (await calls(page, "mod_install_added")).map((c) => c.args.server), { timeout: 30_000 })
    .toEqual(["hollow-lab", "ember-isles"]);
});

test("two servers that both ask: offered as toasts with Look without jumping", async ({ page }) => {
  // kiln-kindred-flame has MOCK_EFFECTS.changesCharacters so BOTH local servers ask a question first.
  await open(page, { query: "&servers=3", cases: { [A]: {
    look: { title: "Kindred Flame" },
    mod: { kind: "kiln", id: "kiln-kindred-flame", version: "1.0.0" },
  } } });
  const beforeUrl = page.url();
  await inside(page, "mi-into-server-ember-isles").click();
  await inside(page, "mi-into-server-hollow-lab").click();
  await inside(page, "mi-into-profile-ember-run").click();
  await inside(page, "mi-go").click();

  await expect(inside(page, "mi-summary")).toBeVisible({ timeout: 15_000 });
  expect(page.url()).toBe(beforeUrl);
  await expect(toast(page, "Kindred Flame is downloaded. Ember Isles has a question first.")).toBeVisible();
  await expect(toast(page, "Kindred Flame is downloaded. Hollow Lab has a question first.")).toBeVisible();
  await expect(toast(page, "Ember Isles has a question first.").getByRole("button", { name: "Look" })).toBeVisible();
  await expect(toast(page, "Hollow Lab has a question first.").getByRole("button", { name: "Look" })).toBeVisible();
});

test("two profiles with the same name are tellable apart by In use and mod count", async ({ page }) => {
  await open(page, { start: [] });
  const secondId = await createProfile(page, "Ember run");
  await arrive(page, A);
  await expect(inside(page, "mi-into-profile-ember-run")).toContainText("Ember run");
  await expect(inside(page, "mi-into-profile-ember-run")).toContainText("In use");
  await expect(inside(page, `mi-into-profile-${secondId}`)).toContainText("Ember run");
  await expect(inside(page, `mi-into-profile-${secondId}`)).toContainText("0 mods");
  await inside(page, `mi-into-profile-${secondId}`).click();
  await expect(inside(page, "mi-place-profile-ember-run")).toContainText("Ember run (In use)");
  await expect(inside(page, `mi-place-profile-${secondId}`)).toContainText("Ember run (0 mods)");
});

test("closing the window during a multi-place install finishes in the background and shows a toast", async ({ page }) => {
  await open(page, { cases: { [A]: { installMs: 700 } } });
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await inside(page, "mi-go").click();
  await expect(inside(page, "mi-close")).toHaveText("Keep going in the background");
  await inside(page, "mi-close").click();
  await expect(frame(page)).toHaveCount(0);
  await expect(toast(page, "Night Lamp installed in 2 places")).toBeVisible({ timeout: 15_000 });
  expect(await profileMods(page, "ember-run")).toContain("night-lamp@1.0.0");
  expect(await profileMods(page, "vanilla-plus")).toContain("night-lamp@1.0.0");
});

test("canceling the running place stops the rest; Try again shows its progress and says how it ended when closed", async ({ page }) => {
  await page.setViewportSize({ width: 1280, height: 800 });
  await open(page, { start: [], cases: { [A]: { transfer: { chunks: 6, chunkMs: 400, placeMs: 400 } } } });
  const thirdId = await createProfile(page, "Third");
  await arrive(page, A);
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await inside(page, `mi-into-profile-${thirdId}`).click();
  await inside(page, "mi-go").click();
  await expect(inside(page, "mi-act-step")).toHaveText("Downloading");
  await expect(inside(page, "mi-activity")).toBeInViewport({ ratio: 1 });
  await page.evaluate(async () => {
    const api = (await import("/src/api/commands.ts")) as unknown as { taskList: () => Promise<{ id: string; kind: string; state: string }[]>; taskCancel: (id: string) => Promise<void> };
    const running = (await api.taskList()).find((x) => x.kind === "mod_install" && x.state === "running")!;
    await api.taskCancel(running.id);
  });

  await expect(inside(page, "mi-summary-skipped")).toBeVisible({ timeout: 15_000 });
  await expect(inside(page, "mi-summary-skipped").getByText("Canceled. Nothing was changed.")).toHaveCount(3);
  await expect(inside(page, "mi-summary-failed")).toHaveCount(0);
  expect((await calls(page, "mod_install_start")).length).toBe(1);

  await inside(page, "mi-retry-profile-vanilla-plus").click();
  await expect(inside(page, "mi-result-profile-vanilla-plus").getByTestId("mi-act-step")).toHaveText("Downloading");
  await expect(inside(page, "mi-close")).toHaveText("Keep going in the background");
  await expect(inside(page, "mi-more")).not.toHaveClass(/\bon\b/);
  if (process.env.SHOTS !== "0") {
    await expect(inside(page, "mi-act-rate")).toContainText(/\/s/);
    mkdirSync(SHOTS, { recursive: true });
    await page.screenshot({ path: join(SHOTS, "multi-again.png") });
  }
  await inside(page, "mi-close").click();
  await expect(frame(page)).toHaveCount(0);
  await expect(toast(page, "Night Lamp installed in 1 place")).toBeVisible({ timeout: 15_000 });
  expect(await profileMods(page, "vanilla-plus")).toContain("night-lamp@1.0.0");
  expect(await profileMods(page, "ember-run")).not.toContain("night-lamp@1.0.0");
});

test("a late view answer for a place that was turned off is thrown away", async ({ page }) => {
  await open(page, { cases: { [A]: { viewMs: { "profile/vanilla-plus": 800 }, views: { "profile/vanilla-plus": { row: "newer", have: "9.9.9" } } } } });
  await expect(inside(page, "mi-row")).toHaveAttribute("data-row", "new");
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await expect(inside(page, "mi-place-profile-vanilla-plus")).toContainText("Looking at");
  // Turn it back off before its slow view returns
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await page.waitForTimeout(1000);
  await expect(inside(page, "mi-row")).toHaveAttribute("data-row", "new");
  await expect(frame(page)).not.toContainText("9.9.9");
});

test("same with from (GitHub) counts as something to do and links without downloading or a speed line; plain same stays skipped", async ({ page }) => {
  await open(page, {
    start: [],
    cases: {
      [A]: {
        views: {
          "profile/ember-run": { row: "same", key: "kiln/night-lamp", from: "github" },
          "profile/vanilla-plus": { row: "same", key: "kiln/night-lamp" },
        },
        transfer: { placeMs: 900 },
      },
    },
  });
  const thirdId = await createProfile(page, "Co-op Run");
  await page.evaluate(([url, id]) => {
    const seed = (window as unknown as { __kilnInstallSeed: { links: { cases: Record<string, { views: Record<string, unknown> }> } } }).__kilnInstallSeed;
    seed.links.cases[url].views[`profile/${id}`] = { row: "same", key: "kiln/night-lamp", from: "file" };
  }, [A, thirdId]);
  await arrive(page, A);
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await inside(page, `mi-into-profile-${thirdId}`).click();
  await expect(inside(page, "mi-place-profile-ember-run")).toContainText("Replaces your copy from GitHub");
  await expect(inside(page, "mi-place-profile-vanilla-plus")).toContainText("Already there");
  await expect(inside(page, `mi-place-profile-${thirdId}`)).toContainText("Replaces your copy from a file");
  await expect(inside(page, "mi-go")).toHaveText("Install in 2 places");
  await inside(page, "mi-go").click();

  await expect(inside(page, "mi-act-step")).toHaveText("Linking to kiln.nexus");
  await expect(inside(page, "mi-act-amount")).toHaveCount(0);
  await expect(inside(page, "mi-act-rate")).toHaveCount(0);
  await expect(inside(page, "mi-summary")).toBeVisible({ timeout: 10_000 });
  await expect(inside(page, "mi-summary-done")).toContainText("Ember run");
  await expect(inside(page, "mi-summary-done")).toContainText("Co-op Run");
  await expect(inside(page, "mi-summary-done")).toContainText("updates now come from kiln.nexus");
  await expect(inside(page, "mi-summary-already")).toContainText("Vanilla plus");
  // Zero downloads happened for linking same-file copies.
  expect(await downloads(page)).toEqual({});
});

test.describe("Deck", () => {
  test.use({ viewport: { width: 1280, height: 800 } });

  const emit = (page: Page, event: Record<string, unknown>) =>
    page.evaluate((e) => (window as unknown as W).__kilnMock.emit("kiln://gamepad", { ...e, device: "event9" }), event);
  async function pad(page: Page, button: string) {
    if (button === "a") await page.waitForTimeout(500);
    await emit(page, { kind: "button", button, pressed: true, repeat: false });
    await emit(page, { kind: "button", button, pressed: false, repeat: false });
    await page.waitForTimeout(60);
  }
  const at = (page: Page, selector: string) => page.evaluate((s) => !!document.activeElement?.matches(s), selector);
  const idle = (page: Page) => page.evaluate(() => new Promise<void>((ok) => {
    requestAnimationFrame(() => requestIdleCallback(() => ok(), { timeout: 2_000 }));
  }));
  async function seek(page: Page, selector: string) {
    for (let i = 0; i < 14 && !(await at(page, selector)); i++) {
      const was = await page.evaluateHandle(() => document.activeElement);
      await pad(page, "down");
      await idle(page);
      if (await page.evaluate((e) => e === document.activeElement, was)) { await pad(page, "right"); await idle(page); }
    }
    expect(await at(page, selector)).toBe(true);
  }

  test("A switches chips with check mark and aria-pressed, and installs in both profiles", async ({ page }) => {
    await open(page, { deck: true });
    await expect(inside(page, "mi-row")).toBeAttached();
    await expect(inside(page, "mi-into-profile-ember-run")).toHaveAttribute("aria-pressed", "true");
    await expect(inside(page, "mi-into-profile-ember-run").locator("svg")).toHaveCount(1);
    await expect.poll(() => at(page, "[data-testid='mi-into-profile-ember-run']")).toBe(true);
    // Move right across chips (Ember run -> Server: Ember Isles -> Vanilla plus) and press A to toggle it ON
    await pad(page, "right");
    await idle(page);
    await pad(page, "right");
    await idle(page);
    await expect.poll(() => at(page, "[data-testid='mi-into-profile-vanilla-plus']")).toBe(true);
    await pad(page, "a");
    await expect(inside(page, "mi-into-profile-vanilla-plus")).toHaveAttribute("aria-pressed", "true");
    await expect(inside(page, "mi-into-profile-vanilla-plus").locator("svg")).toHaveCount(1);
    await expect(inside(page, "mi-go")).toHaveText("Install in 2 places");
    await seek(page, "[data-testid='mi-go']");
    await pad(page, "a");
    await expect(inside(page, "mi-summary")).toBeVisible({ timeout: 15_000 });
    await expect(inside(page, "mi-summary-done")).toContainText("Installed in 2 places");
  });

  test("withdrawn or new owner uses one held A button for all picked places", async ({ page }) => {
    await open(page, { deck: true, cases: { [A]: { view: { newOwner: true } } } });
    await expect(inside(page, "mi-row")).toBeAttached();
    await expect(inside(page, "mi-into-profile-ember-run")).toHaveAttribute("aria-pressed", "true");
    await expect.poll(() => at(page, "[data-testid='mi-into-profile-ember-run']")).toBe(true);
    await pad(page, "right");
    await idle(page);
    await pad(page, "right");
    await idle(page);
    await expect.poll(() => at(page, "[data-testid='mi-into-profile-vanilla-plus']")).toBe(true);
    await pad(page, "a");
    await expect(frame(page)).toContainText("It comes from someone else now.");
    await seek(page, "[data-deck-id='mi-go']");
    await pad(page, "a");
    expect(await calls(page, "mod_install_start")).toEqual([]);
    await emit(page, { kind: "button", button: "a", pressed: true, repeat: false });
    await page.waitForTimeout(1600);
    await emit(page, { kind: "button", button: "a", pressed: false, repeat: false });
    await expect(inside(page, "mi-summary")).toBeVisible({ timeout: 15_000 });
    await expect(inside(page, "mi-summary-done")).toContainText("Installed in 2 places");
  });
});

// ---------------------------------------------------------------- pictures (desktop and Deck, 3 places picked)

test("picture: desktop with three places picked", async ({ page }) => {
  test.skip(process.env.SHOTS === "0", "pictures are off");
  await page.setViewportSize({ width: 1280, height: 800 });
  await open(page, { start: [], query: "&servers=3", cases: { [A]: {
    look: { title: "Night Lamp", maker: "Ember", version: "1.1.0", size: 4_800_000, summary: "A warm lantern that stays lit through the Shroud." },
    views: {
      "profile/ember-run": { row: "older", have: "1.0.2" },
      "profile/vanilla-plus": { row: "elsewhere", from: "github", have: "1.0.0" },
      "server/ember-isles": { row: "new", update: true, running: true },
    },
  } } });
  await arrive(page, A);
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await inside(page, "mi-into-server-ember-isles").click();
  await expect(inside(page, "mi-go")).toHaveText("Install in 3 places");
  await expect(inside(page, "mi-go")).toBeEnabled();
  mkdirSync(SHOTS, { recursive: true });
  await page.waitForTimeout(450);
  await page.screenshot({ path: join(SHOTS, "multi-desktop.png") });
});

test("picture: Deck with three places picked", async ({ page }) => {
  test.skip(process.env.SHOTS === "0", "pictures are off");
  await page.setViewportSize({ width: 1280, height: 800 });
  await open(page, { start: [], deck: true, cases: { [A]: {
    look: { title: "Night Lamp", maker: "Ember", version: "1.1.0", size: 4_800_000, summary: "A warm lantern that stays lit through the Shroud." },
    views: {
      "profile/ember-run": { row: "older", have: "1.0.2" },
      "profile/vanilla-plus": { row: "new" },
    },
  } } });
  const thirdId = await createProfile(page, "Co-op Run");
  await page.evaluate(([url, id]) => {
    const seed = (window as unknown as { __kilnInstallSeed: { links: { cases: Record<string, { views: Record<string, unknown> }> } } }).__kilnInstallSeed;
    seed.links.cases[url].views[`profile/${id}`] = { row: "same", key: "kiln/night-lamp" };
  }, [A, thirdId]);
  await arrive(page, A);
  await expect(inside(page, "mi-row")).toBeAttached();
  await page.waitForTimeout(550); // past Deck settle guard
  await inside(page, "mi-into-profile-vanilla-plus").click();
  await expect(inside(page, "mi-into-profile-vanilla-plus")).toHaveAttribute("aria-pressed", "true");
  await inside(page, `mi-into-profile-${thirdId}`).click();
  await expect(inside(page, `mi-into-profile-${thirdId}`)).toHaveAttribute("aria-pressed", "true");
  await expect(inside(page, "mi-go")).toHaveText("Install in 2 places");
  await expect(inside(page, "mi-go")).toBeEnabled();
  mkdirSync(SHOTS, { recursive: true });
  await page.waitForTimeout(450);
  await page.screenshot({ path: join(SHOTS, "multi-deck.png") });
});
