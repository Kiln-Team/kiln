// kiln.nexus in mod updates, as the player sees it (browser mock: src/modInstall/site/mock.ts over the install mock):
// the warning on a version taken down, the one list of mods that may be the site's, and the yes before a mod that changed
// hands goes in, in both desktop looks and on the Deck with a controller. The last tests take the pictures in English,
// German and French (SHOTS=0 skips).
import { mkdirSync } from "node:fs";
import { join } from "node:path";
import { expect, test, type Page } from "@playwright/test";

const SHOTS = process.env.SHOTS_DIR || join(import.meta.dirname, "..", "..", ".out", "launcher", "site-shots");

type Seed = Record<string, unknown>;
type Look = "new" | "classic";
interface Call { command: string; args: Record<string, unknown> }
interface W {
  __kilnInstallSeed: unknown;
  __kilnInstallMock: { calls: () => Call[] };
  __kilnMock: { emit: (n: string, v: unknown) => void };
}
interface Plan { groups: { mods: { id: string; confirmed: boolean }[] }[] }

const PULLED = { key: "kiln/weather-plus", version: "1.4.2", name: "Weather Plus", pulled: "harmful", goBack: { kind: "kiln", id: "weather-plus", version: "1.3.0", hash: "mock-older" } };
const NOTES = [PULLED, { key: "kiln/big-stacks", name: "Big Stacks", gone: true }, { key: "kiln/more-hotbars", name: "More Hotbars", outdated: true }];
const QUESTIONS = [{ key: "kiln/night-sky", name: "Night Sky", version: "0.9.0", sameFile: true }, { key: "native/hud-tweaks", name: "HUD Tweaks", version: "1.0.0" }];
const PACK = { name: "New Items", mods: ["kiln/new-items", "kiln/night-sky"] };
const HANDS = { "kiln/new-items": { ownerChanged: true } };
const MORE = {
  "kiln/weather-plus": {
    beta: true,
    brings: [{ kind: "kiln", id: "cloud-core", name: "Cloud Core", version: "1.0.0", neededBy: "Weather Plus" }],
    leaves: [{ kind: "kiln", id: "drizzle", name: "Drizzle" }],
  },
};

async function open(page: Page, { seed, look = "new", deck = false }: { seed?: Seed; look?: Look; deck?: boolean } = {}) {
  await page.addInitScript((s) => { (window as unknown as W).__kilnInstallSeed = s; }, seed ?? {});
  await page.goto(`/?look=${look}${deck ? "&deck=steamdeck" : ""}#/`);
  if (deck) await expect.poll(() => focused(page)).toBe("mouth");
  else await page.locator(".k-splash").waitFor({ state: "detached" });
}
const calls = async (page: Page, command: string) =>
  (await page.evaluate(() => (window as unknown as W).__kilnInstallMock.calls())).filter((c) => c.command === command);
const versionOf = (page: Page, mod: string) => page.evaluate(async (m) => {
  const api = (await import("/src/api/commands.ts")) as unknown as { profileGet: (p: string) => Promise<{ mods: Record<string, { id: string; version: string }[]> }> };
  return (await api.profileGet("ember-run")).mods.kiln.find((x) => x.id === m)?.version ?? null;
}, mod);

const list = (page: Page) => page.locator(".k-hero, .k-d6-load").getByRole("list", { name: "Mods" });
const row = (page: Page, name: string) => list(page).getByRole("listitem").filter({ has: page.getByText(name, { exact: true }) });
const win = (page: Page) => page.getByRole("dialog");
const toast = (page: Page, text: string) => page.locator(".k-toast").filter({ hasText: text });
const openDetails = async (page: Page, name: string) => {
  await row(page, name).getByRole("button", { name, exact: true }).click();
  await expect(page.getByTestId("details-update")).toBeVisible();
};

for (const look of ["new", "classic"] as const) {
  test(`a version taken down says so in its row and page, with Go back and Remove (${look} look)`, async ({ page }) => {
    await open(page, { seed: { site: { notes: NOTES } }, look });
    const line = row(page, "Weather Plus").getByTestId("site-row");
    await expect(line).toContainText("May be harmful", { timeout: 10_000 });
    await expect(line.getByTestId("site-remove")).toHaveText("Remove");
    await expect(line.getByTestId("site-goback")).toHaveText("Go back to 1.3.0");
    await expect(row(page, "Big Stacks").getByTestId("site-row")).toHaveText("No longer on kiln.nexus");
    await expect(row(page, "More Hotbars").getByTestId("site-row")).toHaveText("Failed a newer Kiln check");

    await openDetails(page, "Weather Plus");
    const note = page.getByTestId("site-note");
    await expect(note).toContainText("Weather Plus 1.4.2 may be harmful, so kiln.nexus took it down. Go back to 1.3.0, or remove it. Kiln doesn't remove it by itself.");
    // Kiln removes nothing by itself: Remove is the list's own dialog
    await note.getByTestId("site-note-remove").click();
    await expect(win(page)).toContainText("Weather Plus");
    await page.keyboard.press("Escape");
    await expect(win(page)).toHaveCount(0);
    expect(await versionOf(page, "weather-plus")).toBe("1.4.2");

    await note.getByTestId("site-note-goback").click();
    await expect.poll(() => versionOf(page, "weather-plus")).toBe("1.3.0");
    await expect(row(page, "Weather Plus").getByTestId("site-row")).toHaveCount(0);
  });

  test(`a version taken down leads with its Update when a newer one is good (${look} look)`, async ({ page }) => {
    await open(page, { seed: { mods: { "kiln/weather-plus": { offer: "1.5.0" } }, site: { notes: [{ ...PULLED, pulled: "removed" }] } }, look });
    // (the row has its Update button; the other ways out are on the page)
    await expect(row(page, "Weather Plus").getByTestId("site-row")).toHaveText("Taken down by kiln.nexus", { timeout: 10_000 });
    await expect(row(page, "Weather Plus").getByTestId("row-update")).toHaveText("Update 1.5.0");

    await openDetails(page, "Weather Plus");
    const note = page.getByTestId("site-note");
    await expect(note).toContainText("kiln.nexus took down Weather Plus 1.4.2. Update to 1.5.0.");
    await expect(note.getByRole("button")).toHaveText(["Update 1.5.0", "What's new", "Go back to 1.3.0", "Remove"]);
    await expect(page.getByTestId("details-update").getByTestId("row-update")).toHaveCount(1);
    // the classic row is too narrow for both beside the panel, and a cut button is no button: the panel has it
    if (look === "classic") await expect(row(page, "Weather Plus").getByTestId("row-update")).toBeHidden();
    await note.getByTestId("row-update").click();
    await expect.poll(() => versionOf(page, "weather-plus")).toBe("1.5.0");
    await expect(note).toHaveCount(0);
  });
}

test("a version taken down that the player keeps says how to get the newer one", async ({ page }) => {
  await open(page, { seed: { mods: { "kiln/weather-plus": { offer: "1.5.0" } }, choices: { "kiln/weather-plus": "stay" }, site: { notes: [PULLED] } } });
  await expect(row(page, "Weather Plus").getByTestId("site-row")).toContainText("May be harmful", { timeout: 10_000 });
  await openDetails(page, "Weather Plus");
  await expect(page.getByTestId("site-note")).toContainText("Version 1.5.0 is out, but you chose to keep this one. To get it, choose “Ask me”. Go back to 1.3.0, or remove it.");
});

test("a choice about updates counts for all mods of a download, and says so", async ({ page }) => {
  await open(page, { seed: { site: { downloads: [PACK] } } });
  await expect(row(page, "New Items").getByTestId("row-update")).toBeVisible({ timeout: 10_000 });
  const panel = page.getByTestId("details-update");
  await openDetails(page, "New Items");
  await expect(panel.getByTestId("site-together")).toHaveText("Counts for both mods of New Items.");
  await panel.getByRole("radio", { name: "Automatic" }).click();
  await expect(panel.getByRole("radio", { name: "Automatic" })).toBeChecked();
  await openDetails(page, "Night Sky");
  await expect(panel.getByTestId("site-together")).toHaveText("Counts for both mods of New Items.");
  await expect(panel.getByRole("radio", { name: "Automatic" })).toBeChecked();
  expect((await calls(page, "mod_updates_set")).map((c) => c.args)).toEqual([{ change: { what: "mod", kind: "kiln", id: "new-items", choice: "automatic" } }]);
});

/** From now on the check says this of a mod that comes from kiln.nexus. */
async function fromSite(page: Page, mod: string, patch: Record<string, unknown>) {
  await page.evaluate(async ([m, p]) => {
    const mock = (window as unknown as { __kilnUpdatesMock: { set: (id: string, patch: unknown) => void } }).__kilnUpdatesMock;
    mock.set(m as string, { source: { provider: "catalog", destination: "kiln.nexus", origin: "receipt", authenticated: false }, ...(p as object) });
    const api = (await import("/src/api/updates.ts")) as unknown as { updatesCheck: (r: unknown) => Promise<unknown> };
    await api.updatesCheck({ offline: true });
  }, [mod, patch] as const);
}

test("a check of kiln.nexus that failed says Couldn't check wherever the mod shows", async ({ page }) => {
  await open(page);
  await expect(row(page, "New Items").getByTestId("row-update")).toBeVisible({ timeout: 10_000 });
  await fromSite(page, "weather-plus", { state: "unknown", reason: "network", stale: true });
  await expect(row(page, "Weather Plus").getByTestId("row-blocked")).toContainText("Couldn't check");
  await expect(row(page, "Weather Plus").getByTestId("row-update")).toHaveCount(0);
  await openDetails(page, "Weather Plus");
  await expect(page.getByTestId("details-update")).toContainText("Couldn't check Weather Plus. Check again.");

  await page.getByRole("button", { name: "Check for updates" }).click();
  await expect(toast(page, "1 mod has an update")).toContainText("could not be checked.");
  await page.getByTestId("update-all").click();
  await expect(win(page).getByTestId("update-group")).toHaveCount(1);
  await expect(win(page).getByTestId("update-blocked")).toContainText("Weather Plus");
  await expect(win(page).getByTestId("update-blocked")).toContainText("Couldn't check");
});

test("mods that may be on kiln.nexus are asked about in one list, once", async ({ page }) => {
  await open(page, { seed: { site: { questions: [{ ...QUESTIONS[0], adult: true }, QUESTIONS[1]] } } });
  const strip = page.getByTestId("site-questions");
  await expect(strip).toHaveText("2 mods look like ones on kiln.nexus.", { timeout: 10_000 });

  // "Not now" keeps the question
  await page.getByTestId("site-look").click();
  await expect(win(page).getByTestId("site-question")).toHaveCount(2);
  // the project labelled Adult says so, the other does not
  await expect(win(page).getByTestId("site-question").first().getByTestId("adult-chip")).toHaveText("Adult");
  await expect(win(page).getByTestId("adult-chip")).toHaveCount(1);
  await expect(win(page)).toContainText("Checking for updates never tells us which mods you have");
  await win(page).getByRole("button", { name: "Not now" }).click();
  await expect(win(page)).toHaveCount(0);
  await expect(strip).toBeVisible();
  expect(await calls(page, "mod_updates_match")).toHaveLength(0);

  // the same file is on already, a name alone is not
  await page.getByTestId("site-look").click();
  await expect(win(page).getByRole("switch", { name: "Update Night Sky from kiln.nexus" })).toBeChecked();
  await expect(win(page).getByRole("switch", { name: "Update HUD Tweaks from kiln.nexus" })).not.toBeChecked();
  await win(page).getByTestId("site-save").click();
  await expect(win(page)).toHaveCount(0);
  await expect(strip).toHaveCount(0);
  expect((await calls(page, "mod_updates_match")).map((c) => c.args)).toEqual([
    { kind: "kiln", id: "night-sky", yes: true }, { kind: "native", id: "hud-tweaks", yes: false }]);
});

test("the mods of one download are one question, and all of them are checked after a yes", async ({ page }) => {
  await open(page, { seed: { site: { questions: [{ ...QUESTIONS[0], with: [{ key: "kiln/new-items", name: "New Items" }] }] } } });
  await expect(page.getByTestId("site-questions")).toHaveText("2 mods look like ones on kiln.nexus.", { timeout: 10_000 });
  await page.getByTestId("site-look").click();
  await expect(win(page).getByTestId("site-question")).toHaveCount(1);
  await expect(win(page).getByTestId("site-question")).toContainText("Night Sky, New Items");
  await win(page).getByTestId("site-save").click();
  await expect(win(page)).toHaveCount(0);
  expect((await calls(page, "mod_updates_match")).map((c) => c.args)).toEqual([{ kind: "kiln", id: "night-sky", yes: true }]);
});

test("a mod that changed hands goes in only after a yes", async ({ page }) => {
  await open(page, { seed: { site: { from: HANDS } } });
  await row(page, "New Items").getByTestId("row-update").click();
  const owner = win(page).getByTestId("site-owner");
  await expect(owner).toContainText("New Items changed hands");
  await expect(owner).toContainText("Someone else publishes it on kiln.nexus now.");
  await expect(win(page)).toContainText("From kiln.nexus");
  await expect(win(page).getByTestId("update-go")).toBeDisabled();
  expect(await calls(page, "mod_updates_update")).toHaveLength(0);

  await owner.getByTestId("site-yes").click();
  await expect(owner).toContainText("You said yes.");
  await win(page).getByTestId("update-go").click();
  await expect(toast(page, "New Items is now 1.1.0")).toBeVisible();
  const [sent] = await calls(page, "mod_updates_update");
  expect((sent.args.plan as Plan).groups[0].mods[0].confirmed).toBe(true);
});

test("Update all leaves a new owner out until the yes, and says what comes and goes", async ({ page }) => {
  await open(page, { seed: { mods: { "kiln/weather-plus": { offer: "1.5.0" } }, site: { from: { ...HANDS, ...MORE } } } });
  await page.getByTestId("update-all").click();
  const group = (name: string) => win(page).getByTestId("update-group").filter({ hasText: name });
  await expect(group("New Items").getByRole("switch")).toBeDisabled();
  await expect(group("New Items").getByRole("switch")).not.toBeChecked();
  // what is asked is as easy to read as the rest
  await expect(group("New Items").locator(".k-mi-mods")).toHaveCSS("opacity", "1");
  await expect(win(page).getByTestId("update-go")).toHaveText("Update 1 mod");
  await expect(group("Weather Plus").getByTestId("site-brings")).toHaveText("Also adds Cloud Core 1.0.0, which Weather Plus needs.");
  await expect(group("Weather Plus").getByTestId("site-leaves")).toHaveText("Takes out Drizzle: the new version no longer has it.");
  await expect(group("Weather Plus")).toContainText("This is a beta: the project has no release yet.");

  await group("New Items").getByTestId("site-yes").click();
  await expect(group("New Items").getByRole("switch")).toBeChecked();
  await expect(win(page).getByTestId("update-go")).toHaveText("Update 2 mods");
});

for (const deck of [false, true]) {
  test(`a mod that an update needs newer is updated in its group, with both versions${deck ? " (Deck)" : ""}`, async ({ page }) => {
    if (deck) await page.setViewportSize({ width: 1280, height: 800 });
    // (nobody could say whether Weather Plus itself has an update: it goes with New Items all the same)
    await open(page, { deck, seed: { mods: { "kiln/new-items": { needsNewer: { "kiln/weather-plus": "2.0.0" } }, "kiln/weather-plus": { why: "not-checked" } } } });
    if (deck) {
      await mods(page);
      await seek(page, id("mods-update-all"));
      await pad(page, "a");
    } else await page.getByTestId("update-all").click();
    const window = deck ? deckWin(page) : win(page);
    const group = window.getByTestId("update-group").filter({ hasText: "New Items" });
    const main = group.locator(".k-mi-mod").filter({ hasText: "Weather Plus" });
    await expect(main).toContainText("1.4.2 → 2.0.0");
    await expect(main.getByTestId("update-newer")).toHaveText("New Items needs this version.");
    await expect(group).toContainText("These update together.");
    await expect(window.getByTestId("update-blocked").filter({ hasText: "Weather Plus" })).toHaveCount(0);
    await expect(window.getByTestId("update-go")).toHaveText("Update 2 mods");
    if (deck) return;
    await win(page).getByTestId("update-go").click();
    await expect.poll(async () => [await versionOf(page, "new-items"), await versionOf(page, "weather-plus")]).toEqual(["1.1.0", "2.0.0"]);
    await win(page).getByRole("button", { name: "Undo" }).click();
    await expect.poll(async () => [await versionOf(page, "new-items"), await versionOf(page, "weather-plus")]).toEqual(["1.0.0", "1.4.2"]);
  });
}

test("a new owner the check did not know is asked about when the engine refuses", async ({ page }) => {
  const refused = { code: "conflict", message: "New Items comes from someone else now.", detail: { reason: "new-owner" } };
  await open(page, { seed: { mods: { "kiln/new-items": { fail: refused } }, site: { from: { "kiln/new-items": { ownerChanged: true, late: true } } } } });
  await row(page, "New Items").getByTestId("row-update").click();
  const result = win(page).getByTestId("result-failed");
  await expect(result).toContainText("New Items changed hands.");
  // the yes is given where the new plan names the change, never on what the old one knew
  await expect(result.getByTestId("site-yes")).toHaveCount(0);
  await result.getByTestId("result-look").click();
  await expect(win(page).getByTestId("update-go")).toBeDisabled();
  await win(page).getByTestId("site-yes").click();
  await win(page).getByTestId("update-go").click();
  await expect.poll(() => versionOf(page, "new-items")).toBe("1.1.0");
});

// ---------------------------------------------------------------- the Deck

const emit = (page: Page, event: Record<string, unknown>) =>
  page.evaluate((e) => (window as unknown as W).__kilnMock.emit("kiln://gamepad", { ...e, device: "event9" }), event);
async function tap(page: Page, button: string) {
  await emit(page, { kind: "button", button, pressed: true, repeat: false });
  await emit(page, { kind: "button", button, pressed: false, repeat: false });
  await page.waitForTimeout(60);
}
/** A press by someone who has seen what is there: right after a change these dialogs take none (src/deck/settle.ts). */
async function pad(page: Page, button: string) {
  if (["a", "x", "y"].includes(button)) await page.waitForTimeout(500);
  await tap(page, button);
}
async function holdA(page: Page, ms: number) {
  await emit(page, { kind: "button", button: "a", pressed: true, repeat: false });
  await page.waitForTimeout(ms);
  await emit(page, { kind: "button", button: "a", pressed: false, repeat: false });
  await page.waitForTimeout(60);
}
const focused = (page: Page) => page.evaluate(() => (document.activeElement as HTMLElement | null)?.dataset?.deckId ?? null);
const screen = (page: Page) => page.evaluate(() => document.querySelector("[data-deck-screen]")?.getAttribute("data-deck-screen") ?? null);
const id = (x: string) => `[data-deck-id="${x}"]`;
// (the same walk as updates-deck.spec.ts)
const at = (page: Page, selector: string) => page.evaluate((s) => !!document.activeElement?.matches(s), selector);
// (left first: a list's switches and links sit side by side, and the list can be long)
const WAYS = ["left", "down", "right", "up"] as const;
type Moves = Map<string, Map<string, string>>;
/** The first step towards a stop with a way not tried yet, over the moves seen so far. */
function towardsUntried(moves: Moves, from: string) {
  const seen = new Set([from]);
  const queue: [string, string | null][] = [[from, null]];
  for (const [stop, first] of queue) {
    for (const [way, to] of moves.get(stop) ?? []) {
      if (seen.has(to)) continue;
      seen.add(to);
      if ((moves.get(to)?.size ?? 0) < WAYS.length) return first ?? way;
      queue.push([to, first ?? way]);
    }
  }
  return null;
}
/** Until the page is done with what it was told: its next frame is drawn and nothing waits to run. */
const idle = (page: Page) => page.evaluate(() => new Promise<void>((ok) => {
  requestAnimationFrame(() => requestIdleCallback(() => ok(), { timeout: 2_000 }));
}));
/** Walks the focus to the element with the D-pad alone, trying each way from every stop it finds. Fails when none gets
 *  there: the controller cannot reach it. */
async function seek(page: Page, selector: string) {
  const here = () => page.evaluate((s) => {
    const el = document.activeElement as HTMLElement;
    el.dataset.seek ??= String(Math.random()).slice(2);
    return { stop: el.dataset.seek, found: el.matches(s) };
  }, selector);
  let moves: Moves = new Map();
  let now = await here();
  for (let press = 0, again = 0; press < 250 && !now.found; press++) {
    const known = moves.get(now.stop) ?? new Map<string, string>();
    moves.set(now.stop, known);
    const way = WAYS.find((w) => !known.has(w)) ?? towardsUntried(moves, now.stop);
    if (!way) {
      // (a screen that was still filling up: what is there now is walked once more)
      if (++again > 3) break;
      await page.waitForTimeout(700);
      moves = new Map();
      now = await here();
      continue;
    }
    await pad(page, way);
    await idle(page);
    const next = await here();
    known.set(way, next.stop);
    now = next;
  }
  await expect.poll(() => at(page, selector), { message: `the D-pad reaches ${selector}` }).toBe(true);
}

/** One press of RB or LB, until the screen it opens is there: on a slow machine the next press would run past it. */
async function step(page: Page, button: string) {
  const was = await screen(page);
  await pad(page, button);
  await expect.poll(async () => ![was, null].includes(await screen(page)), { timeout: 5000 }).toBe(true).catch(() => {});
}
async function mods(page: Page) {
  for (let i = 0; i < 10 && (await screen(page)) !== "mods"; i++) await step(page, "rb");
  await expect.poll(() => screen(page)).toBe("mods");
}
const modPage = (page: Page) => page.locator('[data-deck-dialog="mod-details"]');
const deckWin = (page: Page) => page.locator('[data-deck-dialog="mod-updates"]').getByRole("dialog");
async function openMod(page: Page, mod: string) {
  await seek(page, id(`mod-kiln-${mod}`));
  await pad(page, "y");
  await expect(modPage(page)).toBeVisible();
}

test("on the Deck the matching list opens from the Mods screen, and starts on Not now", async ({ page }) => {
  await open(page, { seed: { site: { questions: QUESTIONS } }, deck: true });
  await mods(page);
  await seek(page, id("mods-site-match"));
  await expect(page.locator(id("mods-site-match"))).toHaveText("2 mods on kiln.nexus?");
  await pad(page, "a");
  await expect(deckWin(page).getByTestId("site-question")).toHaveCount(2);
  // saving takes kiln.nexus as a source: the focus does not start there
  await expect(deckWin(page).getByRole("button", { name: "Not now" })).toBeFocused();
  await seek(page, '[data-testid="site-save"]');
  await pad(page, "a");
  await expect(deckWin(page)).toHaveCount(0);
  expect((await calls(page, "mod_updates_match")).map((c) => c.args.yes)).toEqual([true, false]);
  await expect(page.locator(id("mods-site-match"))).toHaveCount(0);
});

test("on the Deck a new owner takes a held A, and the focus never starts on it", async ({ page }) => {
  await open(page, { seed: { site: { from: HANDS, downloads: [PACK] } }, deck: true });
  await mods(page);
  await openMod(page, "new-items");
  await expect(modPage(page).getByTestId("site-together")).toHaveText("Counts for both mods of New Items.");
  await seek(page, id("mi-update"));
  await pad(page, "a");
  await expect(deckWin(page).getByTestId("site-owner")).toContainText("New Items changed hands");
  await expect(deckWin(page).getByRole("button", { name: "Cancel" })).toBeFocused();
  const yes = id("site-yes-kiln/new-items");
  await seek(page, yes);
  await pad(page, "a");
  await holdA(page, 600);
  await expect(deckWin(page).locator(yes)).toBeVisible();
  await holdA(page, 1500);
  await expect(deckWin(page).getByTestId("site-owner")).toContainText("You said yes.");
  await seek(page, '[data-testid="update-go"]');
  await pad(page, "a");
  await expect.poll(() => versionOf(page, "new-items")).toBe("1.1.0");
});

test("on the Deck a version taken down warns on its row and page, with Go back and Remove", async ({ page }) => {
  await open(page, { seed: { site: { notes: NOTES } }, deck: true });
  await mods(page);
  await expect(page.locator(id("mod-kiln-weather-plus"))).toContainText("May be harmful");
  await openMod(page, "weather-plus");
  const note = modPage(page).getByTestId("deck-site-note");
  await expect(note).toContainText("Weather Plus 1.4.2 may be harmful, so kiln.nexus took it down.");
  await expect(page.locator(id("site-goback"))).toBeFocused();
  await seek(page, id("site-remove"));
  await pad(page, "a");
  await expect(page.locator('[data-deck-dialog="remove"]')).toBeVisible();
  await pad(page, "b");
  await expect(page.locator('[data-deck-dialog="remove"]')).toHaveCount(0);
  expect(await versionOf(page, "weather-plus")).toBe("1.4.2");

  await mods(page);
  await openMod(page, "weather-plus");
  await seek(page, id("site-goback"));
  await pad(page, "a");
  await expect.poll(() => versionOf(page, "weather-plus")).toBe("1.3.0");
});

test("on the Deck a version taken down starts on its Update, and one press puts the good one in", async ({ page }) => {
  await open(page, { seed: { mods: { "kiln/weather-plus": { offer: "1.5.0" } }, site: { notes: NOTES } }, deck: true });
  await mods(page);
  await openMod(page, "weather-plus");
  await expect(modPage(page).getByTestId("deck-site-note")).toContainText("Update to 1.5.0.");
  await expect(page.locator(id("mi-update"))).toHaveCount(1);
  await expect(page.locator(id("mi-update"))).toBeFocused();
  await pad(page, "a");
  await expect.poll(() => versionOf(page, "weather-plus")).toBe("1.5.0");
  await expect(modPage(page).getByTestId("deck-site-note")).toHaveCount(0);
});

// ---------------------------------------------------------------- pictures

/** The language, as Settings sets it (as updates-install.spec.ts). */
async function language(page: Page, tag: string) {
  await page.evaluate(async (t) => {
    const api = (await import("/src/api/commands.ts")) as unknown as { appSettingsGet: () => Promise<Record<string, unknown>>; appSettingsSet: (s: unknown) => Promise<unknown> };
    await api.appSettingsSet({ ...(await api.appSettingsGet()), language: t });
    const i18n = (await import("/src/i18n/index.ts")) as unknown as { ensureLanguage: (p: string) => Promise<void>; setLanguage: (p: string) => void };
    await i18n.ensureLanguage(t);
    i18n.setLanguage(t);
    localStorage.setItem("kiln.language", t);
  }, tag);
  await expect.poll(() => page.evaluate(() => document.documentElement.lang)).toBe(tag);
}
async function shot(page: Page, name: string) {
  mkdirSync(SHOTS, { recursive: true });
  await page.waitForTimeout(450); // windows scale in (k-pop)
  await page.screenshot({ path: join(SHOTS, `${name}.png`) });
}
const all = { mods: { "kiln/weather-plus": { offer: "1.5.0" } }, site: { notes: NOTES, questions: QUESTIONS, downloads: [{ name: "Weather Plus", mods: ["kiln/weather-plus", "kiln/big-stacks"] }], from: { ...HANDS, ...MORE } } };

for (const lang of ["en", "de", "fr"]) {
  for (const look of ["new", "classic"] as const) {
    test(`pictures: ${look} look, ${lang}`, async ({ page }) => {
      test.skip(process.env.SHOTS === "0", "pictures are off");
      await open(page, { seed: all, look });
      await expect(page.getByTestId("site-questions")).toBeVisible({ timeout: 10_000 });
      await fromSite(page, "weather-plus", { state: "available", candidateVersion: "1.5.0" });
      await language(page, lang);
      await shot(page, `${look}-list-${lang}`);
      await page.locator('button[data-mod-key$="weather-plus"]').first().click();
      await expect(page.getByTestId("site-note")).toBeVisible();
      await shot(page, `${look}-mod-${lang}`);
      await page.getByTestId("site-look").click();
      await expect(win(page).getByTestId("site-match")).toBeVisible();
      await shot(page, `${look}-match-${lang}`);
      await page.keyboard.press("Escape");
      await expect(win(page)).toHaveCount(0);
      await page.getByTestId("update-all").click();
      await expect(win(page).getByTestId("site-owner")).toBeVisible();
      await shot(page, `${look}-owner-${lang}`);
    });
  }

  test(`pictures: Deck, ${lang}`, async ({ page }) => {
    test.skip(process.env.SHOTS === "0", "pictures are off");
    test.slow(); // every step by D-pad: 25 s on a quiet machine
    await open(page, { seed: all, deck: true });
    await fromSite(page, "weather-plus", { state: "available", candidateVersion: "1.5.0" });
    await mods(page);
    await language(page, lang);
    await shot(page, `deck-list-${lang}`);
    await openMod(page, "weather-plus");
    await shot(page, `deck-mod-${lang}`);
    await pad(page, "b");
    await seek(page, id("mods-site-match"));
    await pad(page, "a");
    await expect(deckWin(page).getByTestId("site-match")).toBeVisible();
    await shot(page, `deck-match-${lang}`);
    await pad(page, "b");
    await seek(page, id("mods-update-all"));
    await pad(page, "a");
    await expect(deckWin(page).getByTestId("site-owner")).toBeVisible();
    await shot(page, `deck-owner-${lang}`);
  });
}
