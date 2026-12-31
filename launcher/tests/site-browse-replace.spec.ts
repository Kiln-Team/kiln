// A press on Replace/Install never ends in silence: "have" says the version is already there, a same-file copy from
// GitHub turns into Installed with a toast, and the install window offers Replace for the same case instead of Show it.
import { expect, test } from "@playwright/test";
import { calls, card, doOf, open, ready, toast } from "./browse";

test("a press that comes back as have is never silent", async ({ page }) => {
  await open(page, { seed: { have: ["map-pins"] } });
  await ready(page);
  await doOf(card(page, "map-pins")).click();
  await expect(toast(page, "You have this version.")).toBeVisible();
  await expect(page.getByTestId("install-window")).toHaveCount(0);
});

test("Replace on a same-file copy from GitHub turns into Installed and says where updates come from", async ({ page }) => {
  await open(page, { path: "/browse/mod/map-pins", seed: {
    marks: { "profile/ember-run map-pins": { have: "elsewhere", from: "github", version: "1.6.0", on: true } },
    linked: ["map-pins"],
  } });
  const button = doOf(page.getByTestId("browse-mod"));
  await expect(button).toHaveAttribute("data-state", "elsewhere");
  await expect(button).toHaveAccessibleName(/Replace/);
  await button.click();
  await expect(page.getByTestId("install-window")).toHaveCount(0);
  await expect(toast(page, /Map Pins.*kiln\.nexus/i)).toBeVisible();
  await expect(button).toHaveAttribute("data-state", "installed");
  expect((await calls(page, "mod_browse_install")).length).toBe(1);
});

test("the install window offers Replace for a same-file copy from GitHub and links it without downloading", async ({ page }) => {
  const link = "kiln://crucible/mod/night-lamp";
  await page.addInitScript((s) => { (window as unknown as { __kilnInstallSeed: unknown }).__kilnInstallSeed = s; }, {
    links: { start: [link], cases: { [link]: { view: { row: "same", key: "kiln/night-lamp", from: "github" } } } },
  });
  await page.goto("/?look=new#/");
  await page.locator(".k-splash").waitFor({ state: "detached" });
  const win = page.getByRole("dialog").filter({ has: page.getByTestId("install-window") });
  await expect(win.getByTestId("mi-row")).toHaveAttribute("data-row", "same");
  await expect(win).toContainText("Replaces your copy from GitHub. Updates then come from kiln.nexus.");
  await expect(win.getByTestId("mi-show")).toHaveCount(0);
  await expect(win.getByTestId("mi-go")).toHaveText("Replace");
  await expect(win.getByTestId("mi-go")).toBeEnabled();
  await win.getByTestId("mi-go").click();
  await expect(win).toHaveCount(0);
  await expect(toast(page, /Night Lamp.*kiln\.nexus/i)).toBeVisible();
});
