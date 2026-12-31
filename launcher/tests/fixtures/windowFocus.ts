// The launcher's window in the background and in front again, as a page sees it: Playwright's own page always has focus.
import type { Page } from "@playwright/test";

export const leave = (page: Page) => page.evaluate(() => {
  Object.defineProperty(document, "hasFocus", { value: () => false, configurable: true });
  window.dispatchEvent(new Event("blur"));
});
export const back = (page: Page) => page.evaluate(() => {
  delete (document as unknown as { hasFocus?: unknown }).hasFocus;
  window.dispatchEvent(new Event("focus"));
});
