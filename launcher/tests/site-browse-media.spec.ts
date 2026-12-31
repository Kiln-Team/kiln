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
const clips = { [video]: bytes };
const invalid = { ...clip, id: "img_" + "d".repeat(26), video: "https://untrusted.example/file.webm" };
const path = "/browse/mod/busy-hands";
const seed = {
  body: { "busy-hands": `![Demo](media:${id})\n\n![Hidden](media:img_${"z".repeat(26)})\n\n![Untrusted](media:${invalid.id})\n\n\`![Code](media:${id})\`\n\n![Remote](https://other.test/a.gif)` },
  gallery: { "busy-hands": [clip, still, invalid] },
};

const state = (el: HTMLVideoElement) => ({ playing: !el.paused && el.currentTime > 0, loop: el.loop, muted: el.muted, controls: el.controls });
const running = { playing: true, loop: true, muted: true, controls: true };

test("clips play by themselves on screen, silent and in a loop, until the player pauses them", async ({ page }) => {
  await page.setViewportSize({ width: 1280, height: 700 });
  const tall = { ...seed, body: { "busy-hands": `![Demo](media:${id})\n\n${"Text.\n\n".repeat(60)}![Demo two](media:${id})` } };
  const left = await open(page, { path, seed: tall, clips });
  const players = page.getByTestId("browse-tab-about").locator("video");
  const [first, second] = [players.first(), players.last()];
  await expect(players).toHaveCount(2);
  await first.scrollIntoViewIfNeeded();
  await expect.poll(() => first.evaluate(state)).toEqual(running);
  expect(await second.evaluate((el: HTMLVideoElement) => el.paused)).toBe(true);
  // the fixture is 0.6 s long: it still runs well after its end
  await page.waitForTimeout(1500);
  expect(await first.evaluate((el: HTMLVideoElement) => el.paused || el.ended)).toBe(false);
  // off screen it rests, back on screen it goes on
  await second.scrollIntoViewIfNeeded();
  await expect.poll(() => second.evaluate(state)).toEqual(running);
  await expect.poll(() => first.evaluate((el: HTMLVideoElement) => el.paused)).toBe(true);
  await first.scrollIntoViewIfNeeded();
  await expect.poll(() => first.evaluate(state)).toEqual(running);
  // the player's own pause stays
  await first.evaluate((el: HTMLVideoElement) => el.pause());
  await second.scrollIntoViewIfNeeded();
  await expect.poll(() => second.evaluate(state)).toEqual(running);
  await first.scrollIntoViewIfNeeded();
  await expect.poll(() => second.evaluate((el: HTMLVideoElement) => el.paused)).toBe(true);
  expect(await first.evaluate((el: HTMLVideoElement) => el.paused)).toBe(true);
  // the viewer starts the clip it opens
  await page.getByRole("tab", { name: /Pictures/ }).click();
  await page.getByTestId("browse-shot").first().click();
  await expect.poll(() => page.getByTestId("browse-viewer").locator("video").evaluate(state)).toEqual(running);
  expect(left).toEqual([]);
});

test("with reduced motion a clip waits for Play, and only the project's own media is shown", async ({ page }) => {
  await page.emulateMedia({ reducedMotion: "reduce" });
  let loads = 0;
  page.on("request", (r) => { if (r.url() === video) loads++; });
  const left = await open(page, { path, seed, clips });
  const about = page.getByTestId("browse-tab-about");
  const player = about.locator("video");
  await expect(player).toHaveCount(1);
  await expect(player).toHaveAttribute("aria-label", "Demo");
  await expect(player).toHaveAttribute("preload", "none");
  await player.scrollIntoViewIfNeeded();
  await page.waitForTimeout(400);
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
  // WebKitGTK without GStreamer's plugins crashes the page at the first <video> with a source: none may ever be made
  await page.addInitScript(() => {
    HTMLMediaElement.prototype.canPlayType = () => "";
    new MutationObserver((all) => {
      for (const m of all) for (const n of m.addedNodes) if (n instanceof Element && (n.matches("video") || n.querySelector("video"))) document.documentElement.dataset.video = "made";
    }).observe(document, { childList: true, subtree: true });
  });
  const left = await open(page, { path, seed });
  const about = page.getByTestId("browse-tab-about");
  await expect(about.getByAltText("Demo")).toBeVisible();
  await about.getByRole("button", { name: "Open clip in browser" }).click();
  await expect.poll(() => opened(page)).toEqual([video]);
  await page.getByRole("tab", { name: /Pictures/ }).click();
  await page.getByTestId("browse-shot").first().click();
  await expect(page.getByTestId("browse-viewer").getByRole("button", { name: "Open clip in browser" })).toBeVisible();
  expect(await page.evaluate(() => document.documentElement.dataset.video)).toBeUndefined();
  expect(left).toEqual([]);
});

test("Deck controls start both players and the description limits repeated embeds", async ({ page }) => {
  await page.emulateMedia({ reducedMotion: "reduce" });
  const repeated = Array(13).fill(`![Demo](media:${id})`).join("\n\n");
  const left = await open(page, { path: "/deck" + path, seed: { ...seed, body: { "busy-hands": repeated } }, deck: true, clips });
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
  // with focus it stays over the clip's corner
  await expect.poll(async () => {
    const [a, b] = [await play.boundingBox(), await viewer.locator("video").boundingBox()];
    return a && b && [Math.round(a.x - b.x), Math.round(a.y - b.y)];
  }).toEqual([8, 8]);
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

test("on the Deck a clip plays by itself and its button pauses it", async ({ page }) => {
  const left = await open(page, { path: "/deck" + path, seed, deck: true, clips });
  const player = page.locator(".deck-bw-text video");
  await player.scrollIntoViewIfNeeded();
  await expect.poll(() => player.evaluate(state)).toEqual(running);
  const text = page.locator(".deck-bw-text"); // (the hint bar names the same action)
  await text.getByRole("button", { name: "Pause clip" }).focus();
  await press(page, "a");
  await expect(text.getByRole("button", { name: "Play clip" })).toBeVisible();
  await page.waitForTimeout(400);
  expect(await player.evaluate((el: HTMLVideoElement) => el.paused)).toBe(true);
  expect(left).toEqual([]);
});
