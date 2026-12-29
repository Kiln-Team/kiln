// A modpack that links to mods on their own pages (mock mode: ?packlinks=, src/modInstall/site/packMock.ts): the pack
// window (healthy, one gone, offline) and the Deck's, Pack Studio's choice, what publishing says when the site does not
// take the pack, and "Link to it instead" in the Share window, on the Deck and on a server's Modpack page.
// KILN_LINK_SHOTS=<dir> saves screenshots, in KILN_LINK_LANG (en when not set).
import { expect, test, type Page } from "@playwright/test";
import { mkdirSync } from "node:fs";

test.use({ permissions: ["clipboard-read", "clipboard-write"] });
const SHOTS = process.env.KILN_LINK_SHOTS;
const LANG = process.env.KILN_LINK_LANG || "en";
const english = LANG === "en";
const shot = async (page: Page, name: string) => {
  if (!SHOTS) return;
  mkdirSync(SHOTS, { recursive: true });
  await page.waitForTimeout(350); // a window or a popover has finished coming in
  await page.screenshot({ path: `${SHOTS}/${LANG}-${name}.png` });
};
/** The words are checked in English; a picture run in another language only walks the windows. */
const says = async (page: Page, testid: string, text: string | RegExp) => {
  if (english) await expect(page.getByTestId(testid)).toContainText(text);
  else await expect(page.getByTestId(testid)).toBeVisible();
};

async function language(page: Page) {
  if (english) return;
  await page.evaluate(async (t) => {
    const api = (await import("/src/api/commands.ts")) as unknown as { appSettingsGet: () => Promise<Record<string, unknown>>; appSettingsSet: (s: unknown) => Promise<unknown> };
    await api.appSettingsSet({ ...(await api.appSettingsGet()), language: t });
    const i18n = (await import("/src/i18n/index.ts")) as unknown as { ensureLanguage: (p: string) => Promise<void>; setLanguage: (p: string) => void };
    await i18n.ensureLanguage(t);
    i18n.setLanguage(t);
    localStorage.setItem("kiln.language", t);
  }, LANG);
  await expect.poll(() => page.evaluate(() => document.documentElement.lang.toLowerCase())).toBe(LANG.toLowerCase());
}
async function open(page: Page, url: string) {
  await page.goto(url);
  await page.locator(".k-splash").waitFor({ state: "detached" });
  await language(page);
}
const sent = (page: Page, hook: "__kilnCrucibleMock" | "__kilnStudioMock", cmd: string) => page.evaluate(([h, c]) =>
  (window as unknown as Record<string, { requests: () => { cmd: string; args: Record<string, unknown> }[] }>)[h].requests().filter((r) => r.cmd === c).map((r) => r.args), [hook, cmd] as const);

// ---------------------------------------------------------------- the pack window

async function preview(page: Page, flags: string) {
  await open(page, `/?mock=1&packlinks=${flags}#/`);
  await page.getByTestId("crucible-got-code").click();
  await page.getByTestId("crucible-code-input").fill("k4tw9xrb");
  await page.getByTestId("crucible-code-open").click();
  await expect(page.getByTestId("crucible-preview")).toBeVisible();
}

test("the pack window: linked mods are mods like any other, with one line of where they come from", async ({ page }) => {
  await preview(page, "healthy");
  await says(page, "crucible-linked", "2 mods come from their own pages on kiln.nexus.");
  await page.getByTestId("crucible-mods-toggle").click();
  await page.getByTestId("crucible-trust").check();
  await expect(page.getByTestId("crucible-install")).toBeEnabled();
  await shot(page, "pack-window");
});

test("the pack window with a mod that can't be had says which and why", async ({ page }) => {
  await preview(page, "gone"); // the list of mods is open by itself then
  await expect(page.getByTestId("crucible-mod-cant")).toHaveCount(1);
  await says(page, "crucible-mod-why", "its author withdrew it");
  await page.getByTestId("crucible-trust").check();
  await shot(page, "pack-window-gone");
});

test("the pack window marks a mod the Library has that was taken down, and does not start", async ({ page }) => {
  await preview(page, "marked");
  await expect(page.getByTestId("crucible-mod-cant")).toHaveCount(1); // the list is open by itself
  await says(page, "crucible-mod-why", "taken down");
  await page.getByTestId("crucible-trust").check();
  await expect(page.getByTestId("crucible-install")).toBeDisabled();
  await shot(page, "pack-window-marked");
});

test("the pack window says when the Library has that version with other contents", async ({ page }) => {
  await preview(page, "gone,same");
  await says(page, "crucible-mod-why", "your Library has this version with other contents");
  await shot(page, "pack-window-same-number");
});

test("the pack window offline says to go online and does not start", async ({ page }) => {
  await preview(page, "offline");
  await says(page, "crucible-linked-stop", "go online to install this pack");
  await page.getByTestId("crucible-trust").check();
  await expect(page.getByTestId("crucible-install")).toBeDisabled();
  await shot(page, "pack-window-offline");
});

// ---------------------------------------------------------------- Pack Studio

const tab = async (page: Page, name: string) => { await page.getByTestId("studio-tab-" + name).click(); };

test("Pack Studio: the choice per mod, all at once, the Kiln it needs and the credit by page", async ({ page }) => {
  await open(page, "/?mock=1&discord=in&packlinks=on#/studio/ember-run/mods");
  await expect(page.getByTestId("studio-link-new-items")).toHaveValue("pack");
  await expect(page.getByTestId("studio-link-night-sky")).toHaveCount(0); // no page: nothing to choose
  await page.getByTestId("studio-link-new-items").selectOption("link");
  await expect(page.getByTestId("studio-link-new-items")).toHaveValue("link");
  await page.getByTestId("studio-link-all").click();
  await expect(page.getByTestId("studio-link-all")).toBeDisabled();
  await says(page, "studio-page-new-items", "kiln.nexus/mods/new-items"); // where it comes from: its page
  await shot(page, "studio-mods");
  await tab(page, "credits");
  await expect(page.getByTestId("studio-credit-by-page").first()).toBeVisible();
  // its page names the maker: no empty fields, unless the maker wants to type a credit
  const row = page.locator("tr", { has: page.getByTestId("studio-credit-type") }).first();
  const id = (await row.getAttribute("data-testid"))!.replace("studio-credit-", "");
  await expect(page.getByTestId("studio-author-" + id)).toHaveCount(0);
  await shot(page, "studio-credits-by-page");
  await row.getByTestId("studio-credit-type").click();
  await expect(page.getByTestId("studio-author-" + id)).toBeFocused();
  await shot(page, "studio-credits");
  await tab(page, "publish");
  await says(page, "studio-needs-kiln", "Players need Kiln 1.0.0 or newer");
  await shot(page, "studio-publish");
  expect((await sent(page, "__kilnStudioMock", "studio_publish")).length).toBe(0);
});

test("Pack Studio: a mod whose author asks modpacks to leave it out says so, and only the maker links it", async ({ page }) => {
  await open(page, "/?mock=1&discord=in&packlinks=on,leave#/studio/ember-run/mods");
  await says(page, "studio-leave-more-hotbars", "Its author asks modpacks to leave it out.");
  await expect(page.getByTestId("studio-leave-new-items")).toHaveCount(0);
  await page.getByTestId("studio-link-all").click();
  await expect(page.getByTestId("studio-link-all")).toBeDisabled();
  await expect(page.getByTestId("studio-link-new-items")).toHaveValue("link");
  await expect(page.getByTestId("studio-link-more-hotbars")).toHaveValue("pack");
  await shot(page, "studio-leave-out");
  await page.getByTestId("studio-link-more-hotbars").selectOption("link"); // the maker's own choice: their mod, maybe
  await expect(page.getByTestId("studio-link-more-hotbars")).toHaveValue("link");
  await says(page, "studio-leave-more-hotbars", "Its author asks modpacks to leave it out.");
});

test("Pack Studio: what may not be carried is not linked for a mod its author wants left out", async ({ page }) => {
  await open(page, "/?mock=1&discord=in&packlinks=on,choice,leave#/studio/ember-run/publish");
  await page.getByTestId("studio-publish-go").click();
  await says(page, "pack-refused", "its author asks modpacks to leave it out");
  await shot(page, "studio-refused-leave-out");
  if (english) await expect(page.getByTestId("pack-link-instead")).toHaveText("Link to it instead"); // one mod, not the left-out one
  await page.getByTestId("pack-link-instead").click();
  await expect(page.getByTestId("studio-published-link")).toBeVisible({ timeout: 15_000 });
  // the one that may only be linked is linked now, the one its author wants left out is not
  await page.evaluate(() => { location.hash = "#/studio/ember-run/mods"; });
  await expect(page.getByTestId("studio-link-new-items")).toHaveValue("link");
  await expect(page.getByTestId("studio-link-more-hotbars")).toHaveValue("pack");
});

test("Pack Studio: a site that offers no links shows no choice", async ({ page }) => {
  await open(page, "/?mock=1&packlinks=healthy#/studio/ember-run/mods");
  await expect(page.getByTestId("studio-mod-new-items")).toBeVisible();
  await expect(page.getByTestId("studio-link-new-items")).toHaveCount(0);
  await expect(page.getByTestId("studio-link-all")).toHaveCount(0);
});

test("Pack Studio: a mod the pack may not carry is linked to with one button, and it publishes", async ({ page }) => {
  await open(page, "/?mock=1&discord=in&packlinks=on,choice#/studio/ember-run/publish");
  await page.getByTestId("studio-publish-go").click();
  await says(page, "pack-refused", "A pack may not carry these");
  await says(page, "pack-refused", "New Items");
  await shot(page, "studio-refused");
  await page.getByTestId("pack-link-instead").click();
  await expect(page.getByTestId("studio-published-link")).toBeVisible({ timeout: 15_000 });
  await expect(page.getByTestId("pack-refused")).toHaveCount(0);
});

test("Pack Studio: a site that stopped taking links gets the files again with one button", async ({ page }) => {
  await open(page, "/?mock=1&discord=in&packlinks=on,off#/studio/ember-run/mods");
  await page.getByTestId("studio-link-new-items").selectOption("link");
  await tab(page, "publish");
  await page.getByTestId("studio-publish-go").click();
  await says(page, "pack-refused", "doesn't take links in packs right now");
  await shot(page, "studio-links-off");
  await page.getByTestId("pack-put-in").click();
  await expect(page.getByTestId("studio-published-link")).toBeVisible({ timeout: 15_000 });
});

// ---------------------------------------------------------------- the Share window, the Deck, a server

test("Share: what may not be carried is linked to with one button", async ({ page }) => {
  await open(page, "/?mock=1&discord=in&packlinks=choice#/");
  await page.getByTestId("crucible-share").click();
  await page.getByTestId("crucible-share-confirm").click();
  await says(page, "pack-refused", "A pack may not carry these");
  await expect(page.getByTestId("crucible-share-retry")).toHaveCount(0); // the same again would be refused again
  await shot(page, "share-refused");
  await page.getByTestId("pack-link-instead").click();
  await expect(page.getByTestId("crucible-share-done")).toBeVisible({ timeout: 15_000 });
  const asked = await sent(page, "__kilnCrucibleMock", "crucible_share");
  expect((asked.at(-1)!.request as { link?: string[] }).link).toEqual(["kiln/new-items"]);
});

test("Share: the links kept with the last share are used again, also when Kiln was closed in between", async ({ page }) => {
  await open(page, "/?mock=1&discord=in&crucible=shared&packlinks=choice,kept#/");
  await page.getByTestId("crucible-share").click();
  await page.getByTestId("crucible-update-link").click();
  await expect(page.getByTestId("crucible-share-done")).toBeVisible({ timeout: 15_000 });
  const asked = await sent(page, "__kilnCrucibleMock", "crucible_share");
  expect(asked.map((a) => (a.request as { link?: string[] }).link)).toEqual([["kiln/new-items"]]);
});

test("Share: a mod that may neither be carried nor linked just now is said so, with no button that can't help", async ({ page }) => {
  await open(page, "/?mock=1&discord=in&packlinks=choice,off#/");
  await page.getByTestId("crucible-share").click();
  await page.getByTestId("crucible-share-confirm").click();
  await page.getByTestId("pack-link-instead").click();
  await says(page, "pack-refused", "doesn't take links in packs right now");
  await page.getByTestId("pack-put-in").click();
  await says(page, "pack-refused", "it can't be linked right now either");
  await expect(page.getByTestId("pack-link-instead")).toHaveCount(0);
  await expect(page.getByTestId("crucible-share-retry")).toBeVisible();
  await shot(page, "share-neither");
});

test.describe("on the Deck", () => {
  test.use({ viewport: { width: 1280, height: 800 } });

  test("Share: the same button among the dialog's own", async ({ page }) => {
    await open(page, "/?deck=steamdeck&discord=in&packlinks=choice#/");
    await page.locator('[data-deck-id="crucible-share"]').click();
    await page.locator('[data-deck-id="crucible-share-confirm"]').click();
    await says(page, "pack-refused", "A pack may not carry these");
    await shot(page, "deck-share-refused");
    await page.locator('[data-deck-id="crucible-share-fix"]').click();
    await expect(page.getByTestId("deck-crucible-code")).toBeVisible({ timeout: 15_000 });
  });

  test("Share again after a change: the button that puts it right comes before Update link, and no toast lies over it", async ({ page }) => {
    await open(page, "/?deck=steamdeck&discord=in&crucible=shared&packlinks=choice#/");
    await page.locator('[data-deck-id="crucible-share"]').click();
    await page.locator('[data-deck-id="crucible-share-update"]').click();
    await says(page, "pack-refused", "A pack may not carry these");
    await expect(page.locator(".k-toast")).toHaveCount(0);
    await shot(page, "deck-share-again-refused");
    await page.locator('[data-deck-id="crucible-share-fix"]').click();
    await expect(page.getByTestId("pack-refused")).toHaveCount(0);
    const asked = await sent(page, "__kilnCrucibleMock", "crucible_share");
    expect((asked.at(-1)!.request as { link?: string[] }).link).toEqual(["kiln/new-items"]);
  });

  test("the pack window with a mod that can't be had", async ({ page }) => {
    await open(page, "/?deck=steamdeck&packlinks=gone#/");
    await expect(page.locator('[data-deck-screen="home"]')).toBeVisible();
    await page.evaluate(() => (window as unknown as { __kilnCrucibleMock: { link: (u: string) => void } }).__kilnCrucibleMock.link("https://frostdev.io/kiln/crucible/p/K4TW-9XRB"));
    await expect(page.getByTestId("deck-crucible-linked-gone")).toBeVisible();
    await shot(page, "deck-pack-window-gone");
  });
});

test("a server's players' pack: the same button on the Modpack page", async ({ page }) => {
  await open(page, "/?packlinks=choice#/servers/lab/overview");
  await page.waitForFunction(() => !!(window as unknown as { __kilnMock?: unknown }).__kilnMock);
  await page.evaluate(() => { location.hash = "/servers/lab/modpack"; });
  await expect(page.getByTestId("players-pack")).toBeVisible({ timeout: 30_000 });
  await page.getByTestId("players-pack-share").click();
  await says(page, "pack-refused", "A pack may not carry these");
  await page.getByTestId("pack-refused").scrollIntoViewIfNeeded();
  await shot(page, "server-refused");
  await page.getByTestId("pack-link-instead").click();
  await expect(page.getByTestId("players-pack-shared")).toBeVisible({ timeout: 30_000 });
});

// ---------------------------------------------------------------- Settings

test("Settings: where the site of mods is in the build, installs are counted for packs and mods", async ({ page }) => {
  // (the mock's site is there once a link's window is seeded)
  await page.addInitScript(() => { (window as unknown as { __kilnInstallSeed: unknown }).__kilnInstallSeed = { links: { start: [], cases: {} } }; });
  await open(page, "/?mock=1#/settings/online");
  const row = page.getByText(english ? "Crucible counts installs per day for each pack and mod." : /Crucible/).first();
  await expect(row).toBeVisible();
  await row.scrollIntoViewIfNeeded();
  await shot(page, "settings-counted");
});
