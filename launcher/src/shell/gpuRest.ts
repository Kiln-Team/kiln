// (1.1.2) What the window gives back of the graphics card while a client game runs (shell/gameActive.ts) and nobody uses
// the window: big pictures become an empty drawing of the same size (nothing moves, every address is kept), clips let go
// of their file, the admin map's relief gives way to its tiles (useGpuRest). All of it is back at the first click, key,
// wheel or focus, and when the game has ended. The page itself stays as it is: nothing typed or opened is lost. (The fire
// and the 3D character hold no WebGL context during the whole run: Stage.tsx, deck/Fire.tsx, CharacterPreview.tsx.)
import { useSyncExternalStore } from "react";
import { appRest } from "../api/commands";
import { isGameActive, gameActive } from "./gameActive";
import { pageHidden, subscribePageHidden } from "./pageHidden";

/** The window counts as used this long after the last input in it... */
export const USED_MS = 60_000;
/** ...and this long after it went to the background or out of sight. */
export const LEFT_MS = 3_000;
/** Pictures of more pixels than this go (each pixel is 4 bytes on the card). A map tile has exactly this many and stays. */
export const BIG_PIXELS = 256 * 256;

const INPUT = ["pointermove", "pointerdown", "keydown", "wheel", "focus"] as const;

let resting = false;
let restAt = 0;
let timer: ReturnType<typeof setTimeout> | undefined;
const bringBack: (() => void)[] = [];
const listeners = new Set<() => void>();

function letGo() {
  for (const img of document.images) {
    const src = img.getAttribute("src"), w = img.naturalWidth, h = img.naturalHeight;
    // blob: a file the player picked; its address may not load a second time
    if (!src || src.startsWith("blob:") || w * h <= BIG_PIXELS) continue;
    const empty = `data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='${w}' height='${h}'/%3E`;
    img.setAttribute("src", empty);
    // (another address by now: React gave it a newer picture)
    bringBack.push(() => { if (img.isConnected && img.getAttribute("src") === empty) img.setAttribute("src", src); });
  }
  for (const video of document.querySelectorAll("video")) {
    const src = video.getAttribute("src"), poster = video.getAttribute("poster"), at = video.currentTime, playing = !video.paused;
    if (!src) continue;
    video.removeAttribute("src");
    video.removeAttribute("poster");
    video.load(); // lets go of the file; no "pause" event, which would read as the player's own
    bringBack.push(() => {
      if (!video.isConnected || video.hasAttribute("src")) return;
      if (poster) video.setAttribute("poster", poster);
      video.setAttribute("src", src);
      if (at) video.currentTime = at;
      if (playing) void video.play().catch(() => {});
    });
  }
}

function setResting(on: boolean) {
  if (resting === on) return;
  resting = on;
  if (on) letGo();
  else for (const back of bringBack.splice(0)) back();
  listeners.forEach((f) => f());
  void appRest(on).catch(() => {});
}

const away = () => pageHidden() || !document.hasFocus();

function check() {
  const left = restAt - performance.now();
  if (left > 0) { timer = setTimeout(check, left); return; }
  timer = undefined;
  setResting(true);
}
function restIn(ms: number) {
  restAt = performance.now() + ms;
  clearTimeout(timer);
  timer = setTimeout(check, ms);
}
function input(e: Event) {
  // the pointer on its way across a window in the background
  if (e.type === "pointermove" && away()) return;
  restAt = performance.now() + USED_MS;
  if (!resting) return;
  setResting(false);
  restIn(USED_MS);
}
// (away(): not a click into a frame of the page's own, which is a "blur" too)
const left = () => { if (!resting && away()) restIn(LEFT_MS); };

/** Once, at the start (main.tsx). It listens only while a client game is active. */
export function followGpuRest(): () => void {
  let stop: (() => void) | null = null;
  const follow = () => {
    if (isGameActive() === !!stop) return;
    if (stop) { stop(); stop = null; return; }
    // capture: before the page's own listeners, so a clip has its file when they play it again
    for (const name of INPUT) window.addEventListener(name, input, { capture: true, passive: true });
    window.addEventListener("blur", left);
    const unhide = subscribePageHidden(left);
    restIn(away() ? LEFT_MS : USED_MS);
    stop = () => {
      for (const name of INPUT) window.removeEventListener(name, input, { capture: true });
      window.removeEventListener("blur", left);
      unhide();
      clearTimeout(timer);
      timer = undefined;
      setResting(false);
    };
  };
  const off = gameActive.subscribe(follow);
  follow();
  return () => { off(); stop?.(); stop = null; };
}

const subscribe = (f: () => void) => { listeners.add(f); return () => { listeners.delete(f); }; };
/** True while what is on the graphics card should go: a client game runs and nobody uses the window. */
export const useGpuRest = (): boolean => useSyncExternalStore(subscribe, () => resting, () => false);
