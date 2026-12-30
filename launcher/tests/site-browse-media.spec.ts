// Real, silent output of Crucible's test/pictures/clips.py GIF fixture.
// The CDN route is fulfilled in memory. Every other remote request is blocked.
import { expect, test } from "@playwright/test";
import { readFileSync } from "node:fs";
import { open, opened, press } from "./browse";

const bytes = readFileSync(new URL("./fixtures/kiln-clip.webm", import.meta.url));
const url = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhWpMIQAAAABJRU5ErkJggg==";
const video = "https://cdn.frostdev.io/im/" + "c".repeat(64);
const id = "img_" + "a".repeat(26);
const clip = { id, video, url, thumb: url, width: 96, height: 64, caption: "A lantern", durationMs: 600 };
const still = { id: "img_" + "b".repeat(26), url, thumb: url, width: 96, height: 64, caption: "Still" };
const invalid = { ...clip, id: "img_" + "d".repeat(26), video: "https://untrusted.example/file.webm" };
const path = "/browse/mod/busy-hands";
const seed = {
  body: { "busy-hands": `![Demo](media:${id})\n\n![Hidden](media:img_${"z".repeat(26)})\n\n![Untrusted](media:${invalid.id})\n\n\`![Code](media:${id})\`\n\n![Remote](https://other.test/a.gif)` },
  gallery: { "busy-hands": [clip, still, invalid] },
};

test("controlled playback in the description and the gallery, only on demand and from the gallery", async ({ page }) => {
  await page.emulateMedia({ reducedMotion: "reduce" });
  const left = await open(page, { path, seed });
  let loads = 0;
  await page.route(video, (route) => {
    loads++;
    return route.fulfill({ status: 200, contentType: "video/webm", body: bytes });
  });
  const about = page.getByTestId("browse-tab-about");
  const player = about.locator("video");
  await expect(player).toHaveCount(1);
  await expect(player).toHaveAttribute("aria-label", "Demo");
  await expect(player).toHaveAttribute("preload", "none");
  await expect(about).toContainText("Hidden");
  await expect(about.locator("code")).toContainText("![Code]");
  await expect(about.locator("img")).toHaveCount(1);
  expect(loads).toBe(0);
  await player.scrollIntoViewIfNeeded();
  expect(await player.evaluate((el: HTMLVideoElement) => el.muted && el.controls && el.paused && !el.autoplay)).toBe(true);
  await player.evaluate((el: HTMLVideoElement) => el.play());
  await expect.poll(() => player.evaluate((el: HTMLVideoElement) => el.currentTime)).toBeGreaterThan(0);
  expect(loads).toBeGreaterThan(0);
  await page.getByRole("tab", { name: /Pictures/ }).click();
  const shots = page.getByTestId("browse-shot");
  await expect(shots.locator("video")).toHaveCount(0);
  await shots.first().click();
  const viewer = page.getByTestId("browse-viewer");
  const movie = viewer.locator("video");
  await expect(movie).toBeVisible();
  await movie.evaluate((el: HTMLVideoElement) => el.play());
  await expect.poll(() => movie.evaluate((el: HTMLVideoElement) => el.videoWidth)).toBe(96);
  await viewer.getByRole("button", { name: "Next picture" }).click();
  await expect(movie).toHaveCount(0);
  await expect(viewer.locator("img")).toBeVisible();
  await page.keyboard.press("Escape");
  await expect(viewer).toHaveCount(0);
  expect(left).toEqual([]);
});

test("a webview without VP8 gets the poster and an explicit browser action", async ({ page }) => {
  await page.addInitScript(() => { HTMLMediaElement.prototype.canPlayType = () => ""; });
  const left = await open(page, { path, seed });
  const about = page.getByTestId("browse-tab-about");
  await expect(about.getByAltText("Demo")).toBeVisible();
  await about.getByRole("button", { name: "Open clip in browser" }).click();
  await expect.poll(() => opened(page)).toEqual([video]);
  expect(left).toEqual([]);
});

test("Deck controls start both players and the description limits repeated embeds", async ({ page }) => {
  const repeated = Array(13).fill(`![Demo](media:${id})`).join("\n\n");
  const left = await open(page, { path: "/deck" + path, seed: { ...seed, body: { "busy-hands": repeated } }, deck: true });
  await page.route(video, (route) => route.fulfill({ status: 200, contentType: "video/webm", body: bytes }));
  const players = page.locator(".deck-bw-text video");
  await expect(players).toHaveCount(12);
  const button = page.getByRole("button", { name: "Play clip" }).first();
  await button.scrollIntoViewIfNeeded();
  await button.focus();
  await press(page, "a");
  await expect.poll(() => players.first().evaluate((el: HTMLVideoElement) => el.videoWidth)).toBe(96);
  await page.locator('[data-deck-id="bw-tab-pictures"]').click();
  await page.locator('[data-deck-id="bw-pic-0"]').click();
  const viewer = page.locator('[data-deck-dialog="browse-picture"]');
  const play = viewer.getByRole("button", { name: "Play clip" });
  await expect(play).toBeFocused();
  await expect(viewer.locator("video")).toBeInViewport();
  await press(page, "a");
  await expect.poll(() => viewer.locator("video").evaluate((el: HTMLVideoElement) => el.videoWidth)).toBe(96);
  await page.locator('[data-deck-id="bw-next"]').click();
  await expect(viewer.locator("video")).toHaveCount(0);
  // Moving back mounts a new player. A pointer press must also start playback from the poster.
  await page.locator('[data-deck-id="bw-prev"]').click();
  await expect(viewer.locator("video")).toBeInViewport();
  await play.click();
  await expect.poll(() => viewer.locator("video").evaluate((el: HTMLVideoElement) => el.currentTime)).toBeGreaterThan(0);
  expect(left).toEqual([]);
});
