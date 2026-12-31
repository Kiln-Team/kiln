// "Delete the shared pack" (since 1.1.2; src/crucible/DeleteShare.tsx) wherever a share is shown: a profile's (desktop
// and Deck), a server's pack, and one published from Pack Studio. The question, the answer for each refusal, and what
// is left afterwards; with the mouse, the keyboard and a controller. Browser mock (mockCrucible.ts crucible_unshare).
//   bun x playwright test tests/crucible-delete.spec.ts   (SHOTS_DIR=... keeps screenshots)
import { expect, test, type Page } from "@playwright/test";
import { mkdirSync } from "node:fs";
import { cutOff, LANGUAGES, speak } from "./deck-languages";

type Req = { cmd: string; args: Record<string, unknown> };
type Mock = Record<string, (...x: unknown[]) => unknown>;
const mock = <T,>(page: Page, fn: string, ...args: unknown[]) =>
  page.evaluate(([f, a]) => (window as unknown as { __kilnCrucibleMock: Mock }).__kilnCrucibleMock[f as string](...(a as unknown[])), [fn, args] as const) as Promise<T>;
const asked = async (page: Page) => (await mock<Req[]>(page, "requests")).filter((r) => r.cmd === "crucible_unshare").map((r) => r.args);
const shared = async (page: Page) => (await mock<{ shared: [string, { pack: { code: string } }][] }>(page, "state")).shared.map(([id]) => id);
/** The id of the pack the mock's profile is shared as. */
const PACK = "pk_ember-run";
const shot = async (page: Page, name: string) => {
  if (!process.env.SHOTS_DIR) return;
  mkdirSync(process.env.SHOTS_DIR, { recursive: true });
  await page.waitForTimeout(400);
  await page.screenshot({ path: `${process.env.SHOTS_DIR}/share-delete-${name}.png` });
};

async function open(page: Page, url: string) {
  await page.goto(url);
  await page.locator(".k-splash").waitFor({ state: "detached" });
}
async function openShare(page: Page, flags: string) {
  await open(page, `/?mock=1&${flags}#/`);
  await page.getByTestId("crucible-share").click();
  await expect(page.getByTestId("crucible-share-pop")).toBeVisible();
}

test.beforeEach(async ({ context }) => {
  await context.route(/^https?:\/\//, (route) =>
    ["localhost", "127.0.0.1"].includes(new URL(route.request().url()).hostname) ? route.continue() : route.abort());
});

test("a profile's share: the question, Cancel, Delete, and Share makes a new link", async ({ page }) => {
  await openShare(page, "crucible=shared");
  await page.getByTestId("crucible-share-delete").click();
  const ask = page.getByTestId("share-delete");
  await expect(ask).toContainText("The link and the code H7QK-3MZP stop working at once.");
  await expect(ask).toContainText("Whoever has it installed keeps it, but gets no more updates.");
  await expect(ask).toContainText("Your profile on this PC stays as it is.");
  await expect(ask).toContainText("This can't be undone. If you share it again, it gets a new link and a new code.");
  await expect(page.getByTestId("share-delete-public")).toHaveCount(0);
  await expect(page.getByTestId("share-delete-public-files")).toHaveCount(0);
  await shot(page, "desktop");
  await page.getByRole("dialog").filter({ has: ask }).getByRole("button", { name: "Cancel" }).click();
  await expect(ask).toHaveCount(0);
  expect(await asked(page)).toEqual([]);

  await page.getByTestId("crucible-share-delete").click();
  await page.getByTestId("share-delete-go").click();
  await expect(ask).toHaveCount(0);
  await expect(page.locator(".k-toasts")).toContainText("The shared pack is deleted");
  expect(await asked(page)).toEqual([{ place: { profile: "ember-run" }, pack: PACK, visibility: "link" }]);
  // nothing is shared any more: the first share's question stands there again
  await expect(page.getByTestId("crucible-share-confirm")).toBeVisible();
  await page.getByTestId("crucible-share-confirm").click();
  await expect(page.getByTestId("crucible-code")).toBeVisible({ timeout: 15_000 });
  await expect(page.getByTestId("crucible-share-delete")).toBeVisible();
});

const REFUSALS: [string, string][] = [
  ["notFound", "Crucible can't delete this pack right now. It may be under review or was taken down. Try again later."],
  ["busy", "Crucible is busy right now. Wait a minute, then try again."],
  ["later", "Crucible can't delete the pack right now. Try again later."],
  ["offline", "Kiln can't reach Crucible. Check your internet and try again."],
  ["uploading", "The pack is still being uploaded. Stop the upload, then try again."],
];
test("with the keyboard: each refusal says what to do, keeps the share, and Delete works again", async ({ page }) => {
  await openShare(page, "crucible=shared");
  await page.getByTestId("crucible-share-delete").focus();
  await page.keyboard.press("Enter");
  const go = page.getByTestId("share-delete-go");
  await go.focus();
  for (const [reason, says] of REFUSALS) {
    await mock(page, "failUnshare", reason);
    await page.keyboard.press("Enter");
    await expect(page.getByTestId("share-delete-said")).toHaveText(says);
    expect(await shared(page)).toEqual(["ember-run"]);
    await go.focus();
  }
  // this PC can't: no Delete that would be refused again
  await mock(page, "failUnshare", "notThisPc");
  await page.keyboard.press("Enter");
  await expect(page.getByTestId("share-delete-said")).toContainText("so it can't be deleted from here. The link keeps working.");
  await expect(go).toHaveCount(0);
  await page.keyboard.press("Escape");
  await expect(page.getByTestId("share-delete")).toHaveCount(0);
  await expect(page.getByTestId("crucible-code")).toHaveText("H7QK-3MZP");
  await page.getByTestId("crucible-share-delete").focus();
  await page.keyboard.press("Enter");
  await go.focus();
  await page.keyboard.press("Enter");
  await expect(page.getByTestId("share-delete")).toHaveCount(0);
  expect(await shared(page)).toEqual([]);
});

test("an account's share, signed out: the sign-in, then the same question goes on", async ({ page }) => {
  await openShare(page, "crucible=shared,accountshare");
  await page.getByTestId("crucible-share-delete").click();
  await expect(page.getByTestId("share-delete-said")).toHaveText("This pack belongs to your Discord account. Sign in to delete it.");
  await expect(page.getByTestId("share-delete-go")).toHaveCount(0);
  await page.getByTestId("share-delete-signin").click();
  await page.getByTestId("kc-signin-open").click();
  await expect(page.getByTestId("share-delete-go")).toBeVisible({ timeout: 20_000 });
  await expect(page.getByTestId("share-delete-said")).toHaveCount(0);
  await page.getByTestId("share-delete-go").click();
  await expect(page.getByTestId("share-delete")).toHaveCount(0);
  expect(await shared(page)).toEqual([]);
});

test("an account's share: a session that ended, another account's pack, and a pack made public meanwhile", async ({ page }) => {
  await openShare(page, "discord=in&crucible=shared");
  await page.getByTestId("crucible-share-delete").click();
  const go = page.getByTestId("share-delete-go"), said = page.getByTestId("share-delete-said");
  await mock(page, "failUnshare", "signedOut");
  await go.click();
  await expect(said).toHaveText("This pack belongs to your Discord account. Sign in to delete it.");
  await expect(page.getByTestId("share-delete-signin")).toBeVisible();
  await page.getByRole("dialog").filter({ has: said }).getByRole("button", { name: "Cancel" }).click();
  await page.getByTestId("crucible-share-delete").click();
  await mock(page, "failUnshare", "notFound");
  await go.click();
  await expect(said).toContainText("Crucible doesn't find this pack in your account.");
  await mock(page, "failUnshare", "changed", { visibility: "public" });
  await go.click();
  await expect(said).toContainText("so nothing was deleted. Read again what happens, then choose Delete.");
  await expect(page.getByTestId("share-delete-public")).toHaveText("The pack disappears from Crucible for everyone.");
  await shot(page, "changed");
  await go.click();
  await expect(page.getByTestId("share-delete")).toHaveCount(0);
  expect((await asked(page)).map((a) => a.visibility)).toEqual(["link", "link", "link", "public"]);
});

test("a banned account reads so, with a moderator's own words under it; another refusal says the site's sentence", async ({ page }) => {
  await openShare(page, "discord=in&crucible=shared");
  await page.getByTestId("crucible-share-delete").click();
  const go = page.getByTestId("share-delete-go"), said = page.getByTestId("share-delete-said");
  await mock(page, "failUnshare", "refused", { message: "Deleting packs is closed today." });
  await go.click();
  await expect(said).toHaveText("Deleting packs is closed today.");
  await expect(page.getByTestId("share-delete-reason")).toHaveCount(0);
  await mock(page, "failUnshare", "banned", { message: "Banned.", reason: "Selling other people's mods." });
  await go.click();
  await expect(said).toHaveText("Your account is banned on Crucible, so it can't delete packs. If you think that is a mistake, ask the Kiln team on the Kiln Discord.");
  await expect(page.getByTestId("share-delete-reason")).toHaveText("Selling other people's mods.");
  await expect(go).toHaveCount(0);
  expect(await shared(page)).toEqual(["ember-run"]);
});

test("another pack took its place meanwhile: nothing is deleted, the question names the new one, and Delete means that", async ({ page }) => {
  await openShare(page, "discord=in&crucible=shared");
  await page.getByTestId("crucible-share-delete").click();
  await mock(page, "failUnshare", "changed", { pack: "pk_new", code: "N3WP-4CK2", visibility: "link", account: true });
  await page.getByTestId("share-delete-go").click();
  await expect(page.getByTestId("share-delete-said")).toHaveText("This shared pack was changed in the meantime, so nothing was deleted. Read again what happens, then choose Delete.");
  await expect(page.getByTestId("share-delete")).toContainText("The link and the code N3WP-4CK2 stop working at once.");
  expect(await shared(page)).toEqual(["ember-run"]);
  await page.getByTestId("share-delete-go").click();
  await expect(page.getByTestId("share-delete")).toHaveCount(0);
  expect((await asked(page)).map((a) => a.pack)).toEqual([PACK, "pk_new"]);
});

test("a share this PC can't delete shows no button", async ({ page }) => {
  await openShare(page, "crucible=shared,nokey");
  await expect(page.getByTestId("crucible-code")).toBeVisible();
  await expect(page.getByTestId("crucible-share-delete")).toHaveCount(0);
});

test("while it uploads: the upload is stopped first, then the pack is deleted", async ({ page }) => {
  await openShare(page, "crucible=shared");
  await page.getByTestId("crucible-update-link").click();
  await expect(page.getByTestId("crucible-share-progress")).toBeVisible();
  await page.getByTestId("crucible-share-delete").click();
  await expect(page.getByTestId("share-delete-uploading")).toHaveText("It is still being uploaded. The upload is stopped first.");
  await page.getByTestId("share-delete-go").click();
  await expect(page.getByTestId("share-delete")).toHaveCount(0);
  await expect(page.getByTestId("crucible-share-confirm")).toBeVisible();
  expect(await shared(page)).toEqual([]);
  await page.waitForTimeout(1500); // (the upload would have ended by now)
  expect(await shared(page)).toEqual([]);
});

test("a server's pack", async ({ page }) => {
  await open(page, "/#/servers/lab/overview");
  await page.evaluate(() => { location.hash = "/servers/lab/modpack"; });
  await page.getByTestId("players-pack-share").click({ timeout: 30_000 });
  await expect(page.getByTestId("players-pack-shared")).toBeVisible({ timeout: 30_000 });
  await page.getByTestId("players-pack-delete").click();
  await expect(page.getByTestId("share-delete")).toContainText("Your server and its mods stay as they are.");
  await page.getByTestId("share-delete-go").click();
  await expect(page.getByTestId("players-pack-shared")).toHaveCount(0);
  await expect(page.getByTestId("players-pack-share")).toBeVisible();
  expect(await asked(page)).toEqual([{ place: { server: "lab" }, pack: expect.any(String), visibility: "link" }]);
});

test("a public pack from Pack Studio: its versions stay for servers, the next publish is a new pack", async ({ page }) => {
  await open(page, "/?mock=1&discord=in&studio=published#/studio/ember-run/publish");
  await page.getByTestId("studio-delete-shared").click();
  await expect(page.getByTestId("share-delete-public")).toBeVisible();
  await expect(page.getByTestId("share-delete-public-files")).toHaveText("People who have the pack can still install it for 30 more days. After that it is gone.");
  await expect(page.getByTestId("share-delete")).toContainText("The pack stays here in Pack Studio");
  await page.getByTestId("share-delete-go").click();
  await expect(page.getByTestId("studio-delete-shared")).toHaveCount(0);
  await expect(page.getByTestId("studio-state")).toHaveText("Draft");
  await expect(page.getByTestId("studio-server-pack-1.0.0")).toBeEnabled();
  await expect(page.getByTestId("studio-history")).not.toContainText("H7QK-3MZP");
  expect(await asked(page)).toEqual([{ place: { studio: "ember-run" }, pack: expect.any(String), visibility: "public" }]);
  await page.getByTestId("studio-vis-link").check();
  await page.getByTestId("studio-publish-go").click();
  await expect(page.getByTestId("studio-published-link")).toBeVisible({ timeout: 15_000 });
  await expect(page.getByTestId("studio-delete-shared")).toBeVisible();
});

test.describe("on the Deck", () => {
  test.use({ viewport: { width: 1280, height: 800 } });
  const focused = (page: Page) => page.evaluate(() => (document.activeElement as HTMLElement | null)?.dataset?.deckId ?? null);
  const pad = async (page: Page, button: string) => {
    for (const pressed of [true, false]) {
      await page.evaluate(([b, p]) => (window as unknown as { __kilnMock: { emit: (n: string, v: unknown) => void } }).__kilnMock
        .emit("kiln://gamepad", { kind: "button", button: b, pressed: p, repeat: false, device: "event9" }), [button, pressed] as const);
    }
    await page.waitForTimeout(80);
  };
  test("in every language nothing of the longest question is cut off", async ({ page }) => {
    await page.goto("/?deck=steamdeck&crucible=shared#/");
    await page.locator('[data-deck-id="crucible-share"]').focus();
    await pad(page, "a");
    await page.locator('[data-deck-id="crucible-share-delete"]').click();
    await mock(page, "failUnshare", "changed", { visibility: "public" });
    await page.locator('[data-deck-id="share-delete-go"]').click();
    await expect(page.getByTestId("share-delete-public-files")).toBeVisible();
    for (const lang of LANGUAGES) {
      await speak(page, lang);
      await shot(page, "deck-" + lang);
      expect(await cutOff(page, "share-delete"), lang).toEqual([]);
    }
  });

  test("with a controller: from the share, to the question, to Delete; B goes back", async ({ page }) => {
    await page.goto("/?deck=steamdeck&crucible=shared#/");
    await page.locator('[data-deck-id="crucible-share"]').waitFor();
    await page.locator('[data-deck-id="crucible-share"]').focus();
    await pad(page, "a");
    await expect(page.getByTestId("deck-crucible-code")).toHaveText("H7QK-3MZP");
    const to = async (id: string, by: string) => { for (let i = 0; i < 6 && (await focused(page)) !== id; i++) await pad(page, by); expect(await focused(page)).toBe(id); };
    await to("crucible-share-delete", "left");
    await pad(page, "a");
    await expect(page.getByTestId("share-delete")).toContainText("The link and the code H7QK-3MZP stop working at once.");
    await expect.poll(() => focused(page)).toBe("share-delete-no");
    await shot(page, "deck");
    await pad(page, "b");
    await expect(page.getByTestId("share-delete")).toHaveCount(0);
    await expect(page.getByTestId("deck-crucible-code")).toBeVisible();
    expect(await asked(page)).toEqual([]);

    await to("crucible-share-delete", "left");
    await pad(page, "a");
    await expect.poll(() => focused(page)).toBe("share-delete-no");
    await mock(page, "failUnshare", "offline");
    await to("share-delete-go", "right");
    await pad(page, "a");
    await expect(page.getByTestId("share-delete-said")).toHaveText("Kiln can't reach Crucible. Check your internet and try again.");
    await to("share-delete-go", "right");
    await pad(page, "a");
    await expect(page.getByTestId("share-delete")).toHaveCount(0);
    expect(await shared(page)).toEqual([]);
    expect(await asked(page)).toHaveLength(2);
  });
});
