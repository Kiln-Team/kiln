// No sockets except the local launcher. The native wire, file checks and owner keys are tested with FakeTransport.
import { expect, test, type Page } from "@playwright/test";
import { open, press, ready } from "./browse";

const tab = (page: Page, name = "Blueprints") => page.getByRole("tab", { name, exact: true });
const account = { id: "123", name: "Cedar", eligible: true, banned: false };
const preview = { name: "River house", description: "By the bridge", tags: ["house"], size: [8, 5, 7], cells: 280, bytes: 800, propCount: 3, sha256: "e".repeat(64), thumbnail: null };
const row = { ...preview, visibility: "public", author: account, downloads: 12, upvotes: 5, updated: "2026-12-04T12:00:00Z" };
const rows = Array.from("23456789ABCDEFGHJKMNPQRSTVWXYZ", (letter, i) => ({ ...row, name: "Tower " + i, code: "KS-7H2K-9M3" + letter }));
const commands = (page: Page, cmd: string) => page.evaluate((name) =>
  (window as unknown as { __kilnInstallMock: { calls(): { command: string; args: Record<string, unknown> }[] } }).__kilnInstallMock.calls()
    .filter((c) => c.command === name).map((c) => c.args), cmd);

async function setup(page: Page, seed: object, plans: object = {}) {
  await page.addInitScript(([s, p]) => Object.assign(window, { __kilnBlueprintSeed: s, __kilnMockPlans: p }), [seed, plans]);
  const left = await open(page);
  await ready(page);
  return left;
}

test("Browse restores each tab, pages through public thumbnails, opens details with the keyboard and saves", async ({ page }) => {
  const left = await setup(page, { rows });
  const box = page.getByTestId("browse-search");
  await box.fill("winter");
  await expect(page.locator('[data-mod="deep-winter"]')).toBeVisible();
  await tab(page, "Modpacks").click();
  await box.fill("wild");
  await expect(page.getByTestId("browse-pack")).toHaveCount(1);
  expect(await commands(page, "blueprint_list")).toEqual([]);
  await tab(page).click();
  const cards = page.getByTestId("bp-card");
  await expect(cards).toHaveCount(24);
  await expect(cards.first().locator("img")).toBeVisible();
  await expect(cards.first()).toContainText("Cedar");
  await page.getByTestId("browse-list").evaluate((el) => { el.scrollTop = el.scrollHeight; });
  await expect(cards).toHaveCount(rows.length);
  await box.fill("Tower 29");
  await expect(cards).toHaveCount(1);
  await expect(page.getByTestId("browse-sort")).toContainText("Best match");
  await cards.first().getByRole("button").press("Enter");
  await expect(page.getByTestId("bp-details")).toContainText("8 × 5 × 7");
  await page.getByTestId("bp-save").click();
  await expect(page.getByTestId("bp-details")).toContainText(".kschem");
  expect(await commands(page, "blueprint_save")).toEqual([{ code: rows[29].code, path: "/mock/Tower 29.kschem", sha256: preview.sha256 }]);
  await page.keyboard.press("Escape");
  await tab(page, "Mods").click();
  await expect(box).toHaveValue("winter");
  await tab(page, "Modpacks").click();
  await expect(box).toHaveValue("wild");
  await tab(page).click();
  await expect(box).toHaveValue("Tower 29");
  expect(left).toEqual([]);
});

test("an invalid replacement PNG keeps the embedded preview and draft", async ({ page }) => {
  await setup(page, { account }, {
    blueprint_thumbnail: [{ error: { code: "invalid_argument", message: "invalid", detail: { blueprint: "picture" } } }],
  });
  await tab(page).click();
  await page.getByTestId("bp-share").click();
  await page.getByTestId("bp-file").click();
  const creator = page.getByTestId("bp-creator");
  const picture = creator.locator("img");
  await expect(picture).toBeVisible();
  const original = await picture.getAttribute("src");
  await creator.getByLabel("Name", { exact: true }).fill("Keep this name");
  await page.getByTestId("bp-png").click();
  await expect(creator.getByRole("alert")).toContainText("PNG");
  await expect(picture).toHaveAttribute("src", original!);
  await expect(creator.getByLabel("Name", { exact: true })).toHaveValue("Keep this name");
  expect(await commands(page, "blueprint_share")).toEqual([]);
});

test("public creator previews metadata, requires a PNG and can find the listing", async ({ page }) => {
  await page.setViewportSize({ width: 860, height: 700 });
  const left = await setup(page, { rows: [], account, preview });
  await tab(page).click();
  await page.getByTestId("bp-share").click();
  await page.getByTestId("bp-file").click();
  const dialog = page.getByRole("dialog");
  await expect(dialog.getByLabel("Name", { exact: true })).toHaveValue("River house");
  await expect(dialog).toContainText("8 × 5 × 7");
  await expect(page.getByTestId("bp-submit")).toBeDisabled();
  await page.getByTestId("bp-png").click();
  await expect(dialog.locator("img")).toBeVisible();
  await dialog.getByLabel("Name", { exact: true }).fill("Cedar Lodge");
  await dialog.getByRole("checkbox", { name: "Bridge" }).click();
  await dialog.getByRole("radio", { name: "Public" }).check();
  await page.getByTestId("bp-submit").click();
  await expect(page.getByTestId("bp-result-code")).toHaveText(/^KS-/);
  await expect(page.getByTestId("bp-details")).toContainText("8 × 5 × 7");
  expect(await commands(page, "blueprint_share")).toMatchObject([{ request: {
    accountId: "123", visibility: "public", name: "Cedar Lodge", description: "By the bridge", tags: ["house", "bridge"], sha256: preview.sha256,
  } }]);
  await dialog.getByRole("button", { name: "Close" }).click();
  await page.getByTestId("browse-search").fill("Lodge");
  await expect(page.getByTestId("bp-card")).toContainText("Cedar Lodge");
  expect(left).toEqual([]);
});

test("anonymous share stays out of discovery and opens only by KS code, then its owner can delete it", async ({ page }) => {
  const left = await setup(page, { rows: [], account: null });
  await tab(page).click();
  await page.getByTestId("bp-share").click();
  const dialog = page.getByRole("dialog");
  await expect(dialog.getByRole("radio", { name: "Public" })).toBeDisabled();
  await expect(dialog.getByRole("button", { name: "Sign in with Discord" })).toBeVisible();
  await page.getByTestId("bp-file").click();
  await page.locator("#bp-name").fill("Hut by the creek");
  await dialog.getByRole("button", { name: "Sign in with Discord" }).click();
  await expect(page.getByTestId("kc-signin-dialog")).toBeVisible();
  await dialog.getByRole("button", { name: "Cancel" }).click();
  await expect(page.locator("#bp-name")).toHaveValue("Hut by the creek");
  await page.getByTestId("bp-submit").click();
  const code = await page.getByTestId("bp-result-code").innerText();
  await dialog.getByRole("button", { name: "Close" }).click();
  await page.getByTestId("browse-search").fill("Hut");
  await expect.poll(async () => (await commands(page, "blueprint_list")).at(-1)?.words).toBe("Hut");
  await expect(page.getByTestId("browse-nothing")).toBeVisible();
  await page.getByTestId("bp-code").click();
  await dialog.locator("input").fill("7H2K-9M3P");
  await expect(dialog.getByRole("button", { name: "Open" })).toBeDisabled();
  await dialog.locator("input").fill(code.toLowerCase().replaceAll("-", " "));
  await dialog.locator("input").press("Enter");
  await expect(page.getByTestId("bp-result-code")).toHaveText(code);
  await dialog.getByRole("button", { name: "Delete" }).click();
  expect(await commands(page, "blueprint_unshare")).toEqual([]);
  await dialog.getByRole("button", { name: "Delete" }).click();
  await expect(dialog).toHaveCount(0);
  expect(await commands(page, "blueprint_unshare")).toEqual([{ code }]);
  expect(await commands(page, "blueprint_detail")).toEqual([{ code }]);
  expect(left).toEqual([]);
});

test("the account that shared a blueprint can delete it, and nobody else sees Delete", async ({ page }) => {
  const other = { ...rows[1], author: { id: "456", name: "Birch" } };
  await setup(page, { rows: [rows[0], other], account });
  await tab(page).click();
  const dialog = page.getByRole("dialog");
  await page.locator(`[data-open="${other.code}"]`).click();
  await expect(page.getByTestId("bp-details")).toContainText("Birch");
  await expect.poll(async () => (await commands(page, "blueprint_account")).length).toBe(1);
  await expect(dialog.getByRole("button", { name: "Delete" })).toHaveCount(0);
  await dialog.getByRole("button", { name: "Close" }).click();
  await page.locator(`[data-open="${rows[0].code}"]`).click();
  await dialog.getByRole("button", { name: "Delete" }).click();
  expect(await commands(page, "blueprint_unshare")).toEqual([]);
  await dialog.getByRole("button", { name: "Delete" }).click();
  await expect(dialog).toHaveCount(0);
  expect(await commands(page, "blueprint_unshare")).toEqual([{ code: rows[0].code }]);
  await expect(page.getByTestId("bp-card")).toHaveCount(1);
});

test("a refused public share retains the draft, with no automatic unlisted retry", async ({ page }) => {
  await setup(page, { account }, { blueprint_share: [{ error: { code: "refused", message: "blocked", detail: { service: { error: "blocked" } } } }] });
  await tab(page).click();
  await page.getByTestId("bp-share").click();
  await page.getByTestId("bp-file").click();
  await page.getByRole("radio", { name: "Public" }).check();
  await page.getByTestId("bp-submit").click();
  await expect(page.getByTestId("bp-creator").getByRole("alert")).toContainText("blocked");
  await expect(page.locator("#bp-name")).toHaveValue("Hut");
  // Injected rejections run before the feature handler. Count at the IPC boundary.
  const calls = await page.evaluate(() => (window as unknown as { __kilnMock: { calls(): string[] } }).__kilnMock.calls());
  expect(calls.filter((cmd) => cmd === "blueprint_share")).toHaveLength(1);
});

test("a ban blocks both visibility choices and disabled Crucible hides the tab", async ({ page }) => {
  await setup(page, { account: { ...account, banned: true } });
  await tab(page).click();
  await page.getByTestId("bp-share").click();
  await page.getByTestId("bp-file").click();
  await expect(page.locator("#bp-name")).toBeVisible();
  await expect(page.getByTestId("bp-submit")).toBeDisabled();
  await expect(page.getByTestId("bp-creator")).toContainText("cannot share");
  await open(page, { query: "&crucible=off" });
  await ready(page);
  await expect(tab(page)).toHaveCount(0);
});

test("the Deck tab uses the same gallery and the controller closes only the open dialog", async ({ page }) => {
  await page.setViewportSize({ width: 1280, height: 800 });
  await page.addInitScript(() => Object.assign(window, { __kilnBlueprintSeed: { account: null } }));
  const left = await open(page, { path: "/deck/browse", deck: true });
  await page.locator('[data-deck-id="bw-blueprints"]').click();
  await page.getByTestId("bp-card").first().click();
  await expect(page.getByTestId("bp-details")).toContainText("Builder");
  await press(page, "b");
  await expect(page.getByTestId("bp-details")).toHaveCount(0);
  await page.locator('[data-deck-id="bp-share"]').click();
  await expect(page.getByTestId("bp-file")).toBeFocused();
  await page.getByTestId("bp-file").click();
  await page.getByRole("button", { name: "Sign in with Discord" }).click();
  await expect(page.getByTestId("deck-qr")).toBeVisible();
  await press(page, "b");
  await expect(page.locator("#bp-name")).toHaveValue("Hut");
  await press(page, "b");
  await expect(page.getByTestId("bp-creator")).toHaveCount(0);
  await page.locator('[data-deck-id="bw-packs"]').click();
  await expect(page.getByTestId("browse-pack").first()).toBeVisible();
  expect(left).toEqual([]);
});

test("rate limits leave the controls usable, and an unavailable code never offers a file", async ({ page }) => {
  const left = await setup(page, { rows: [rows[0]] }, {
    blueprint_list: [{ error: { code: "busy", message: "limited", detail: { service: { error: "rate-limited", retryAfter: 17 } } } }],
  });
  await tab(page).click();
  const trouble = page.getByTestId("browse-nothing");
  await expect(trouble).toContainText("Try again in 17 s.");
  await trouble.getByRole("button", { name: "Try again" }).click();
  await expect(page.getByTestId("bp-card")).toHaveCount(1);
  await page.getByTestId("bp-tag").click();
  await page.getByRole("menu").getByText("House", { exact: true }).click();
  await page.getByTestId("browse-sort").click();
  await page.getByRole("menu").getByText("Newest", { exact: true }).click();
  await expect.poll(async () => (await commands(page, "blueprint_list")).at(-1)).toMatchObject({ tag: "house", sort: "new", page: 1 });
  await page.getByTestId("bp-code").click();
  await page.locator("#bp-input").fill("https://frostdev.io/kiln/crucible/blueprints/KS-7H2K-9M3P");
  await page.locator("#bp-input").press("Enter");
  await expect(page.getByTestId("bp-details").getByRole("alert")).toContainText("unavailable");
  await expect(page.getByTestId("bp-save")).toHaveCount(0);
  expect(await commands(page, "blueprint_save")).toEqual([]);
  expect(left).toEqual([]);
});

test("canceling either file dialog sends no file command, and malformed files leave sharing disabled", async ({ page }) => {
  await setup(page, { rows: [rows[0]], files: { save: null, kschem: null } }, {
    blueprint_inspect: [{ error: { code: "invalid_argument", message: "invalid", detail: { blueprint: "file" } } }],
  });
  await tab(page).click();
  await page.getByTestId("bp-card").first().getByRole("button").click();
  await page.getByTestId("bp-save").click();
  await page.getByRole("dialog").getByRole("button", { name: "Close" }).click();
  expect(await commands(page, "blueprint_save")).toEqual([]);
  await page.getByTestId("bp-share").click();
  const file = page.getByTestId("bp-file");
  await file.click();
  await expect(file).toBeEnabled(); // the canceled dialog has answered: only then may the next one's answer be set
  await expect(page.getByTestId("bp-submit")).toBeDisabled();
  expect(await commands(page, "blueprint_inspect")).toEqual([]);
  await page.evaluate(() => Object.assign(window, { __kilnBlueprintSeed: { files: { kschem: "/mock/bad.kschem" } } }));
  await file.click();
  await expect(page.getByTestId("bp-creator").getByRole("alert")).toContainText("8 MiB");
  await expect(page.getByTestId("bp-submit")).toBeDisabled();
  expect(await commands(page, "blueprint_share")).toEqual([]);
});
