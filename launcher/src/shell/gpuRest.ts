// (1.0.5) What the window gives back of the graphics card while a client game runs (shell/gameActive.ts) and nobody uses
// the window: big pictures become an empty drawing of the same size (nothing moves, every address is kept), clips let go
// of their file (useGpuRest: GalleryMedia.tsx), the admin map's relief gives way to its tiles (useMapRest). All of it is
// back at the first touch (the mouse over the window is one, focus or not; the relief waits until the mouse stays over
// the map), and when the game has ended. The page itself stays as it is: nothing typed or opened is lost. (The fire and
// the 3D character hold no WebGL context during the whole run: Stage.tsx, deck/Fire.tsx, CharacterPreview.tsx.)
import { useSyncExternalStore } from "react";
import { appRest } from "../api/commands";
import { isGameActive, gameActive } from "./gameActive";
import { pageHidden, subscribePageHidden } from "./pageHidden";

/** The window counts as used this long after the last input in it... */
export const USED_MS = 60_000;
/** ...and this long after it went out of sight (pageHidden.ts: minimised or in the tray, where the system says so). A
 *  window without the focus may be in sight on a second screen: USED_MS. */
export const LEFT_MS = 3_000;
/** Pictures of more pixels than this go (each pixel is 4 bytes on the card). A map tile has exactly this many and stays. */
export const BIG_PIXELS = 256 * 256;
/** The relief is made from about 200 files: a mouse that only crosses the launcher beside the game does not ask for it,
 *  one still over the map this long after it got there does. */
export const MAP_STAY_MS = 1_000;
const MAP = ".ka-map";

const INPUT = ["pointermove", "pointerdown", "keydown", "wheel", "focus"] as const;

let resting = false;
let mapResting = false;
let mapTimer: ReturnType<typeof setTimeout> | undefined;
let told: Promise<unknown> = Promise.resolve();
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
}

function setMapResting(on: boolean) {
  clearTimeout(mapTimer);
  mapTimer = undefined;
  if (mapResting === on) return;
  mapResting = on;
  listeners.forEach((f) => f());
}
function setResting(on: boolean) {
  if (resting === on) return;
  resting = on;
  if (on) letGo();
  else for (const back of bringBack.splice(0)) back();
  listeners.forEach((f) => f());
  told = told.then(() => appRest(on)).catch(() => {}); // one after another: the last word is the last one heard
}

function check() {
  const left = restAt - performance.now();
  if (left > 0) { timer = setTimeout(check, left); return; }
  timer = undefined;
  setResting(true);
  setMapResting(true);
}
function restIn(ms: number) {
  restAt = performance.now() + ms;
  clearTimeout(timer);
  timer = setTimeout(check, ms);
}
function touched(e?: Event) {
  restAt = performance.now() + USED_MS;
  if (resting) {
    setResting(false);
    restIn(USED_MS);
  }
  if (!mapResting) return;
  if (e?.type !== "pointermove") setMapResting(false);
  else if (!mapTimer && (e.target as Element).closest?.(MAP)) {
    mapTimer = setTimeout(() => {
      mapTimer = undefined;
      if (document.querySelector(`${MAP}:hover`)) setMapResting(false);
    }, MAP_STAY_MS);
  }
}
/** The window is used in a way the page gets no event of its own for (the Deck's controller). */
export const windowUsed = () => touched();
const seen = () => { if (!pageHidden()) touched(); else if (!resting) restIn(LEFT_MS); };

/** Once, at the start (main.tsx). It listens only while a client game is active. */
export function followGpuRest(): () => void {
  let stop: (() => void) | null = null;
  const follow = () => {
    if (isGameActive() === !!stop) return;
    if (stop) { stop(); stop = null; return; }
    // capture: also where the page keeps an event to itself (the map its wheel), and the focus of anything in the window
    for (const name of INPUT) window.addEventListener(name, touched, { capture: true, passive: true });
    const unhide = subscribePageHidden(seen);
    restIn(pageHidden() ? LEFT_MS : USED_MS);
    stop = () => {
      for (const name of INPUT) window.removeEventListener(name, touched, { capture: true });
      unhide();
      clearTimeout(timer);
      timer = undefined;
      setResting(false);
      setMapResting(false);
    };
  };
  const off = gameActive.subscribe(follow);
  follow();
  return () => { off(); stop?.(); stop = null; };
}

const subscribe = (f: () => void) => { listeners.add(f); return () => { listeners.delete(f); }; };
/** True while what is on the graphics card should go: a client game runs and nobody uses the window. */
export const useGpuRest = (): boolean => useSyncExternalStore(subscribe, () => resting, () => false);
/** The same for the admin map's relief, which comes back later than the rest (MAP_STAY_MS). */
export const useMapRest = (): boolean => useSyncExternalStore(subscribe, () => mapResting, () => false);
