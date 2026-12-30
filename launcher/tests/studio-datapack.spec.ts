// Browser-side author choices. The native round trip in kiln-manage consumes the resulting .kiln with mod_package.
import { expect, test, type Page } from "@playwright/test";

type Request = { cmd: string; args: Record<string, unknown> };
const requests = (page: Page) => page.evaluate(() =>
  (window as unknown as { __kilnStudioMock: { requests: () => Request[] } }).__kilnStudioMock.requests());
const exportsOf = async (page: Page) => (await requests(page)).filter((r) => r.cmd === "datapack_export");
const destination = (page: Page, folder: string | null) => page.evaluate((value) =>
  (window as unknown as { __kilnDataFolderMock: { pick: (s: string | null) => void } }).__kilnDataFolderMock.pick(value), folder);

async function create(page: Page, offline = false) {
  await page.goto(offline ? "/?mock=1&crucible=off&studio=empty,nocatalog#/" : "/?mock=1&studio=empty#/studio");
  await page.locator(".k-splash").waitFor({ state: "detached" });
  if (offline) {
    await page.keyboard.press("Control+k");
    const palette = page.getByTestId("command-palette");
    await palette.locator(".k-cmd-input").fill("datapack");
    await palette.locator('[data-command-id="page:datapacks"]').click();
  }
  await page.getByTestId("datapack-new").click();
  await page.getByTestId("datapack-name").fill("Camp Gear");
  await expect(page.getByTestId("datapack-id")).toHaveValue("camp-gear");
  await page.getByTestId("datapack-author").fill("Sky");
  await page.getByTestId("datapack-id").fill("../invalid");
  await expect(page.getByTestId("datapack-save")).toBeDisabled();
  await page.getByTestId("datapack-id").fill("my-gear");
  await page.getByTestId("datapack-version").fill("oops");
  await page.getByTestId("datapack-save").click();
  await expect(page.getByRole("alert").filter({ hasText: "semantic version" })).toBeVisible();
  await page.getByTestId("datapack-version").fill("2.1.0");
  await page.getByTestId("datapack-license").fill("MIT");
  await page.getByTestId("datapack-description").fill("Supplies");
  await page.getByTestId("datapack-save").click();
  await expect(page.getByTestId("datapack-export")).toBeDisabled();
  await page.getByTestId("data-items-add-all").click();
  await page.getByTestId("data-items-0-f0-n").fill("3");
  await page.getByTestId("data-items-0-f0-n").press("Enter");
  await page.getByTestId("data-sub-recipes").click();
  await expect(page.getByTestId("datapack-blocked")).toContainText("Save or discard");
  await page.getByTestId("data-sub-raw").click();
  await expect(page.getByTestId("datapack-other-tab")).toBeVisible();
  await page.getByTestId("data-sub-items").click();
  await page.getByTestId("data-items-save").click();
  await expect(page.getByTestId("datapack-export")).toBeEnabled();
}

test("standalone draft reopens and exports, without a profile, modpack or sign-in", async ({ page }) => {
  await create(page);
  await page.getByTestId("datapack-back").click();
  await page.getByTestId("datapack-drafts").getByRole("link", { name: /Camp Gear/ }).click();
  await expect(page.getByTestId("datapack-author")).toHaveValue("Sky");
  await expect(page.getByTestId("data-items-0-f0-n")).toHaveValue("3");
  await page.getByTestId("datapack-description").fill("More supplies");
  await expect(page.getByTestId("datapack-export")).toBeDisabled();
  await page.getByTestId("datapack-save").click();
  await destination(page, null);
  await page.getByTestId("datapack-export").click();
  await expect(page.getByTestId("datapack-export")).toBeEnabled();
  expect(await exportsOf(page)).toHaveLength(0);
  await destination(page, "/my folder");
  await page.getByTestId("datapack-export").click();
  await expect(page.getByTestId("datapack-file")).toHaveText("/my folder/my-gear-2.1.0.kiln");
  const calls = await requests(page);
  expect(calls.filter((r) => ["studio_create", "studio_save", "studio_layer_write", "studio_build", "studio_publish"].includes(r.cmd))).toEqual([]);
  const last = calls.filter((r) => r.cmd === "datapack_save").at(-1)!.args.draft as { details: object; files: Record<string, string> };
  expect(last.details).toEqual({ id: "my-gear", name: "Camp Gear", version: "2.1.0", author: "Sky", license: "MIT", description: "More supplies" });
  expect(JSON.parse(last.files["content/items.json"]).items["*"].maxStackSize.mul).toBe(3);
  await destination(page, "/my folder");
  await page.getByTestId("datapack-export").click();
  await expect(page.getByRole("dialog")).toContainText("my-gear-2.1.0.kiln");
  await page.keyboard.press("Escape");
  await expect(page.getByRole("dialog")).toHaveCount(0);
  expect((await exportsOf(page)).map((r) => r.args.replace)).toEqual([null, null]);
  await destination(page, "/my folder");
  await page.getByTestId("datapack-export").click();
  await page.getByTestId("datapack-replace").click();
  await expect(page.getByTestId("datapack-file")).toHaveText("/my folder/my-gear-2.1.0.kiln");
  expect((await exportsOf(page)).at(-1)!.args.replace).toBeTruthy();
});

test("local mode without Crucible or a catalog keeps failed edits and reports export errors", async ({ page }) => {
  await page.setViewportSize({ width: 800, height: 780 });
  await create(page, true);
  await expect(page.getByTestId("data-nocatalog")).toContainText("type names and fields");
  expect(await page.locator(".kdp-editor").evaluate((root) => root.scrollWidth - root.clientWidth)).toBeLessThanOrEqual(1);
  await page.getByTestId("data-sub-raw").click();
  const raw = page.getByTestId("data-raw-text");
  const good = await raw.inputValue();
  await raw.fill("{");
  await page.getByTestId("data-sub-items").click();
  await expect(page.getByTestId("datapack-other-tab")).toBeVisible();
  await page.getByTestId("data-sub-raw").click();
  await expect(raw).toHaveValue("{");
  await raw.press("Control+s");
  await expect(page.getByTestId("data-lint")).toContainText("1 error");
  await expect(raw).toBeFocused();
  await expect(page.getByTestId("datapack-export")).toBeDisabled();
  await page.getByTestId("datapack-back").click();
  await page.getByTestId("datapack-drafts").getByRole("link").click();
  await expect(raw).toHaveValue("{");
  await raw.fill(good);
  await page.getByTestId("data-raw-save").click();
  await expect(page.getByTestId("datapack-export")).toBeEnabled();
  await page.evaluate(() => (window as unknown as { __kilnMock: { planCommand: (cmd: string, plan: unknown) => void } }).__kilnMock
    .planCommand("datapack_export", { error: { code: "io", message: "Disk full" } }));
  await page.getByTestId("datapack-export").click();
  await expect(page.getByRole("alert").filter({ hasText: "Disk full" })).toBeVisible();
  await expect(page.getByTestId("datapack-file")).toHaveCount(0);
  await page.getByTestId("datapack-export").click();
  await expect(page.getByTestId("datapack-file")).toBeVisible();
});

test("standalone files use the runtime JSON extension even when the author enters .jsonc", async ({ page }) => {
  await create(page);
  await page.getByTestId("data-sub-raw").click();
  await page.getByTestId("data-raw-new-name").fill("extra.jsonc");
  await page.getByTestId("data-raw-new").click();
  await expect(page.getByTestId("data-raw-file-content/extra.json")).toBeVisible();
  await page.getByTestId("data-raw-rename").click();
  await page.getByTestId("data-raw-rename-name").fill("renamed.JSONC");
  await page.getByTestId("data-raw-rename-ok").click();
  await expect(page.getByTestId("data-raw-file-content/renamed.json")).toBeVisible();
  await expect(page.getByTestId("data-raw-file-content/extra.json")).toHaveCount(0);
});

test("a draft and one that cannot be read are deleted after a confirmation, with their unsaved edits", async ({ page }) => {
  await create(page);
  await page.getByTestId("datapack-description").fill("Never saved");
  await page.getByTestId("datapack-delete").click();
  const dialog = page.getByRole("dialog");
  await expect(dialog).toContainText("backups");
  await dialog.getByRole("button", { name: "Cancel" }).click();
  await expect(page.getByTestId("datapack-description")).toHaveValue("Never saved");
  await page.getByTestId("datapack-delete").click();
  await dialog.getByRole("button", { name: "Delete" }).click();
  await expect(page.getByTestId("datapack-new")).toBeVisible();
  await expect(page.getByTestId("datapack-drafts")).toHaveCount(0);
  expect((await requests(page)).filter((r) => r.cmd === "datapack_delete")).toHaveLength(1);

  await page.goto("/?mock=1&studio=empty,baddraft#/studio");
  await expect(page.getByTestId("datapack-drafts")).toContainText("Could not open the draft");
  await page.getByTestId("datapack-delete-broken").click();
  await dialog.getByRole("button", { name: "Delete" }).click();
  await expect(page.getByTestId("datapack-drafts")).toHaveCount(0);
});

test("checking the draft again leaves the editor open for typing", async ({ page }) => {
  await create(page);
  type Mock = { planCommand: (cmd: string, plan: unknown) => void; openGate: (name: string) => void };
  await page.evaluate(() => (window as unknown as { __kilnMock: Mock }).__kilnMock.planCommand("datapack_open", { gate: "recheck" }));
  const opens = async () => (await requests(page)).filter((r) => r.cmd === "datapack_open").length;
  await page.getByRole("button", { name: "Check again" }).click();
  const field = page.getByTestId("datapack-description");
  expect(await field.isEnabled()).toBe(true);
  await field.fill("Sup");
  await page.evaluate(() => (window as unknown as { __kilnMock: Mock }).__kilnMock.openGate("recheck"));
  await expect.poll(opens).toBeGreaterThan(0);
  await expect(field).toBeFocused();
  await field.pressSequentially("plies for camp");
  await expect(field).toHaveValue("Supplies for camp");
  await page.getByTestId("datapack-save").click();
  await expect(page.getByTestId("datapack-export")).toBeEnabled();
});
