// kiln.nexus's own words (./words/<language>.json), apart from the launcher's (../../i18n), so a build that installs
// no updates carries none of them. Same rules as there: {placeholders}, one/few/many/other, English where a language
// has no text.
import { currentLanguage, currentLocale, useT, type TFunction } from "../../i18n";
import { fill, flatten, lookupOrder, normalizeTag, pluralCount, rawIn, type Table } from "../../i18n/format";
import de from "./words/de.json" with { type: "json" };
import en from "./words/en.json" with { type: "json" };
import es from "./words/es.json" with { type: "json" };
import fr from "./words/fr.json" with { type: "json" };
import it from "./words/it.json" with { type: "json" };
import ja from "./words/ja.json" with { type: "json" };
import ko from "./words/ko.json" with { type: "json" };
import pl from "./words/pl.json" with { type: "json" };
import ptBR from "./words/pt-BR.json" with { type: "json" };
import ru from "./words/ru.json" with { type: "json" };
import zhCN from "./words/zh-CN.json" with { type: "json" };

/** The files, by the tag they are named after. */
export const FILES: Readonly<Record<string, unknown>> = { de, en, es, fr, it, ja, ko, pl, "pt-BR": ptBR, ru, "zh-CN": zhCN };

const TABLES = new Map<string, Table>(Object.entries(FILES).map(([tag, words]) => [normalizeTag(tag), flatten(words)]));
const ENGLISH = TABLES.get("en")!;

/** As `t`, for the keys of ./words. */
export const siteT: TFunction = (key, ...args) => {
  const locale = currentLocale();
  const count = pluralCount(args);
  for (const tag of lookupOrder(currentLanguage())) {
    const raw = rawIn(TABLES.get(tag), key, count, locale);
    if (raw !== undefined) return fill(raw, args, locale);
  }
  return fill(rawIn(ENGLISH, key, count, "en") ?? key, args, "en");
};

/** [`siteT`] in a component: drawn again when the language changes. */
export function useSiteT(): TFunction {
  useT();
  return siteT;
}
