// The launcher's window without the focus, or out of sight, as a page sees it: Playwright's own page always has both.
import type { Page } from "@playwright/test";

/** In sight, but another window (the game) has the focus. */
export const blur = (page: Page) => page.evaluate(() => {
  Object.defineProperty(document, "hasFocus", { value: () => false, configurable: true });
  window.dispatchEvent(new Event("blur"));
});
/** Minimised (false: shown again). */
export const minimise = (page: Page, on = true) => page.evaluate((hidden) => {
  const d = document as unknown as Record<string, unknown>;
  if (hidden) {
    Object.defineProperty(d, "hidden", { value: true, configurable: true });
    Object.defineProperty(d, "visibilityState", { value: "hidden", configurable: true });
  } else { delete d.hidden; delete d.visibilityState; }
  document.dispatchEvent(new Event("visibilitychange"));
}, on);
