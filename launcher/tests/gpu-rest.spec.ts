// (1.0.5) shell/gpuRest.ts: a game runs and the window is out of sight or untouched for a minute: big pictures, clips and
// the admin map's relief leave the graphics card; all of it is back when the window is shown or touched (the mouse over it
// is enough; for the relief it must stay over the map) or the game ends, and the page did not move for it.
// (The 3D character: char3d-editor.spec.ts; the fire: fire-teardown.spec.ts; the timing: unit/gpu-rest.test.ts.)
import { expect, test, type Page } from "@playwright/test";
import { readFileSync } from "node:fs";
import config from "../playwright.config";
import { open } from "./browse";
import { BASE, DETAIL, FOG, png } from "./fixtures/reliefArt";
import { blur, minimise } from "./fixtures/windowFocus";

test.use({ launchOptions: { executablePath: config.use?.launchOptions?.executablePath, args: ["--use-angle=swiftshader", "--enable-unsafe-swiftshader", "--ignore-gpu-blocklist"] } });

type Mock = { externalStart: (id: string) => void; stopGame: (id?: string) => void; calls: () => string[] };
const game = (page: Page, on: boolean) => page.evaluate((run) => {
  const m = (window as unknown as { __kilnMock: Mock }).__kilnMock;
  if (run) m.externalStart("client-steam"); else m.stopGame("client-steam");
}, on);
const WAIT = { timeout: 15_000 };

const big = `data:image/png;base64,${png(512, [90, 60, 40]).toString("base64")}`;
const clipUrl = "https://cdn.frostdev.io/im/" + "c".repeat(64);
const clip = { id: "img_" + "a".repeat(26), video: clipUrl, url: big, thumb: big, width: 512, height: 512, caption: "A lantern", durationMs: 600 };
const still = { id: "img_" + "b".repeat(26), url: big, thumb: big, width: 512, height: 512, caption: "Still" };
const seed = {
  body: { "busy-hands": `![Demo](media:${clip.id})\n\n![Still](media:${still.id})` },
  gallery: { "busy-hands": [clip, still] },
};

/** Every picture and clip of the page: its address, what is decoded of it, its place. */
const media = (page: Page) => page.evaluate(() => [...document.querySelectorAll<HTMLImageElement | HTMLVideoElement>("img, video")].map((el) => {
  const r = el.getBoundingClientRect();
  return { src: el.getAttribute("src"), poster: el.getAttribute("poster"), box: [r.x, r.y, r.width, r.height].map(Math.round).join() };
}));
const bigOnes = (page: Page) => page.evaluate((src) => document.querySelectorAll(`img[src="${src}"], video[src], video[poster]`).length, big);

test("Browse: big pictures and clips go while a game runs and the window is minimised, and come back as they were", async ({ page }) => {
  await open(page, { path: "/browse/mod/busy-hands", seed, clips: { [clipUrl]: readFileSync(new URL("./fixtures/kiln-clip.webm", import.meta.url)) } });
  const video = page.getByTestId("browse-tab-about").locator("video");
  await video.scrollIntoViewIfNeeded();
  await expect.poll(() => video.evaluate((v: HTMLVideoElement) => v.currentTime), WAIT).toBeGreaterThan(0);
  await expect.poll(() => page.evaluate(() => [...document.images].every((i) => i.complete)), WAIT).toBe(true);

  // no game: a minimised window keeps everything
  await minimise(page);
  await page.waitForTimeout(3500);
  expect(await bigOnes(page)).toBeGreaterThanOrEqual(2);
  const before = await media(page);
  const at = await video.evaluate((v: HTMLVideoElement) => v.currentTime);

  await game(page, true);
  await expect.poll(() => bigOnes(page), WAIT).toBe(0);
  const gone = await media(page);
  expect(gone.map((m) => m.box)).toEqual(before.map((m) => m.box));
  expect(await video.evaluate((v: HTMLVideoElement) => v.networkState)).toBe(0); // NETWORK_EMPTY: no file held
  // small ones stay: only the big picture's places changed
  expect(gone.filter((m, i) => m.src !== before[i]!.src).length).toBe(before.filter((m) => m.src === big || m.src === clipUrl).length);

  // shown again while the game runs
  await minimise(page, false);
  expect(await media(page)).toEqual(before);
  await expect.poll(() => video.evaluate((v: HTMLVideoElement) => v.currentTime), WAIT).toBeCloseTo(at, 1);

  // minimised again: the game's end alone brings it back
  await minimise(page);
  await expect.poll(() => bigOnes(page), WAIT).toBe(0);
  await game(page, false);
  await expect.poll(() => media(page), WAIT).toEqual(before);
  expect(await page.evaluate(() => (window as unknown as { __kilnMock: Mock }).__kilnMock.calls().filter((c) => c === "app_rest").length)).toBe(4);
});

test("a second screen: the launcher in sight without the focus keeps its pictures for a minute, and the mouse over it brings them back", async ({ page }) => {
  await page.clock.install();
  await open(page, { path: "/browse/mod/busy-hands", seed: { ...seed, gallery: { "busy-hands": [still] } } });
  await expect.poll(() => bigOnes(page), WAIT).toBeGreaterThanOrEqual(1);
  await page.mouse.move(300, 300);
  await game(page, true);
  await blur(page);
  const before = await media(page);
  await page.clock.fastForward(50_000);
  expect(await media(page)).toEqual(before);
  await page.clock.fastForward(11_000);
  await expect.poll(() => bigOnes(page), WAIT).toBe(0);
  // no click and no focus: the mouse alone, and a minute again
  await page.mouse.move(310, 300);
  expect(await media(page)).toEqual(before);
  await page.clock.fastForward(50_000);
  expect(await media(page)).toEqual(before);
  await page.clock.fastForward(11_000);
  await expect.poll(() => bigOnes(page), WAIT).toBe(0);
});

test("on the Deck the right stick counts as use: the pictures are back while the player reads", async ({ page }) => {
  await page.clock.install();
  await open(page, { deck: true, path: "/deck/browse/mod/busy-hands", seed: { ...seed, gallery: { "busy-hands": [still] } } });
  await expect.poll(() => bigOnes(page), WAIT).toBeGreaterThanOrEqual(1);
  const before = await bigOnes(page);
  await game(page, true);
  await page.clock.fastForward(61_000);
  await expect.poll(() => bigOnes(page), WAIT).toBe(0);
  await page.evaluate(() => (window as unknown as { __kilnMock: { emit: (n: string, v: unknown) => void } }).__kilnMock.emit("kiln://gamepad", { kind: "axis", axis: "ry", value: 0.5, device: "event9" }));
  await expect.poll(() => bigOnes(page), WAIT).toBe(before);
});

test("a clip the player started plays on in sight, goes when the window is minimised, and plays again after it", async ({ page }) => {
  await page.clock.install();
  await open(page, { path: "/browse/mod/busy-hands", seed, clips: { [clipUrl]: readFileSync(new URL("./fixtures/kiln-clip.webm", import.meta.url)) } });
  const video = page.getByTestId("browse-tab-about").locator("video");
  const paused = () => video.evaluate((v: HTMLVideoElement) => v.paused);
  await video.scrollIntoViewIfNeeded();
  await game(page, true);
  await blur(page);
  await expect.poll(paused, WAIT).toBe(true); // by itself it stands still beside a game
  await video.evaluate((v: HTMLVideoElement) => v.play());
  await page.clock.fastForward(61_000);
  await expect.poll(() => page.evaluate((src) => document.querySelectorAll(`img[src="${src}"]`).length, big), WAIT).toBe(0);
  await expect(video).toHaveAttribute("src", clipUrl);
  expect(await paused()).toBe(false);

  await minimise(page);
  await expect.poll(() => video.evaluate((v: HTMLVideoElement) => [v.hasAttribute("src"), v.hasAttribute("poster"), v.networkState].join()), WAIT).toBe("false,false,0");
  await minimise(page, false);
  await expect(video).toHaveAttribute("src", clipUrl);
  await expect.poll(paused, WAIT).toBe(false);

  // paused by the player, gone and back: it stays paused
  await video.evaluate((v: HTMLVideoElement) => v.pause());
  await minimise(page);
  await page.clock.fastForward(4_000);
  await expect(video).not.toHaveAttribute("src");
  await minimise(page, false);
  await expect(video).toHaveAttribute("src", clipUrl);
  await page.clock.fastForward(1_000);
  expect(await paused()).toBe(true);
});

test("the admin map: the relief's WebGL context goes, the flat tiles stay, and the relief is made again", async ({ page }) => {
  await page.clock.install();
  const TILE = '<svg xmlns="http://www.w3.org/2000/svg" width="256" height="256"><rect width="256" height="256" fill="#302d26"/></svg>';
  await page.route("**/assets-local/map/**", (route) => {
    const path = new URL(route.request().url()).pathname;
    if (path.endsWith("/gpu/base.bin")) return route.fulfill({ contentType: "application/octet-stream", body: BASE });
    if (path.includes("/gpu/d/")) return route.fulfill({ contentType: "image/png", body: DETAIL });
    if (path.includes("/gpu/f/")) return route.fulfill({ contentType: "image/png", body: FOG });
    if (path.includes("/tiles/")) return route.fulfill({ contentType: "image/svg+xml", body: TILE });
    return route.fulfill({ status: 404, body: "" });
  });
  await page.goto("/#/servers/lab/admin/map");
  await page.locator(".k-splash").waitFor({ state: "detached" });
  if (await page.evaluate(() => location.hash !== "#/servers/lab/admin/map")) await page.evaluate(() => { location.hash = "#/servers/lab/admin/map"; });
  const map = page.locator(".ka-map");
  await expect(map).toHaveAttribute("data-relief", "ready", { timeout: 60_000 });
  const relief = await page.evaluateHandle(() => [...document.querySelectorAll<HTMLCanvasElement>(".ka-map .leaflet-tile-pane > canvas")].map((c) => c.getContext("webgl2")).find(Boolean)!);
  expect(await relief.evaluate((gl) => gl.isContextLost())).toBe(false);

  await game(page, true);
  await minimise(page);
  await expect(map).toHaveAttribute("data-relief", "off", WAIT);
  expect(await relief.evaluate((gl) => gl.isContextLost())).toBe(true);
  await expect(page.locator(".ka-map .leaflet-tile-pane > canvas")).toHaveCount(0);
  expect(await page.locator(".ka-map img.leaflet-tile").count()).toBeGreaterThan(0);

  await minimise(page, false);
  await expect(map).toHaveAttribute("data-relief", "ready", { timeout: 60_000 });
  await expect(page.locator(".ka-map .leaflet-tile-pane > canvas")).toHaveCount(1);

  // in sight beside the game: a mouse that only crosses the map leaves it flat, one that stays brings the relief back
  await blur(page);
  const box = (await map.boundingBox())!, mid = [box.x + box.width / 2, box.y + box.height / 2] as const;
  await page.mouse.move(box.x - 20, mid[1]);
  await page.clock.fastForward(61_000);
  await expect(map).toHaveAttribute("data-relief", "off", WAIT);
  await page.mouse.move(...mid);
  await page.mouse.move(box.x - 20, mid[1]);
  await page.clock.fastForward(5_000);
  await expect(map).toHaveAttribute("data-relief", "off");
  await page.mouse.move(...mid);
  await page.clock.fastForward(1_100);
  await expect(map).toHaveAttribute("data-relief", "ready", { timeout: 60_000 });

  // flat again, and the game's end alone is enough
  await page.clock.fastForward(61_000);
  await expect(map).toHaveAttribute("data-relief", "off", WAIT);
  await game(page, false);
  await page.clock.fastForward(4_000);
  await expect(map).toHaveAttribute("data-relief", "ready", { timeout: 60_000 });
});
