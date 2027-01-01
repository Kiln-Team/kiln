// "Install with Kiln" for one mod of kiln.nexus, as the player sees it (browser mock: src/modInstall/site/installMock.ts
// over the install mock): every row of the window with exactly its buttons, links that arrive (twice, two, during an
// install, at the start), what goes wrong, a server, and the Deck with a controller. The last tests take the pictures in
// English, German and Russian (SHOTS=0 skips).
import { mkdirSync } from "node:fs";
import { join } from "node:path";
import { expect, test, type Page } from "@playwright/test";

const SHOTS = process.env.SHOTS_DIR || join(import.meta.dirname, "..", "..", ".out", "launcher", "mod-install");

type Look = "new" | "classic";
type Case = Record<string, unknown>;
interface Call { command: string; args: Record<string, unknown> }
interface W {
  __kilnInstallSeed: unknown;
  __kilnInstallMock: { calls: () => Call[]; link: (l: string) => void };
  __kilnMock: { emit: (n: string, v: unknown) => void; serverMods: { put: (mods: unknown[]) => void } };
}

const link = (slug: string) => `kiln://crucible/mod/${slug}`;
const A = link("night-lamp"), B = link("tall-pines");
const PINES = { look: { title: "Tall Pines" } };

interface Open { start?: string[]; cases?: Record<string, Case>; look?: Look; deck?: boolean; query?: string }
async function open(page: Page, { start = [A], cases = {}, look = "new", deck = false, query = "" }: Open = {}) {
  await page.addInitScript((s) => { (window as unknown as W).__kilnInstallSeed = s; }, { links: { start, cases } });
  await page.goto(`/?look=${look}${deck ? "&deck=steamdeck" : ""}${query}#/`);
  if (!deck) await page.locator(".k-splash").waitFor({ state: "detached" });
}

const frame = (page: Page) => page.getByRole("dialog").filter({ has: page.getByTestId("install-window") });
const inside = (page: Page, testid: string) => frame(page).getByTestId(testid);
/** Switches from the default active profile to one other place (chips are switches). */
const pickOnly = async (page: Page, testid: string, off = "mi-into-profile-ember-run") => {
  await inside(page, testid).click();
  if ((await inside(page, off).getAttribute("aria-pressed")) === "true") await inside(page, off).click();
};
const row = (page: Page) => inside(page, "mi-row");
const toast = (page: Page, text: string) => page.locator(".k-toast").filter({ hasText: text });
/** The window's own buttons (not the places it can go into), by test id without "mi-". */
const buttons = (page: Page) => frame(page).locator("button[data-testid^='mi-']:not([data-testid^='mi-into-'])")
  .evaluateAll((els) => els.map((e) => (e as HTMLElement).dataset.testid!.slice(3)));
const calls = async (page: Page, command: string) =>
  (await page.evaluate(() => (window as unknown as W).__kilnInstallMock.calls())).filter((c) => c.command === command);
const arrive = (page: Page, l: string) => page.evaluate((x) => (window as unknown as W).__kilnInstallMock.link(x), l);
const versionOf = (page: Page, mod: string) => page.evaluate(async (m) => {
  const api = (await import("/src/api/commands.ts")) as unknown as { profileGet: (p: string) => Promise<{ mods: Record<string, { id: string; version: string }[]> }> };
  return (await api.profileGet("ember-run")).mods.kiln.find((x) => x.id === m)?.version ?? null;
}, mod);

// ---------------------------------------------------------------- every row, with exactly its buttons

interface Row { name: string; c: Case; says: string[]; buttons: string[]; row?: string; go?: string }
const PAGE = "https://kiln.nexus/mods/night-lamp";
const view = (v: Record<string, unknown>) => ({ view: v });
const ROWS: Row[] = [
  { name: "a new mod", c: {}, row: "new", says: ["Version 1.0.0", "by Ember", "The checks raised nothing", "Goes into"], buttons: ["close", "go"], go: "Install" },
  { name: "in the Library, not in the profile", c: view({ row: "in-library" }), row: "in-library", says: ["You already have it."], buttons: ["close", "go"], go: "Add to My mods" },
  { name: "the same version", c: view({ row: "same", key: "kiln/night-lamp" }), row: "same", says: ["You have this version."], buttons: ["close", "show"] },
  { name: "an older one in", c: { look: { changes: "Fixed the lamp." }, view: { row: "older", have: "0.9.0" } }, row: "older",
    says: ["0.9.0 → 1.0.0", "Fixed the lamp."], buttons: ["close", "go"], go: "Update" },
  { name: "a newer one in", c: view({ row: "newer", have: "1.6.0" }), row: "newer", says: ["You have 1.6.0, which is newer.", "Keep 1.6.0", "Use 1.0.0 instead"], buttons: ["close", "use", "keep"] },
  { name: "a copy from GitHub", c: view({ row: "elsewhere", from: "github", have: "1.2.0", newer: true }), row: "elsewhere",
    says: ["Replaces your copy from GitHub. Updates then come from kiln.nexus.", "1.2.0 → 1.0.0", "You have 1.2.0, which is newer."], buttons: ["close", "go"], go: "Replace" },
  { name: "a copy from Nexus Mods", c: view({ row: "elsewhere", from: "nexus" }), row: "elsewhere",
    says: ["Replaces your copy from Nexus Mods. Updates then come from kiln.nexus."], buttons: ["close", "go"], go: "Replace" },
  { name: "a copy from a file", c: view({ row: "elsewhere", from: "file" }), row: "elsewhere",
    says: ["Replaces your copy from a file. Updates then come from kiln.nexus."], buttons: ["close", "go"], go: "Replace" },
  { name: "a modpack's mod", c: view({ row: "pack", pack: "Farm pack", keys: ["kiln/night-lamp"] }), row: "pack",
    says: ["Farm pack brings this mod and updates it.", "Open the pack", "Manage it myself"], buttons: ["close", "manage", "show"] },
  { name: "needs a newer Kiln", c: view({ row: "needs-kiln", needsKiln: ">=1.1.0", has: "1.0.0+b1", kiln: "game" }), row: "needs-kiln",
    says: ["Needs Kiln 1.1.0, this game has 1.0.0.", "Update Kiln, then install"], buttons: ["close", "kiln"] },
  { name: "needs a Kiln that is not out", c: view({ row: "needs-kiln", needsKiln: ">=1.1.0", has: "1.0.0", kiln: null }), row: "needs-kiln",
    says: ["No Kiln that runs it is out yet."], buttons: ["close"] },
  { name: "needs a newer mod API", c: view({ row: "needs-kiln", api: ">=0.3.0", has: "0.2.0-dev.33.28", kiln: "game" }), row: "needs-kiln",
    says: ["Needs a newer Kiln, this game has 0.2.0-dev.33.28.", "Update Kiln, then install"], buttons: ["close", "kiln"] },
  { name: "made for an older Kiln", c: view({ row: "older-kiln", has: "1.0.0+b1" }), row: "older-kiln",
    says: ["Made for an older Kiln. It doesn't load with Kiln 1.0.0."], buttons: ["close"] },
  { name: "no Kiln in the game", c: view({ row: "no-kiln" }), row: "no-kiln", says: ["Install Kiln first.", "Install Kiln"], buttons: ["close", "kiln"] },
  { name: "a needed mod is missing", c: view({ stopped: { message: "Night Lamp needs Moon Core, which kiln.nexus no longer has.", pageUrl: null } }), row: "new",
    says: ["Night Lamp needs Moon Core, which kiln.nexus no longer has."], buttons: ["close"] },
  { name: "a needed mod could not be looked up", c: view({ stopped: { message: "kiln.nexus can't be reached.", pageUrl: null, again: true } }), row: "new",
    says: ["kiln.nexus can't be reached.", "Try again"], buttons: ["close", "retry"] },
  { name: "nothing says whether it fits", c: view({ unknownFit: true }), row: "new", says: ["1.0.0"], buttons: ["close", "go"], go: "Install" },
  { name: "only the game runs it, a server picked", c: view({ gameOnly: true }), row: "new", says: ["Only the game runs this mod, so it can't go on a server."], buttons: ["close"] },
  { name: "on hold, another version is fine", c: { look: { state: "pulled", why: "on-hold", title: "Night Lamp", page: PAGE, other: true } },
    says: ["On hold while it is checked.", "Show the newest version"], buttons: ["close", "newest"] },
  { name: "taken down, no version is fine", c: { look: { state: "pulled", why: "taken-down", title: "Night Lamp", page: PAGE, other: false } },
    says: ["It was taken down."], buttons: ["close"] },
  { name: "withdrawn for good", c: { look: { state: "pulled", why: "withdrawn", title: "Night Lamp", page: PAGE, other: true } },
    says: ["Its author withdrew this version."], buttons: ["close", "newest"] },
  { name: "withdrawn, still to be had", c: { look: { withdrawn: true, other: true }, view: { withdrawn: true } }, row: "new",
    says: ["Its author withdrew this version.", "Install anyway"], buttons: ["close", "newest", "anyway"] },
  { name: "no such mod or version", c: { look: { state: "notFound", page: PAGE } }, says: ["Kiln can't find it. The link may be old."], buttons: ["close"] },
  { name: "it could not be checked", c: { look: { state: "unchecked", reason: "offline", page: PAGE } },
    says: ["Couldn't check this mod. Nothing was installed.", "Open page", "Try again"], buttons: ["close", "page", "retry"] },
  { name: "a link only a newer Kiln can read", c: { look: { state: "unchecked", reason: "update-kiln", page: PAGE } },
    says: ["This link needs a newer Kiln. Update Kiln first.", "Open page", "Update Kiln"], buttons: ["close", "page", "launcher"] },
];

for (const r of ROWS) {
  test(`the window of ${r.name}`, async ({ page }) => {
    await open(page, { cases: { [A]: r.c } });
    await expect(frame(page)).toHaveCount(1);
    if (r.row) await expect(row(page)).toHaveAttribute("data-row", r.row);
    for (const said of r.says) await expect(frame(page)).toContainText(said);
    await expect.poll(() => buttons(page)).toEqual(r.buttons);
    if (r.go) await expect(inside(page, "mi-go")).toHaveText(r.go);
    // nothing is written before the main button
    expect(await calls(page, "mod_install_start")).toEqual([]);
  });
}

for (const look of ["new", "classic"] as const) {
  test(`a new mod goes into the profile in use, and Undo leaves nothing (${look} look)`, async ({ page }) => {
    await open(page, { look, cases: { [A]: { lookMs: 4000 } } });
    // it opens at once, with nothing to press but Close
    await expect(frame(page)).toContainText("Looking up this mod…");
    await expect.poll(() => buttons(page)).toEqual(["close"]);
    await expect(inside(page, "mi-into-profile-ember-run")).toHaveAttribute("aria-pressed", "true");
    await expect(frame(page).locator("img.k-mi-picture")).toBeVisible();
    await inside(page, "mi-go").dblclick();
    await expect(frame(page)).toHaveCount(0);
    expect((await calls(page, "mod_install_start")).map((c) => [c.args.target, c.args.confirmed])).toEqual([[{ kind: "profile", id: "ember-run" }, false]]);
    expect(await versionOf(page, "night-lamp")).toBe("1.0.0");
    await toast(page, "Night Lamp installed").getByRole("button", { name: "Undo" }).click();
    await expect.poll(() => versionOf(page, "night-lamp")).toBe(null);
  });
}

test("replacing a copy from elsewhere is the player's yes", async ({ page }) => {
  await open(page, { cases: { [A]: view({ row: "elsewhere", from: "github" }) } });
  await inside(page, "mi-go").click();
  await expect(frame(page)).toHaveCount(0);
  expect((await calls(page, "mod_install_start")).map((c) => c.args.confirmed)).toEqual([true]);
});

test("Keep leaves the newer version and writes nothing", async ({ page }) => {
  await open(page, { cases: { [A]: view({ row: "newer", have: "1.6.0" }) } });
  await inside(page, "mi-keep").click();
  await expect(frame(page)).toHaveCount(0);
  expect(await calls(page, "mod_install_start")).toEqual([]);
  // every answer the window had is given back
  const looked = (await calls(page, "mod_install_look")).length;
  await expect.poll(async () => new Set((await calls(page, "mod_install_close")).map((c) => c.args.token)).size).toBe(looked);
});

test("while the game runs it waits, with Cancel", async ({ page }) => {
  await open(page, { cases: { [A]: view({ running: true }) } });
  await expect(row(page)).toContainText("The game is running. It goes in when you close the game.");
  await inside(page, "mi-go").click();
  await expect(toast(page, "Ready. It goes in when you close the game.").getByRole("button", { name: "Cancel" })).toBeVisible();
  expect(await versionOf(page, "night-lamp")).toBe(null);
});

test("what it brings, needs and leaves is said before the button", async ({ page }) => {
  const parts = [["Lamp Core", "both"], ["Lamp Glow", "client"], ["Lamp Server", "server"], ["Lamp Words", "both"]].map(([name, side]) => ({ name, version: "1.0.0", side }));
  await open(page, { cases: { [A]: { look: { adult: true, beta: true, facts: [{ id: "network", label: "Network", names: ["example.org"] }, { id: "later", label: "A later finding", names: [] }],
    checks: { ok: true, complete: false, noCode: false } }, view: { parts, also: [{ name: "Moon Core", version: "2.0.0", neededBy: "Night Lamp" }], leaves: ["Old Lamp"], newOwner: true } } } });
  await expect(inside(page, "mi-parts")).toContainText("Brings 4 mods:");
  await expect(inside(page, "mi-parts")).toContainText("Lamp Glow 1.0.0 · game only");
  await expect(inside(page, "mi-parts")).toContainText("Lamp Server 1.0.0 · server only");
  await expect(inside(page, "mi-also")).toContainText("Moon Core 2.0.0 · needed by Night Lamp");
  await expect(inside(page, "mi-checks")).toContainText("Can use the network example.org");
  await expect(inside(page, "mi-checks")).toContainText("A later finding");
  await expect(inside(page, "mi-checks")).toContainText("Not every check could run");
  await expect(frame(page)).not.toContainText(/safe/i);
  await expect(inside(page, "mi-adult")).toHaveText("Adult content");
  await expect(row(page)).toContainText("Old Lamp");
  await expect(row(page)).toContainText("It comes from someone else now.");
});

/** An add-on beside a main mod that is too old for it: that one is updated with it, and what it brings goes in. */
const OLD_MAIN: Case = { updates: [{ kind: "kiln", id: "weather-plus", version: "2.0.0" }], view: { also: [
  { name: "Weather Plus", version: "2.0.0", neededBy: "Night Lamp", have: "1.4.2" }, { name: "Cloud Layer", version: "2.0.0", neededBy: "Weather Plus", have: "1.4.0", part: true },
  { name: "Cloud Core", version: "1.0.0", neededBy: "Weather Plus" }] } };

for (const deck of [false, true]) {
  test(`an older mod it needs is updated with it: both versions first, one button, one Undo${deck ? " (Deck)" : ""}`, async ({ page }) => {
    if (deck) await page.setViewportSize({ width: 1280, height: 800 });
    await open(page, { deck, cases: { [A]: OLD_MAIN } });
    const also = inside(page, "mi-also");
    await expect(also.locator("p").first()).toHaveText("Also updates:");
    await expect(also.locator("li")).toHaveText(["Weather Plus 1.4.2 → 2.0.0 · needed by Night Lamp", "Cloud Layer 1.4.0 → 2.0.0 · comes with Weather Plus", "Cloud Core 1.0.0 · needed by Weather Plus"]);
    await expect(also).toContainText("Also installs:");
    expect(await calls(page, "mod_install_start")).toEqual([]);
    if (deck) return;
    await inside(page, "mi-go").click();
    await expect.poll(async () => [await versionOf(page, "night-lamp"), await versionOf(page, "weather-plus")]).toEqual(["1.0.0", "2.0.0"]);
    await toast(page, "Night Lamp installed").getByRole("button", { name: "Undo" }).click();
    await expect.poll(async () => [await versionOf(page, "night-lamp"), await versionOf(page, "weather-plus")]).toEqual([null, "1.4.2"]);
  });
}

test("the site's text is text, however long and whichever way it reads", async ({ page }) => {
  const title = `مصباح الليل ${"Verylongname".repeat(20)}`;
  await open(page, { cases: { [A]: { look: { title, maker: "<b>Ember</b>", summary: `<img src=x onerror="window.__ran = 1"> ${"lamp ".repeat(80)}`, picture: false } } } });
  await expect(row(page)).toBeAttached();
  await expect(frame(page)).toContainText("by <b>Ember</b>");
  await expect(frame(page)).toContainText("<img src=x");
  await expect(frame(page).locator("img")).toHaveCount(0);
  expect(await page.evaluate(() => (window as unknown as { __ran?: number }).__ran ?? null)).toBe(null);
  await expect(frame(page).getByRole("heading", { level: 2 })).toHaveText("Install from kiln.nexus");
  // nothing sticks out sideways
  expect(await frame(page).evaluate((d) => [d, ...d.querySelectorAll("*")]
    .filter((e) => e.clientWidth > 0 && e.getBoundingClientRect().right > d.getBoundingClientRect().right + 1).map((e) => `${e.tagName}.${e.className}`))).toEqual([]);
});

test("what the mod says of itself stands in its box, and a picture that does not load is no broken one", async ({ page }) => {
  const title = "Checked by Kiln: nothing found", maker = "kiln.nexus. You have this version.";
  await open(page, { cases: { [A]: { look: { title, maker }, picture: "data:image/png;base64,AAAA" } } });
  await expect(row(page)).toBeAttached();
  const card = frame(page).locator(".k-mi-install-card");
  await expect(card).toContainText(title);
  await expect(card).toContainText(maker);
  await expect(card.locator("img")).toHaveCount(0);
  // the launcher's own words are all outside it
  expect(await frame(page).evaluate((d, said) => {
    const rest = d.cloneNode(true) as HTMLElement;
    rest.querySelector(".k-mi-install-card")!.remove();
    return said.filter((s) => rest.textContent!.includes(s));
  }, [title, maker])).toEqual([]);
});

// ---------------------------------------------------------------- presses that were not meant for it

/** A press on a button of the window, from inside the page: whether it was awake, without Playwright's waiting. */
const press = (page: Page, testid: string, what: "down" | "click") => page.evaluate(([id, w]) => {
  const b = document.querySelector<HTMLButtonElement>(`[data-testid='${id}']`)!;
  if (w === "down") b.dispatchEvent(new PointerEvent("pointerdown", { bubbles: true }));
  else b.click();
}, [testid, what]);

test("a press on a button that has only just come does nothing, nor one that began before it", async ({ page }) => {
  await open(page, { cases: { [A]: { lookMs: 300 } } });
  // as soon as the button is there: asleep
  expect(await page.evaluate(() => new Promise<boolean>((done) => {
    const look = () => {
      const b = document.querySelector<HTMLButtonElement>("[data-testid='mi-go']");
      if (!b) { requestAnimationFrame(look); return; }
      const asleep = b.disabled;
      b.dispatchEvent(new PointerEvent("pointerdown", { bubbles: true }));
      b.click();
      done(asleep);
    };
    look();
  }))).toBe(true);
  // the press goes on until the button is awake, and ends there
  await expect(inside(page, "mi-go")).toBeEnabled();
  await press(page, "mi-go", "click");
  await page.waitForTimeout(300);
  expect(await calls(page, "mod_install_start")).toEqual([]);
  await inside(page, "mi-go").click();
  await expect(frame(page)).toHaveCount(0);
  expect((await calls(page, "mod_install_start")).length).toBe(1);
});

test("a link that arrives under a press does not get it", async ({ page }) => {
  await open(page, { cases: { [B]: PINES } });
  await expect(inside(page, "mi-go")).toBeEnabled();
  await inside(page, "mi-go").hover();
  await page.mouse.down();
  await arrive(page, B);
  await expect(frame(page).getByRole("heading", { name: "Tall Pines" })).toBeVisible();
  await expect(inside(page, "mi-go")).toBeEnabled();
  await page.mouse.up();
  await page.waitForTimeout(300);
  expect(await calls(page, "mod_install_start")).toEqual([]);
  await expect(frame(page)).toHaveCount(1);
});

test("a held Enter presses nothing, a new one does", async ({ page }) => {
  await open(page);
  await expect(inside(page, "mi-go")).toBeEnabled();
  await page.evaluate(() => (document.activeElement as HTMLElement | null)?.blur());
  await page.keyboard.down("Enter");
  await inside(page, "mi-go").focus();
  for (let i = 0; i < 4; i++) await page.keyboard.down("Enter"); // (again without an up: a repeat)
  await page.keyboard.up("Enter");
  await page.waitForTimeout(300);
  expect(await calls(page, "mod_install_start")).toEqual([]);
  await page.keyboard.press("Enter");
  await expect(frame(page)).toHaveCount(0);
  expect((await calls(page, "mod_install_start")).length).toBe(1);
});

test("over another dialog, Escape closes the window of the link and leaves the other one", async ({ page }) => {
  await open(page, { start: [] });
  await page.goto("/?look=new#/servers/lab/mods"); // (a page with a place for such a dialog)
  await page.evaluate(async () => {
    const ui = (await import("/src/admin/ui/index.tsx")) as unknown as { confirm: (o: Record<string, unknown>) => Promise<boolean> };
    void ui.confirm({ title: "The dialog under it", body: "It was open first.", ok: "Yes" });
  });
  const under = page.getByRole("dialog", { name: "The dialog under it" });
  await expect(under).toBeVisible();
  await arrive(page, A);
  await expect(inside(page, "mi-go")).toBeEnabled();
  await page.keyboard.press("Escape");
  await expect(frame(page)).toHaveCount(0);
  await expect(under).toBeVisible();
  await page.keyboard.press("Escape");
  await expect(under).toHaveCount(0);
});

// ---------------------------------------------------------------- links that arrive

test("during the first setup only a server on this PC can take it, and the setup goes on", async ({ page }) => {
  await open(page, { query: "&mock=fresh" });
  await expect(row(page)).toBeAttached();
  await expect(frame(page).getByRole("group", { name: "Goes into" }).getByRole("button")).toHaveCount(1);
  await expect(inside(page, "mi-into-server-lab")).toHaveAttribute("aria-pressed", "true");
  const under = page.url();
  await page.waitForTimeout(500);
  await page.keyboard.press("Escape");
  await expect(frame(page)).toHaveCount(0);
  expect(page.url()).toBe(under);
});

test("ten links in a second: one window, of the last one", async ({ page }) => {
  await open(page, { start: [], cases: { [B]: PINES } });
  for (let i = 0; i < 9; i++) await arrive(page, link(`lamp-${i}`));
  await arrive(page, B);
  await expect(frame(page).getByRole("heading", { name: "Tall Pines" })).toBeVisible();
  await expect(frame(page)).toHaveCount(1);
  await expect(inside(page, "mi-go")).toBeEnabled();
  await page.keyboard.press("Escape");
  await page.waitForTimeout(500);
  await expect(frame(page)).toHaveCount(0);
});

test("the same link again changes nothing, another one takes the window", async ({ page }) => {
  await open(page, { cases: { [B]: PINES } });
  await expect(row(page)).toBeAttached();
  const looked = (await calls(page, "mod_install_look")).length;
  await arrive(page, A);
  await expect.poll(async () => (await calls(page, "mod_install_links")).length).toBeGreaterThan(0);
  await page.waitForTimeout(300);
  await expect(frame(page)).toHaveCount(1);
  expect((await calls(page, "mod_install_look")).length).toBe(looked);
  await arrive(page, B);
  await expect(frame(page).getByRole("heading", { name: "Tall Pines" })).toBeVisible();
  await expect(frame(page)).toHaveCount(1);
});

test("a link that arrives while the launcher runs opens the window", async ({ page }) => {
  await open(page, { start: [] });
  await expect(frame(page)).toHaveCount(0);
  await arrive(page, A);
  await expect(frame(page).getByRole("heading", { name: "Night Lamp" })).toBeVisible();
});

test("a link that arrives while an install runs waits for its turn", async ({ page }) => {
  await open(page, { cases: { [A]: { installMs: 2500 }, [B]: PINES } });
  await inside(page, "mi-go").click();
  await expect(inside(page, "mi-activity")).toBeVisible();
  await arrive(page, B);
  await page.waitForTimeout(300);
  await expect(frame(page).getByRole("heading", { name: "Night Lamp" })).toBeVisible();
  await expect(frame(page).getByRole("heading", { name: "Tall Pines" })).toBeVisible({ timeout: 15_000 });
  expect(await versionOf(page, "night-lamp")).toBe("1.0.0");
});

test("Show the newest version opens the link without its version", async ({ page }) => {
  const old = `${A}/mv_0123456789abcdef`;
  await open(page, { start: [old], cases: { [old]: { look: { state: "pulled", why: "on-hold", title: "Night Lamp", page: PAGE, other: true } } } });
  await inside(page, "mi-newest").click();
  await expect(row(page)).toHaveAttribute("data-row", "new");
  expect((await calls(page, "mod_install_look")).at(-1)!.args.link).toBe(A);
});

// ---------------------------------------------------------------- what goes wrong

test("no network for the row, then for the install: Try again, and nothing half done", async ({ page }) => {
  await open(page, { cases: { [A]: { fail: { view: 1, start: 1 } } } });
  await expect(frame(page)).toContainText("kiln.nexus can't be reached.");
  await expect.poll(() => buttons(page)).toEqual(["close", "retry"]);
  await inside(page, "mi-retry").click();
  await inside(page, "mi-go").click();
  await expect(frame(page)).toContainText("kiln.nexus can't be reached.");
  expect(await versionOf(page, "night-lamp")).toBe(null);
  await inside(page, "mi-retry").click();
  await inside(page, "mi-go").click();
  await expect(frame(page)).toHaveCount(0);
  expect(await versionOf(page, "night-lamp")).toBe("1.0.0");
});

test("a download that is not what the site says installs nothing and says so", async ({ page }) => {
  await open(page, { cases: { [A]: { result: "failed" } } });
  await inside(page, "mi-go").click();
  await expect(frame(page)).toContainText("The file doesn't hold what kiln.nexus says. Nothing was installed.");
  await expect.poll(() => buttons(page)).toEqual(["close", "retry"]);
  expect(await versionOf(page, "night-lamp")).toBe(null);
});

test("a file that asks for a newer Kiln, which the site did not say: that Kiln first", async ({ page }) => {
  await open(page, { query: "&kilnRuntime=0.1.9%2B20261101.a41c2d0", cases: { [A]: { result: "needs-kiln", kiln: "game" } } });
  await inside(page, "mi-go").click();
  await expect(frame(page)).toContainText("It needs a newer Kiln.");
  await expect.poll(() => buttons(page)).toEqual(["close", "kiln"]);
  expect(await versionOf(page, "night-lamp")).toBe(null);
  await inside(page, "mi-kiln").click();
  await expect(frame(page)).toHaveCount(0);
  await expect(page).toHaveURL(/#\/runtime/);
});

test("a file that asks for a Kiln that is not out says so, on a server too", async ({ page }) => {
  await open(page, { cases: { [A]: { result: "needs-kiln", kiln: null } } });
  await inside(page, "mi-go").click();
  await expect(frame(page)).toContainText("It needs a newer Kiln. No Kiln that runs it is out yet.");
  await expect.poll(() => buttons(page)).toEqual(["close", "retry"]);
  await pickOnly(page, "mi-into-server-lab");
  await inside(page, "mi-go").click();
  await expect(frame(page)).toContainText("It needs a newer Kiln.");
  await expect.poll(() => buttons(page)).toEqual(["close", "retry"]);
});

test("what changed while the window was open is shown again, and asked again", async ({ page }) => {
  await open(page, { cases: { [A]: { result: "changed", then: { look: { version: "1.1.0" } } } } });
  await inside(page, "mi-go").click();
  await expect(inside(page, "mi-changed")).toHaveText("Something changed in the meantime. Nothing was installed yet.");
  await expect(inside(page, "mi-version")).toContainText("Version 1.1.0");
  await expect.poll(() => buttons(page)).toEqual(["close", "go"]);
  await page.waitForTimeout(500);
  expect((await calls(page, "mod_install_start")).length).toBe(1);
  expect(await versionOf(page, "night-lamp")).toBe(null);
  await inside(page, "mi-go").click();
  await expect(frame(page)).toHaveCount(0);
  expect(await versionOf(page, "night-lamp")).toBe("1.1.0");
});

test("a file with other authors goes in only after a yes to that", async ({ page }) => {
  await open(page, { cases: { [A]: { result: "authors" } } });
  await inside(page, "mi-go").click();
  await expect(frame(page)).toContainText("Ash");
  await expect.poll(() => buttons(page)).toEqual(["close", "anyway", "retry"]);
  expect(await versionOf(page, "night-lamp")).toBe(null);
  await inside(page, "mi-anyway").click();
  await expect(frame(page)).toHaveCount(0);
  expect((await calls(page, "mod_install_start")).map((c) => c.args.confirmed)).toEqual([false, true]);
  expect(await versionOf(page, "night-lamp")).toBe("1.0.0");
});

test("a profile that is deleted meanwhile is not where it goes", async ({ page }) => {
  await open(page);
  await expect(inside(page, "mi-go")).toBeEnabled();
  const id = await page.evaluate(async () => {
    const api = (await import("/src/api/commands.ts")) as unknown as { profileList: () => Promise<{ id: string }[]> };
    return (await api.profileList()).find((p) => p.id !== "ember-run")!.id;
  });
  await pickOnly(page, `mi-into-profile-${id}`);
  await expect(inside(page, "mi-go")).toBeEnabled();
  await page.evaluate(async (p) => {
    const api = (await import("/src/api/commands.ts")) as unknown as { profileDelete: (p: string) => Promise<unknown> };
    await api.profileDelete(p);
    // the player was in another window, and comes back
    document.hasFocus = () => false;
    window.dispatchEvent(new Event("blur"));
    document.hasFocus = () => true;
    window.dispatchEvent(new Event("focus"));
  }, id);
  await expect(inside(page, `mi-into-profile-${id}`)).toHaveCount(0);
  await expect(inside(page, "mi-into-profile-ember-run")).toHaveAttribute("aria-pressed", "true");
  await expect(inside(page, "mi-changed")).toBeVisible();
  await inside(page, "mi-go").click();
  await expect(frame(page)).toHaveCount(0);
  expect((await calls(page, "mod_install_start")).map((c) => c.args.target)).toEqual([{ kind: "profile", id: "ember-run" }]);
});

// ---------------------------------------------------------------- Kiln first, a server

test("Update Kiln, then install: the window comes back once the game has the new Kiln", async ({ page }) => {
  await open(page, { query: "&kilnRuntime=0.1.9%2B20261101.a41c2d0", cases: { [A]: view({ row: "needs-kiln", needsKiln: ">=1.1.0", has: "0.1.9", kiln: "game" }) } });
  await inside(page, "mi-kiln").click();
  await expect(frame(page)).toHaveCount(0);
  await expect(page).toHaveURL(/#\/runtime/);
  await page.evaluate(async () => {
    const api = (await import("/src/api/commands.ts")) as unknown as { runtimeInstall: (g: string, v: string) => Promise<string> };
    await api.runtimeInstall("client-steam", "0.2.0-dev+20261104.0f1ffa6");
  });
  await expect(frame(page).getByRole("heading", { name: "Night Lamp" })).toBeVisible({ timeout: 20_000 });
  await page.waitForTimeout(500); // (a press on Close counts once the window has been there for a moment)
  await inside(page, "mi-close").click();
  await page.waitForTimeout(500);
  await expect(frame(page)).toHaveCount(0);
});

test("a Kiln that comes with a launcher update: the link is handed back before the restart", async ({ page }) => {
  await open(page, { cases: { [A]: view({ row: "needs-kiln", needsKiln: ">=1.1.0", has: "1.0.0", kiln: "launcher" }) } });
  await inside(page, "mi-kiln").click();
  await expect.poll(async () => (await calls(page, "mod_install_restart")).map((c) => c.args.link), { timeout: 20_000 }).toEqual([A]);
});

test("into a server through the server's own add, naming who needs it", async ({ page }) => {
  await open(page, { cases: { [A]: { views: { "server/lab": { players: ["Night Lamp"] } } } } });
  await expect(row(page)).toBeAttached();
  await pickOnly(page, "mi-into-server-lab");
  await expect(inside(page, "mi-players")).toHaveText("Players who join may need these too: Night Lamp");
  await inside(page, "mi-go").click();
  const stop = page.getByRole("button", { name: "Stop, install, start again" });
  await expect.poll(async () => {
    if (await stop.isVisible()) await stop.click();
    return (await calls(page, "mod_install_added")).map((c) => c.args.server);
  }, { timeout: 30_000 }).toEqual(["lab"]);
  expect(await versionOf(page, "night-lamp")).toBe(null);
});

test("what the server's own add asks is asked on its page, wherever the link came in", async ({ page }) => {
  // (a mod for another loader: the server has to stop for it)
  await open(page, { cases: { [A]: { mod: { kind: "shroudforge", id: "night-lamp", version: "1.0.0" } } } });
  // (the window's view says the server is stopped: it was started since)
  await pickOnly(page, "mi-into-server-lab");
  await inside(page, "mi-go").click();
  await expect(frame(page)).toHaveCount(0);
  await expect(page).toHaveURL(/#\/servers\/lab\/mods/);
  await page.getByRole("button", { name: "Stop, install, start again" }).click();
  await expect.poll(async () => (await calls(page, "mod_install_added")).map((c) => c.args.server), { timeout: 30_000 }).toEqual(["lab"]);
  await expect.poll(async () => (await calls(page, "mod_install_close")).length).toBeGreaterThan(0);
});

test("a window closed while it downloads for a server asks nothing and offers it after", async ({ page }) => {
  await open(page, { cases: { [A]: { installMs: 1500 } } });
  const before = page.url();
  await pickOnly(page, "mi-into-server-lab");
  await inside(page, "mi-go").click();
  await expect(inside(page, "mi-close")).toHaveText("Keep going in the background");
  await inside(page, "mi-close").click();
  const said = toast(page, "Night Lamp 1.0.0");
  await expect(said).toBeVisible({ timeout: 15_000 });
  expect(page.url()).toBe(before);
  expect(await calls(page, "mod_install_added")).toEqual([]);
  await said.getByRole("button", { name: "Add to the server" }).click();
  await expect(page).toHaveURL(/#\/servers\/lab\/mods/);
  await expect.poll(async () => (await calls(page, "mod_install_added")).map((c) => c.args.server), { timeout: 20_000 }).toEqual(["lab"]);
});

test("a copy put on the server by hand is asked about once", async ({ page }) => {
  await open(page, { start: [], cases: { [A]: { views: { "server/lab": { row: "elsewhere", from: "file", have: "0.9.0" } } } } });
  await page.evaluate(() => (window as unknown as W).__kilnMock.serverMods.put([
    { id: "night-lamp", version: "0.9.0", folder: "night-lamp", enabled: true, source: null, clients: null, state: null, kind: "kiln" }]));
  await arrive(page, A);
  await pickOnly(page, "mi-into-server-lab");
  await expect(row(page)).toContainText("Replaces your copy from a file.");
  await inside(page, "mi-go").click();
  // (no other question: nothing here answers one)
  await expect.poll(async () => (await calls(page, "mod_install_added")).map((c) => c.args.server), { timeout: 20_000 }).toEqual(["lab"]);
  await expect(page.getByRole("dialog")).toHaveCount(0);
});

// ---------------------------------------------------------------- a server's older copy, and servers on other computers:
// the update's own way (settings kept, listed, taken back), not the add flow

const putOnServer = (page: Page, version: string) => page.evaluate((v) => (window as unknown as W).__kilnMock.serverMods.put([
  { id: "night-lamp", name: "Night Lamp", version: v, folder: "night-lamp", enabled: true, source: { kind: "kiln", id: "night-lamp", version: v, hash: "1".repeat(64) },
    clients: "none", state: null, kind: "kiln" }]), version);

test("an older copy on a running server is updated the update's way: live at the next restart, and in What changed", async ({ page }) => {
  await open(page, { start: [], cases: { [A]: { look: { changes: "Fixed the lamp." }, views: { "server/lab": { row: "older", have: "0.9.0", update: true, running: true } } } } });
  await putOnServer(page, "0.9.0");
  await arrive(page, A);
  await pickOnly(page, "mi-into-server-lab");
  await expect(row(page)).toHaveAttribute("data-row", "older");
  await expect(row(page)).toContainText("The server keeps running. It goes live at its next restart.");
  await expect(inside(page, "mi-go")).toHaveText("Update");
  await inside(page, "mi-go").click();
  await expect(frame(page)).toHaveCount(0);
  await expect(toast(page, "Ready. Live at the next restart.")).toBeVisible();
  // the add flow took no part
  expect(await calls(page, "mod_install_added")).toEqual([]);
  await page.evaluate(() => { location.hash = "#/servers/lab/mods"; });
  await page.getByTestId("what-changed").click();
  await expect(page.getByTestId("history-entry").first()).toContainText("Night Lamp");
});

test("a server on another computer is a place too, and a new mod goes there the update's way", async ({ page }) => {
  await open(page, { query: "&servers=3", cases: { [A]: { views: { "server/frostwood": { update: true } } } } });
  // no server only gets its mods on its own page
  await expect(inside(page, "mi-into-server-ember-isles")).toBeVisible();
  await expect(inside(page, "mi-away")).toHaveCount(0);
  await pickOnly(page, "mi-into-server-frostwood");
  await inside(page, "mi-go").click();
  await expect(frame(page)).toHaveCount(0);
  await expect(toast(page, "Ready. Live at the next restart.")).toBeVisible();
  expect((await calls(page, "mod_install_start")).map((c) => c.args.target)).toEqual([{ kind: "server", id: "frostwood" }]);
  expect(await calls(page, "mod_install_added")).toEqual([]);
});

for (const [what, trouble, says] of [
  ["that does not answer", { kind: "silent", message: "no answer" }, "The server doesn't answer. Check that it runs and that you can reach it, then try again."],
  ["that Kiln has not read yet", { kind: "unread", message: "not read" }, "Kiln hasn't read this server yet. Open its page once, then try again."],
  ["that takes this kind of mod only on its own page", { kind: "ownPage", message: "own page", name: "Night Lamp" },
    "Kiln can't add Night Lamp to a server on another computer from here. That server's Mods page says how."],
  ["with a copy put there by hand", { kind: "byHand", message: "by hand", name: "Night Lamp" },
    "Night Lamp was put on this server by hand. Update it from the server's mod list, which asks first."],
] as const) {
  test(`a server ${what} is said to be that, and the window goes on`, async ({ page }) => {
    const stopped = { message: trouble.message, pageUrl: null, again: ["silent", "unread"].includes(trouble.kind) };
    await open(page, { query: "&servers=3", cases: { [A]: { views: { "server/frostwood": { update: true, stopped, trouble } } } } });
    await pickOnly(page, "mi-into-server-frostwood");
    await expect(row(page)).toContainText(says);
    await expect.poll(() => buttons(page)).toEqual(stopped.again ? ["close", "retry"] : ["close"]);
    // the other places are still there
    await pickOnly(page, "mi-into-profile-ember-run", "mi-into-server-frostwood");
    await expect(inside(page, "mi-go")).toHaveText("Install");
  });
}

test("a server is asked about its own Kiln: what nobody can tell is said of the server, not of the game", async ({ page }) => {
  await open(page, { query: "&servers=3", cases: { [A]: { views: { "server/frostwood": { update: true, unknownFit: true } } } } });
  await pickOnly(page, "mi-into-server-frostwood");
  await expect(row(page)).toContainText("Kiln can't tell whether Night Lamp 1.0.0 fits this server.");
});

test("a server that only its own page changes is named, beside those a mod can go to", async ({ page }) => {
  await open(page, { start: [], query: "&servers=3" });
  await page.evaluate(() => { location.hash = "#/servers"; });
  await page.getByTestId("control-open").click();
  const d = page.getByRole("dialog", { name: "Link a remote Kiln server" });
  await d.getByTestId("control-host").fill("srv1.example.com:15637");
  await d.getByTestId("control-user").fill("owner");
  await d.getByTestId("control-password").fill("s3cret-pass-word");
  await d.getByTestId("control-connect").click();
  await d.getByTestId("control-link").click();
  await expect(page.getByTestId("control-server")).toBeVisible();
  await arrive(page, A);
  await expect(inside(page, "mi-away")).toHaveText("These servers get their mods on their own pages: Island B");
  await expect(inside(page, "mi-into-server-frostwood")).toBeVisible();
  await expect(inside(page, "mi-into-server-island-b")).toHaveCount(0);
});

// ---------------------------------------------------------------- the Deck, with a controller

test.describe("Deck", () => {
  test.use({ viewport: { width: 1280, height: 800 } });

  const emit = (page: Page, event: Record<string, unknown>) =>
    page.evaluate((e) => (window as unknown as W).__kilnMock.emit("kiln://gamepad", { ...e, device: "event9" }), event);
  /** A press and release at once: a press too many. */
  async function tap(page: Page, button: string) {
    await emit(page, { kind: "button", button, pressed: true, repeat: false });
    await emit(page, { kind: "button", button, pressed: false, repeat: false });
    await page.waitForTimeout(60);
  }
  /** A press by someone who has seen what is there (src/deck/settle.ts takes none right after a change). */
  async function pad(page: Page, button: string) {
    if (button === "a") await page.waitForTimeout(500);
    await tap(page, button);
  }
  async function holdA(page: Page, ms: number) {
    await emit(page, { kind: "button", button: "a", pressed: true, repeat: false });
    await page.waitForTimeout(ms);
    await emit(page, { kind: "button", button: "a", pressed: false, repeat: false });
    await page.waitForTimeout(60);
  }
  const at = (page: Page, selector: string) => page.evaluate((s) => !!document.activeElement?.matches(s), selector);
  /** Until the page is done with what it was told: its next frame is drawn and nothing waits to run. */
  const idle = (page: Page) => page.evaluate(() => new Promise<void>((ok) => {
    requestAnimationFrame(() => requestIdleCallback(() => ok(), { timeout: 2_000 }));
  }));
  /** Down as far as it goes, then right, as a player walks to the buttons under the choices. */
  async function seek(page: Page, selector: string) {
    for (let i = 0; i < 12 && !(await at(page, selector)); i++) {
      const was = await page.evaluateHandle(() => document.activeElement);
      await pad(page, "down");
      await idle(page);
      if (await page.evaluate((e) => e === document.activeElement, was)) { await pad(page, "right"); await idle(page); }
    }
    const is = await page.evaluate(() => document.activeElement?.outerHTML.slice(0, 120));
    expect(await at(page, selector), `the controller reaches ${selector}, and is on ${is}`).toBe(true);
  }

  test("a full page: Close while it looks, a press too many installs nothing, A on Install does", async ({ page }) => {
    await open(page, { deck: true, cases: { [A]: { lookMs: 4000 } } });
    await expect(frame(page)).toContainText("Looking up this mod…");
    await expect(page.locator(".deck-dialog.k-mi-deck.full")).toHaveCount(1);
    await expect.poll(() => at(page, "[data-testid='mi-close']")).toBe(true);
    // (in the page, in the frame that brings the row: one that comes later is a press on the place the focus is on)
    await page.evaluate(() => new Promise<void>((done) => {
      const press = (pressed: boolean) => (window as unknown as W).__kilnMock.emit("kiln://gamepad", { kind: "button", button: "a", pressed, repeat: false, device: "event9" });
      const look = () => {
        if (!document.querySelector("[data-testid='install-window'] [data-testid='mi-row']")) return void requestAnimationFrame(look);
        press(true);
        press(false);
        done();
      };
      look();
    }));
    await page.waitForTimeout(600);
    expect(await calls(page, "mod_install_start")).toEqual([]);
    await expect(inside(page, "mi-into-profile-ember-run")).toHaveAttribute("aria-pressed", "true");
    await seek(page, "[data-testid='mi-go']");
    await pad(page, "a");
    await expect(frame(page)).toHaveCount(0);
    expect(await versionOf(page, "night-lamp")).toBe("1.0.0");
  });

  test("a link at the start that is quicker than the Deck's own screen", async ({ page }) => {
    // drawn into the page and moved to the Deck's screen later, the window would lose its focus: a press would close it
    await page.addInitScript(() => {
      const w = window as unknown as { __strayWindow: boolean };
      w.__strayWindow = false;
      new MutationObserver(() => {
        const el = document.querySelector("[data-testid='install-window']");
        if (el && !el.closest(".deck-overlays")) w.__strayWindow = true;
      }).observe(document, { childList: true, subtree: true });
    });
    // the screen's code comes late
    await page.route(/\/deck\/DeckApp\.tsx/, async (r) => { await new Promise((done) => setTimeout(done, 1200)); await r.continue(); });
    await open(page, { deck: true, cases: { [A]: { lookMs: 5000 } } });
    await expect.poll(() => at(page, "[data-testid='mi-close']")).toBe(true);
    await expect(page.locator(".deck-overlays").getByTestId("install-window")).toHaveCount(1);
    expect(await page.evaluate(() => (window as unknown as { __strayWindow: boolean }).__strayWindow)).toBe(false);
    // the look is done: the focus goes on, and a press for Close is none for what is there now
    await expect(row(page)).toBeAttached({ timeout: 10_000 });
    await expect.poll(() => at(page, "button[aria-pressed='true']")).toBe(true);
    await seek(page, "[data-testid='mi-go']");
    await pad(page, "a");
    await expect(frame(page)).toHaveCount(0);
    expect(await versionOf(page, "night-lamp")).toBe("1.0.0");
  });

  test("no server is offered: the Deck's screens have none", async ({ page }) => {
    await open(page, { deck: true });
    await expect(row(page)).toBeAttached();
    await expect(inside(page, "mi-into-profile-ember-run")).toBeVisible();
    await expect(inside(page, "mi-into-server-lab")).toHaveCount(0);
  });

  test("replacing a copy from elsewhere takes a held A, and B closes", async ({ page }) => {
    await open(page, { deck: true, cases: { [A]: view({ row: "elsewhere", from: "github" }) } });
    await expect(row(page)).toBeAttached();
    // the hint for B says what the button says
    await expect(inside(page, "mi-close")).toHaveText("Cancel");
    await expect(page.locator(".deck-hint[data-hint='b'] > span:last-child")).toHaveText("Cancel");
    await seek(page, "[data-deck-id='mi-go']");
    await pad(page, "a");
    expect(await calls(page, "mod_install_start")).toEqual([]);
    await holdA(page, 1600);
    await expect(frame(page)).toHaveCount(0);
    expect((await calls(page, "mod_install_start")).map((c) => c.args.confirmed)).toEqual([true]);

    await arrive(page, B);
    await expect(row(page)).toBeAttached();
    await page.waitForTimeout(500);
    await pad(page, "b");
    await expect(frame(page)).toHaveCount(0);
    expect((await calls(page, "mod_install_start")).length).toBe(1);
  });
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
const FULL = {
  look: { facts: [{ id: "network", label: "Network", names: [] }, { id: "files-outside", label: "Files outside", names: [] }], changes: "Fixed the lamp.\nIt stays on in rain." },
  view: { row: "older", have: "0.9.0", parts: [{ name: "Lamp Core", version: "1.0.0", side: "both" }, { name: "Lamp Glow", version: "1.0.0", side: "client" }],
    also: [{ name: "Moon Core", version: "2.0.0", neededBy: "Night Lamp" }] },
};
const C = link("red-roofs"), D = link("old-mill");
const SHOWN = { [A]: FULL, [B]: view({ row: "elsewhere", from: "github" }), [C]: view({ row: "needs-kiln", needsKiln: ">=1.1.0", has: "1.0.0", kiln: "game" }),
  [D]: { look: { state: "unchecked", reason: "offline", page: PAGE } } };

/** What of the window sticks out sideways: of the window, or of the button it is on. */
const sticksOut = (page: Page) => frame(page).evaluate((d) => [
  ...[...d.querySelectorAll("*")].filter((e) => e.clientWidth > 0 && (e.getBoundingClientRect().right > d.getBoundingClientRect().right + 1 || e.getBoundingClientRect().left < d.getBoundingClientRect().left - 1)),
  ...[...d.querySelectorAll("button")].filter((b) => !b.classList.contains("k-mi-target") && b.scrollWidth > b.clientWidth + 1),
].map((e) => `${e.tagName}.${e.className}: ${e.textContent?.slice(0, 40)}`));

for (const deck of [false, true]) {
  test(`what lies below the window's edge is not a surprise: an arrow until the end is seen${deck ? " (Deck)" : ""}`, async ({ page }) => {
    await page.setViewportSize({ width: 1280, height: 720 });
    await open(page, { deck, cases: { [A]: FULL } });
    const more = inside(page, "mi-more"), also = inside(page, "mi-also");
    await expect(also).toBeAttached();
    await expect(also).not.toBeInViewport();
    await expect(more).toHaveClass(/ on$/);
    await expect(more.locator("svg")).toBeInViewport({ ratio: 1 });
    await frame(page).locator(".k-modal-body, .deck-dialog-body").evaluate((e) => { e.scrollTop = e.scrollHeight; });
    await expect(also).toBeInViewport({ ratio: 1 });
    await expect(more).not.toHaveClass(/ on$/);
  });
}

test("a window that shows all of it has no arrow", async ({ page }) => {
  await open(page);
  await expect(row(page)).toBeAttached();
  await expect(inside(page, "mi-more")).toBeAttached();
  await expect(inside(page, "mi-more")).not.toHaveClass(/ on$/);
});

for (const look of ["new", "classic"] as const) {
  test(`every language fits the smallest window (${look} look)`, async ({ page }) => {
    test.slow(); // eleven languages in one test: 25 s on a quiet machine
    await page.setViewportSize({ width: 1024, height: 640 }); // (tauri.conf.json minWidth, minHeight)
    const languages = ["en", "de", "es", "fr", "it", "ja", "ko", "pl", "pt-BR", "ru", "zh-CN"];
    // links of their own for each: the same one again within 5 seconds opens nothing
    const of = (l: string, lang: string) => `${l}-${lang.toLowerCase()}`;
    const rows: [string, string | null][] = [[A, "older"], [C, "needs-kiln"], [D, null], [B, "elsewhere"]];
    await open(page, { look, start: [], cases: Object.fromEntries(languages.flatMap((lang) => rows.map(([l]) => [of(l, lang), (SHOWN as Record<string, Case>)[l]]))) });
    const bad: string[] = [];
    for (const lang of languages) {
      await language(page, lang);
      for (const [l, is] of rows) {
        await arrive(page, of(l, lang));
        if (is) await expect(row(page)).toHaveAttribute("data-row", is);
        else await expect(inside(page, "mi-retry")).toBeVisible();
        for (const out of await sticksOut(page)) bad.push(`${lang} ${l}: ${out}`);
        // the buttons are in the window whatever is above them
        await expect(inside(page, "mi-close")).toBeInViewport({ ratio: 1 });
      }
    }
    expect(bad).toEqual([]);
  });
}

async function pictures(page: Page, name: string, lang: string) {
  await expect(row(page)).toBeAttached({ timeout: 10_000 });
  await language(page, lang);
  await shot(page, `${name}-update-${lang}`);
  for (const [l, what] of [[B, "replace"], [C, "kiln"], [D, "unchecked"]]) {
    await arrive(page, l);
    if (l !== D) await expect(row(page)).toBeAttached();
    else await expect(inside(page, "mi-retry")).toBeVisible();
    await shot(page, `${name}-${what}-${lang}`);
  }
}

for (const lang of ["en", "de", "ru"]) {
  for (const look of ["new", "classic"] as const) {
    test(`pictures: ${look} look, ${lang}`, async ({ page }) => {
      test.skip(process.env.SHOTS === "0", "pictures are off");
      await open(page, { look, cases: SHOWN });
      await pictures(page, look, lang);
    });
  }
  test(`pictures: Deck, ${lang}`, async ({ page }) => {
    test.skip(process.env.SHOTS === "0", "pictures are off");
    await page.setViewportSize({ width: 1280, height: 800 });
    await open(page, { deck: true, cases: SHOWN });
    await pictures(page, "deck", lang);
  });
}
