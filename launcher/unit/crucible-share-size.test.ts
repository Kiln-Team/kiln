// What the player reads when a pack is too large to share, or Crucible still checks a large file (src/crucible/state.ts):
// every language, with the sizes the backend names.   bun test unit/crucible-share-size.test.ts
import { afterEach, beforeEach, expect, test } from "bun:test";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { crucibleError, shareLimitOf, shareLine } from "../src/crucible/state";
import { registerLocale, resetLocalesForTests, setLanguage, t } from "../src/i18n";
import { flatten, placeholders } from "../src/i18n/format";

const LOCALES = ["de", "en", "es", "fr", "it", "ja", "ko", "pl", "pt-BR", "ru", "zh-CN"];
const WHY = ["signIn", "link", "file", "pack"] as const;
const WHY_FILE = ["signIn", "link"] as const;
const raw = (tag: string) => JSON.parse(readFileSync(join(import.meta.dir, "..", "src", "i18n", `${tag}.json`), "utf8"));
const refused = (shareLimit: string, file?: { name: string; bytes: number }) => ({
  code: "refused",
  message: "raw",
  detail: { shareLimit, bytes: 5 * 2 ** 30, limitBytes: 512 * 2 ** 20, fileLimitBytes: 256 * 2 ** 20, ...(file ? { file } : {}) },
});
const reset = () => { resetLocalesForTests(); setLanguage("en"); };
beforeEach(reset);
afterEach(reset);

test("a pack too large to share is said in every language, with its size and the limits", () => {
  const en = flatten(raw("en"));
  for (const tag of LOCALES) {
    const table = flatten(raw(tag));
    if (tag !== "en") registerLocale(tag, raw(tag));
    setLanguage(tag);
    for (const why of WHY) {
      const key = `crucible.share.tooLarge.${why}`;
      expect(table[key], `${tag}:${key}`).toBeTruthy();
      expect(placeholders(table[key]).sort(), `${tag}:${key}`).toEqual(placeholders(en[key]).sort());
      const text = crucibleError(refused(why), true);
      expect(text, `${tag}:${why}`).toBe(table[key].replace("{size}", "5.0 GB").replace("{limit}", "512 MB").replace("{fileLimit}", "256 MB"));
      if (tag !== "en") expect(text).not.toContain("This pack");
    }
    for (const why of WHY_FILE) {
      const key = `crucible.share.tooLarge.${why}File`;
      expect(table[key], `${tag}:${key}`).toBeTruthy();
      expect(placeholders(table[key]).sort(), `${tag}:${key}`).toEqual(placeholders(en[key]).sort());
      const text = crucibleError(refused(why, { name: "Big Mod 1.2.0", bytes: 300 * 2 ** 20 }), true);
      expect(text, `${tag}:${why}File`).toBe(table[key].replace("{name}", "Big Mod 1.2.0").replace("{size}", "300 MB").replace("{fileLimit}", "256 MB"));
      if (tag !== "en") expect(text).not.toContain("Without signing in");
    }
    expect(table["crucible.share.newLink"], `${tag}:crucible.share.newLink`).toBeTruthy();
    if (tag !== "en") expect(table["crucible.share.newLink"]).not.toBe(en["crucible.share.newLink"]);
    expect(crucibleError({ code: "busy", message: "raw", detail: { uploadUnconfirmed: true } }, true)).toBe(table["crucible.share.unconfirmed"]);
    expect(shareLine("Crucible is checking the file")).toBe(table["crucible.share.checking"]);
  }
});

test("a file over the anonymous limit names the file and its size; without detail.file it says the pack size", () => {
  expect(crucibleError({
    code: "refused",
    message: "raw",
    detail: { shareLimit: "signIn", bytes: 496 * 2 ** 20, limitBytes: 512 * 2 ** 20, fileLimitBytes: 256 * 2 ** 20, file: { name: "Big Textures 1.2.0", bytes: 300 * 2 ** 20 } },
  }, true)).toBe("Big Textures 1.2.0 is 300 MB. Without signing in, Crucible takes files up to 256 MB. Sign in with Discord to share it, or save it as a file.");
  expect(crucibleError({
    code: "refused",
    message: "raw",
    detail: { shareLimit: "link", bytes: 496 * 2 ** 20, limitBytes: 512 * 2 ** 20, fileLimitBytes: 256 * 2 ** 20, file: { name: "Big Textures 1.2.0", bytes: 300 * 2 ** 20 } },
  }, true)).toBe("Big Textures 1.2.0 is 300 MB. This link was made without signing in, so it takes files up to 256 MB. A new link with your Discord account takes more. Your friends need that new link; the old one keeps the version it has. You can also save the pack as a file.");
  expect(crucibleError(refused("link"), true))
    .toBe("This link was made without signing in, so it takes packs up to 512 MB with files up to 256 MB. This pack is 5.0 GB. A new link with your Discord account takes more. Your friends need that new link; the old one keeps the version it has. You can also save the pack as a file.");
  // malformed detail.file or a non-anonymous limit falls back to the pack/file text
  expect(crucibleError({ code: "refused", message: "raw", detail: { shareLimit: "signIn", bytes: 600 * 2 ** 20, limitBytes: 512 * 2 ** 20, fileLimitBytes: 256 * 2 ** 20, file: { name: "", bytes: 300 * 2 ** 20 } } }, true))
    .toBe("Without signing in, Crucible takes packs up to 512 MB with files up to 256 MB. This pack is 600 MB. Sign in with Discord to share it, or save it as a file.");
  expect(crucibleError(refused("pack", { name: "Big Textures 1.2.0", bytes: 300 * 2 ** 20 }), true))
    .toBe("This pack is 5.0 GB. Crucible takes packs up to 512 MB. Save it as a file and send it yourself, or share a smaller one.");
  expect(t("crucible.share.newLink")).toBe("Make a new link");
});

test("only those errors are read so; every other keeps its words", () => {
  expect(WHY.map((why) => shareLimitOf(refused(why) as never))).toEqual([...WHY]);
  expect(shareLimitOf(refused("something newer") as never)).toBeNull();
  expect(shareLimitOf(null)).toBeNull();
  expect(crucibleError(refused("something newer"))).toBe("raw");
  expect(crucibleError({ code: "refused", message: "This pack was taken down." })).toBe("This pack was taken down.");
  expect(crucibleError({ code: "busy", message: "Another share is running." })).toBe("Another share is running.");
  expect(shareLine("uploading 1.0 GB of 3.0 GB")).toBe("uploading 1.0 GB of 3.0 GB");
  expect(shareLine(undefined)).toBe("Getting ready…");
  // a full disk while the pack is written: how much is missing, not the backend's English line
  expect(crucibleError({ code: "io", message: "Kiln needs 2.0 GB of free disk space, but only 512 MB is free.", detail: { neededBytes: 2 * 2 ** 30, freeBytes: 512 * 2 ** 20 } }))
    .toBe("Not enough free disk space: 2.0 GB needed, 512 MB free. Free some space and try again.");
});
