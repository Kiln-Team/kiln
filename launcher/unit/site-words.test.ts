// kiln.nexus's own words (src/modInstall/site/words): the rules of src/i18n, and every language has every text.
import { expect, test } from "bun:test";
import { readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { flatten } from "../src/i18n/format";
import { checkLocale, pluralShapeProblems, sameProblems, untranslated } from "../scripts/i18n-check";

const src = join(import.meta.dir, "..", "src");
const words = join(src, "modInstall", "site", "words");
const read = (path: string) => JSON.parse(readFileSync(path, "utf8")) as unknown;
const en = flatten(read(join(words, "en.json")));
const langs = (dir: string) => readdirSync(dir).filter((f) => f.endsWith(".json")).sort();

test("the site's words are in every language the launcher is in", () => {
  expect(langs(words)).toEqual(langs(join(src, "i18n")));
  expect(pluralShapeProblems(en)).toEqual([]);
  for (const file of langs(words)) {
    const table = read(join(words, file));
    expect({ file, problems: checkLocale(en, table), untranslated: untranslated(en, table) }).toEqual({ file, problems: [], untranslated: [] });
  }
});

// as scripts/i18n-same.json for the launcher's own words: the copies of English that are meant to be. Kept here, so
// that the launcher's list names none of the site's words.
const SAME = {
  "browse.channel.beta": ["pl", "pt-BR"],
  "browse.do.aria": ["ja", "ko", "pl", "pt-BR", "ru"],
  "browse.filter.worksKiln": ["ja", "ko", "pl", "pt-BR", "ru", "zh-CN"],
  "browse.link.discord": ["ja", "ko", "pl", "pt-BR", "ru", "zh-CN"],
  "browse.link.wiki": ["pl", "pt-BR"],
  "browse.mod.links": ["pt-BR"],
  "browse.mod.size": ["pt-BR"],
  "browse.packs.mods.one": ["pl", "pt-BR"],
  "browse.packs.mods.other": ["pt-BR"],
  "browse.packs.tags": ["pt-BR"],
  "browse.stat.downloads.one": ["pt-BR"],
  "browse.stat.downloads.other": ["pt-BR"],
  "browse.tabs.mods": ["pt-BR"],
  "browse.tabs.packs": ["pt-BR"],
  "install.beta": ["de", "es", "it", "pl", "pt-BR"],
  "install.version": ["de", "fr"],
};

test("a text that is still English's is one that is meant to be", () => {
  const files = Object.fromEntries(langs(words).filter((f) => f !== "en.json").map((f) => [f.replace(/\.json$/, ""), read(join(words, f))]));
  expect(sameProblems(en, files, SAME, true)).toEqual([]);
});
