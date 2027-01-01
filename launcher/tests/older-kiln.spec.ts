// Going back to a Kiln without room for one of the player's worlds (since 1.0.6; src/components/OlderKilnDialog.tsx): one
// question at every way back: a version picked on Runtime (both editions), the launcher's own step back before Play, the
// channel switched back, a server set back, and the Deck. The newer Kiln stays unless the player says otherwise, and
// where every world fits nothing is asked. Browser mock: __kilnMock.setTightWorlds (src/api/mock.ts).
import { expect, test, type Page } from "@playwright/test";
import { RELEASE_CHANNEL } from "../src/api/channel";

const mock = (page: Page, f: string, ...args: unknown[]) =>
  page.evaluate(([f, args]) => (window as unknown as { __kilnMock: Record<string, (...a: unknown[]) => unknown> }).__kilnMock[f as string](...(args as unknown[])), [f, args] as const);
const update = (page: Page, f: string, ...args: unknown[]) =>
  page.evaluate(([f, args]) => (window as unknown as { __kilnUpdateMock: Record<string, (...a: unknown[]) => unknown> }).__kilnUpdateMock[f as string](...(args as unknown[])), [f, args] as const);
const calls = async (page: Page, cmd: string) => ((await mock(page, "calls")) as string[]).filter((c) => c === cmd).length;

const ITEMS = { kind: "items", count: 9310, room: 8192, kiln: "1.0.6" };
const PLACED = { kind: "templates-placed", count: 8400, room: 8192, kiln: "1.0.6" };
const world = (name: string, reasons: object[], n = 0) =>
  ({ world: `6f1c2a3b-0000-4000-8000-00000000000${n}`, name, files: [`remote/world${n}.ksd`], kiln: "1.0.6", reasons });

async function open(page: Page, route: string, query = "") {
  await page.goto(`/${query}#${route}`);
  await page.locator(".k-splash").waitFor({ state: "detached" });
}
/** Kiln 1.0.6 in the game, 1.0.5 beside it in the list, and these worlds in the game's folders. */
async function with112(page: Page, worlds: object[] = [world("Embervale", [ITEMS])]) {
  await mock(page, "setRuntimeBundles", ["1.0.6", "1.0.5"], "1.0.6");
  await mock(page, "setTightWorlds", worlds);
}
/** Runtime with those versions in its list (it reads the list when it opens). */
async function runtimeWith(page: Page, versions: string[], installed: string, worlds: object[], query = "") {
  await open(page, "/", query);
  await mock(page, "setRuntimeBundles", versions, installed);
  await mock(page, "setTightWorlds", worlds);
  await page.evaluate(() => { location.hash = "#/runtime"; });
}
const pick = async (page: Page, version: string, button: "Roll back" | "Update") => {
  await page.locator('[role="row"]').filter({ hasText: version }).getByRole("button", { name: button }).click();
  await page.getByRole("dialog").getByRole("button", { name: "Install", exact: true }).click();
};
const ask = (page: Page) => page.getByTestId("older-kiln");
const stay = (page: Page) => page.getByTestId("older-kiln-stay");

const rollBack = (page: Page) => pick(page, "1.0.5", "Roll back");

for (const [edition, query] of [["direct build", ""], ["Nexus build", "?dist=nexus"]] as const) {
  test(`Runtime, ${edition}: the question names each world and what it loses; stay, back up and go back, or just go back`, async ({ page }) => {
    await runtimeWith(page, ["1.0.6", "1.0.5"], "1.0.6", [world("Embervale", [ITEMS]), world("Old Keep", [PLACED], 1)], query);
    await rollBack(page);

    await expect(page.getByRole("dialog", { name: "Kiln 1.0.5 has no room for these worlds" })).toBeVisible();
    const rows = page.getByTestId("older-kiln-world");
    await expect(rows).toHaveCount(2);
    await expect(rows.nth(0)).toContainText("Embervale");
    await expect(rows.nth(0)).toContainText("9,310 kinds of items, and Kiln 1.0.5 has room for 8,192");
    await expect(rows.nth(1)).toContainText("Old Keep");
    await expect(rows.nth(1)).toContainText("Kiln 1.0.5 can't save a world with more than 8,192");
    await expect(page.getByTestId("older-kiln-note")).toContainText("lose from their backpacks can't be brought back");
    await expect(page.locator(".k-modal-foot button")).toHaveText(["Stay on Kiln 1.0.6", "Back up and go back", "Go back without a backup"]);

    // the newer Kiln stays with Enter, with Escape, and with nothing done
    await expect(stay(page)).toBeFocused();
    await page.keyboard.press("Enter");
    await expect(ask(page)).toHaveCount(0);
    await rollBack(page);
    await expect(stay(page)).toBeFocused();
    await page.keyboard.press("Escape");
    await expect(ask(page)).toHaveCount(0);
    expect(await calls(page, "runtime_rollback")).toBe(0);
    expect(await calls(page, "saves_backup")).toBe(0);

    await rollBack(page);
    await page.getByTestId("older-kiln-backup").click();
    await expect(page.locator(".k-toast", { hasText: "Backup saved" })).toBeVisible();
    await expect(page.locator(".k-toast", { hasText: "Kiln 1.0.5 installed" })).toBeVisible({ timeout: 15_000 });
    expect(await calls(page, "saves_backup")).toBe(1);
    expect(await calls(page, "runtime_rollback")).toBe(1);

    await with112(page);
    await rollBack(page);
    await expect(page.getByRole("dialog", { name: "Kiln 1.0.5 has no room for this world" })).toBeVisible();
    await page.getByTestId("older-kiln-back").click();
    await expect.poll(() => calls(page, "runtime_rollback")).toBe(2);
    expect(await calls(page, "saves_backup")).toBe(1);
  });
}

test("nothing is asked where every world fits", async ({ page }) => {
  await runtimeWith(page, ["1.0.6", "1.0.5"], "1.0.6", []);
  await rollBack(page);
  await expect.poll(() => calls(page, "runtime_rollback")).toBe(1);
  await expect(ask(page)).toHaveCount(0);
});

test("a game that went back already is not asked again, nor on the way up", async ({ page }) => {
  await runtimeWith(page, ["1.0.6", "1.0.5", "1.0.4"], "1.0.5", [world("Embervale", [ITEMS])]);
  await pick(page, "1.0.4", "Roll back");
  await expect(page.locator(".k-toast", { hasText: "Kiln 1.0.4 installed" })).toBeVisible({ timeout: 15_000 });
  await pick(page, "1.0.6", "Update");
  await expect(page.locator(".k-toast", { hasText: "Kiln 1.0.6 installed" })).toBeVisible({ timeout: 15_000 });
  expect([await calls(page, "runtime_rollback"), await calls(page, "runtime_install")]).toEqual([1, 1]);
  await expect(ask(page)).toHaveCount(0);
});

test("a backup that fails goes nowhere: the window says why and the newer Kiln stays preselected", async ({ page }) => {
  await runtimeWith(page, ["1.0.6", "1.0.5"], "1.0.6", [world("Embervale", [ITEMS])]);
  await mock(page, "planCommand", "saves_backup", { error: { code: "io", message: "The disk is full" } });
  await rollBack(page);
  await page.getByTestId("older-kiln-backup").click();
  await expect(page.getByTestId("older-kiln-failed")).toContainText("The disk is full");
  await expect(stay(page)).toBeFocused();
  expect(await calls(page, "runtime_rollback")).toBe(0);
});

test("Play's own step back: stay starts the game with the newer Kiln, Escape starts nothing", async ({ page }) => {
  await open(page, "/");
  await with112(page);
  await mock(page, "scriptStart", { scale: 0.02 });
  await mock(page, "setSwitchBack", "1.0.6", "1.0.5");
  const play = page.getByRole("button", { name: /^Play / }).first();
  await play.click();
  await expect(ask(page)).toContainText("Embervale");
  await page.keyboard.press("Escape");
  await expect(ask(page)).toHaveCount(0);
  expect(await calls(page, "launch_play")).toBe(0);

  await play.click();
  await stay(page).click();
  await expect.poll(() => calls(page, "launch_play"), { timeout: 15_000 }).toBe(1);
  expect(await calls(page, "runtime_install")).toBe(0);
  await mock(page, "stopGame");
});

test.describe("the channel switched back", () => {
  const back = (page: Page) => page.getByRole("dialog", { name: "Switch back to the release?" });
  async function beta(page: Page) {
    await open(page, "/settings/online");
    await with112(page);
    await update(page, "beta", 3, "1.0.6");
    await update(page, "channelOffer", RELEASE_CHANNEL, "1.0.5");
    await page.getByTestId("beta-mark").click();
    await back(page).getByRole("button", { name: "Switch back" }).click();
  }

  test("asks before anything is saved or downloaded", async ({ page }) => {
    await beta(page);
    await expect(ask(page)).toContainText("The older launcher puts Kiln 1.0.5 into your game at the next Play.");
    await expect(ask(page)).toContainText("Embervale");
    await stay(page).click();
    await expect(ask(page)).toHaveCount(0);
    await expect(back(page)).toHaveCount(0);
    expect(await update(page, "switches")).toEqual([]);
    expect(await calls(page, "app_settings_set")).toBe(0);

    await page.getByTestId("beta-mark").click();
    await back(page).getByRole("button", { name: "Switch back" }).click();
    await page.getByTestId("older-kiln-back").click();
    await expect(page.getByRole("dialog", { name: "Ready: 1.0.5" })).toBeVisible({ timeout: 8000 });
    expect(await update(page, "switches")).toEqual([{ channel: RELEASE_CHANNEL, restore: false }]);
  });

  test("a server's world too; and when nobody can say which Kiln comes, only what the worlds need", async ({ page }) => {
    await open(page, "/settings/online");
    await with112(page, []);
    await mock(page, "setServer", { running: false, installed: "1.0.6" });
    await mock(page, "setTightWorlds", [world("Hearth", [ITEMS])], "lab");
    await update(page, "beta", 3, "1.0.6");
    await update(page, "channelOffer", RELEASE_CHANNEL, "1.0.5");
    await page.getByTestId("beta-mark").click();
    await back(page).getByRole("button", { name: "Switch back" }).click();
    await expect(ask(page)).toContainText("Hearth, on the server Lab server");
    await expect(ask(page)).toContainText("A server keeps its Kiln until you install another one on it");
    await stay(page).click();

    await mock(page, "planCommand", "update_switch_worlds", { result: { from: "1.0.6", version: null,
      places: [{ gameId: "client-steam", serverId: null, name: null, worlds: [world("Embervale", [ITEMS])] }] } });
    await page.getByTestId("beta-mark").click();
    await back(page).getByRole("button", { name: "Switch back" }).click();
    await expect(page.getByRole("dialog", { name: "An older Kiln may have no room for this world" })).toBeVisible();
    await expect(page.getByTestId("older-kiln-world")).toHaveText("EmbervaleIt needs Kiln 1.0.6 or newer.");
  });
});

test("a server set back: asked before it is stopped; its own world is backed up", async ({ page }) => {
  await open(page, "/servers/lab/overview");
  await with112(page, []);
  await mock(page, "setServer", { running: true, installed: "1.0.6" });
  await mock(page, "setTightWorlds", [world("Hearth", [PLACED])], "lab");
  const setBack = async () => {
    await page.getByRole("button", { name: "More server actions" }).click();
    await page.getByRole("menuitem", { name: "Update Kiln…" }).click();
    const dlg = page.getByRole("dialog", { name: "Update Kiln" });
    await dlg.getByLabel("Runtime bundle").selectOption("1.0.5");
    await dlg.getByRole("button", { name: "Update", exact: true }).click();
  };
  await setBack();
  await expect(ask(page)).toContainText("Hearth, on the server Lab server");
  await stay(page).click();
  await expect(ask(page)).toHaveCount(0);
  expect(await calls(page, "server_stop")).toBe(0);
  expect(await calls(page, "server_deploy")).toBe(0);

  await setBack();
  await page.getByTestId("older-kiln-backup").click();
  const panel = page.locator(".k-sact");
  await expect(panel).toHaveAttribute("data-state", "done", { timeout: 30_000 });
  await expect(panel.locator(".k-sact-title")).toContainText("1.0.5");
  expect(await calls(page, "server_backup_create")).toBe(1);
  expect(await calls(page, "server_deploy")).toBe(1);
});

test("Deck: whole button labels, the newer Kiln focused, B starts nothing, and back with a backup", async ({ page }) => {
  await page.setViewportSize({ width: 1280, height: 800 });
  await open(page, "/deck", "?deck=steamdeck");
  const press = async (button: string) => {
    for (const pressed of [true, false]) await mock(page, "emit", "kiln://gamepad", { kind: "button", button, pressed, repeat: false, device: "event9" });
  };
  await with112(page, Array.from({ length: 6 }, (_, n) => world(`Citadel ${n}`, [ITEMS, PLACED], n)));
  await mock(page, "scriptStart", { scale: 0.02 });
  await mock(page, "setSwitchBack", "1.0.6", "1.0.5");
  const mouth = page.locator('[data-deck-id="mouth"]'), first = page.locator('[data-deck-id="older-kiln-stay"]');
  await mouth.click();
  await expect(page.getByTestId("older-kiln-world")).toHaveCount(6);
  await expect(first).toBeFocused();
  expect(await page.locator(".deck-dialog-buttons button").evaluateAll((all) => all.length === 3 && all.every((b) => b.scrollWidth <= b.clientWidth + 1))).toBe(true);
  await press("b");
  await expect(ask(page)).toHaveCount(0);
  expect(await calls(page, "launch_play")).toBe(0);

  await mouth.click();
  await expect(first).toBeFocused();
  await press("right");
  await expect(page.locator('[data-deck-id="older-kiln-backup"]')).toBeFocused();
  await press("a");
  await expect.poll(() => calls(page, "launch_play"), { timeout: 20_000 }).toBe(1);
  expect(await calls(page, "saves_backup")).toBe(1);
  expect(await calls(page, "runtime_install")).toBe(1);
  await mock(page, "stopGame");
});
