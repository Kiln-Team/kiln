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
  "browse.category.combat": ["fr"],
  "browse.category.ui": ["fr", "pt-BR"],
  "browse.channel.alpha": ["de", "fr", "it"],
  "browse.channel.beta": ["de", "es", "it", "pl", "pt-BR"],
  "browse.do.aria": ["de", "es", "it", "ja", "ko", "pl", "pt-BR", "ru"],
  "browse.do.update": ["de"],
  "browse.filter.worksKiln": ["de", "es", "fr", "it", "ja", "ko", "pl", "pt-BR", "ru", "zh-CN"],
  "browse.link.discord": ["de", "es", "fr", "it", "ja", "ko", "pl", "pt-BR", "ru", "zh-CN"],
  "browse.link.homepage": ["de"],
  "browse.link.wiki": ["de", "es", "fr", "it", "pl", "pt-BR"],
  "browse.mod.details": ["de"],
  "browse.mod.licence": ["fr"],
  "browse.mod.links": ["de", "pt-BR"],
  "browse.mod.size": ["de", "it", "pt-BR"],
  "browse.mod.tab.about": ["fr"],
  "browse.mod.tab.addons": ["de"],
  "browse.mod.tab.versions": ["fr"],
  "browse.mod.version": ["de", "fr"],
  "browse.need.optional": ["de"],
  "browse.packs.mods.one": ["es", "fr", "it", "pl", "pt-BR"],
  "browse.packs.mods.other": ["es", "fr", "pt-BR"],
  "browse.packs.tags": ["de", "pt-BR"],
  "browse.side.server": ["de", "it"],
  "browse.sort.name": ["de"],
  "browse.stat.downloads.one": ["it", "pt-BR"],
  "browse.stat.downloads.other": ["pt-BR"],
  "browse.tabs.mods": ["de", "es", "fr", "pt-BR"],
  "browse.tabs.packs": ["de", "es", "pt-BR"],
  "install.beta": ["de", "es", "it", "pl", "pt-BR"],
  "install.version": ["de", "fr"],
};

test("a text that is still English's is one that is meant to be", () => {
  const files = Object.fromEntries(langs(words).filter((f) => f !== "en.json").map((f) => [f.replace(/\.json$/, ""), read(join(words, f))]));
  expect(sameProblems(en, files, SAME, true)).toEqual([]);
});
