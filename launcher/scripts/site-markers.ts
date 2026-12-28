// What of kiln.nexus a build can hold, said once for the two checks that look for it: catalog-off-check.ts (built
// pages) and catalog-off-programs.ts (finished programs).
import { readdirSync, readFileSync, statSync } from "node:fs";
import { join } from "node:path";

const src = new URL("../src", import.meta.url).pathname;

export function files(path: string, out: string[] = []): string[] {
  if (statSync(path).isDirectory()) for (const n of readdirSync(path)) files(join(path, n), out);
  else out.push(path);
  return out;
}

/** JavaScript's escapes undone, so a text the bundler escaped still matches. */
export const decode = (s: string) => s
  .replace(/\\u\{([0-9a-fA-F]+)\}/g, (_, h: string) => String.fromCodePoint(parseInt(h, 16)))
  .replace(/\\u([0-9a-fA-F]{4})/g, (_, h: string) => String.fromCharCode(parseInt(h, 16)))
  .replace(/\\x([0-9a-fA-F]{2})/g, (_, h: string) => String.fromCharCode(parseInt(h, 16)))
  .replace(/\\(['"])/g, "$1");

/** The public map's host is in every build's content rules and languages: not the site. */
export const withoutMap = (s: string) => s.replace(/(?<![\w.-])assets\.kiln\.nexus/gi, "");

const FIXED = ["kiln.nexus", "k-site-", "site-note", "site-row", "site-remove", "site-goback", "site-owner", "site-brings",
  "site-leaves", "site-question", "site-match", "site-look", "site-yes", "site-together",
  "install-window", "k-mi-install", "k-mi-target", "mi-into-", "k-bw-", "deck-bw-", "mod_browse", "browse-do", "mods-add-browse"];

const values = (o: unknown, out: string[] = []): string[] => {
  if (typeof o === "string") out.push(o);
  else if (o && typeof o === "object") for (const v of Object.values(o)) values(v, out);
  return out;
};
/** A text's longest piece between its {placeholders} and quotes. */
const piece = (v: string) => v.split(/\{[^}]*\}|["\\]/).map((x) => x.trim()).sort((a, b) => b.length - a.length)[0] ?? "";

// Chinese, Japanese and Korean say in 6 characters what takes 14 in English
const CJK = /[\u3040-\u30ff\u4e00-\u9fff\uac00-\ud7af]/;
const atLeast = (v: string, cjk: number, other: number) => v.length >= (CJK.test(v) ? cjk : other);

/** The site's words in every language (longest pieces). A short one that stands elsewhere in the launcher too proves
 *  nothing and is left out; a whole sentence never is: one that stands elsewhere was copied. */
export function siteWords(): string[] {
  return (cached ??= readSiteWords());
}
let cached: string[] | null = null;
function readSiteWords(): string[] {
  const elsewhere = files(src)
    .filter((f) => !f.includes("/modInstall/site/") && /\.(tsx?|json|css|html)$/.test(f))
    .map((f) => readFileSync(f, "utf8"))
    .join("\n");
  const words = join(src, "modInstall", "site", "words");
  const own = readdirSync(words)
    .flatMap((f) => values(JSON.parse(readFileSync(join(words, f), "utf8"))))
    .map(piece)
    .filter((v) => atLeast(v, 6, 14))
    .filter((v) => atLeast(v, 24, 36) || !elsewhere.includes(v));
  if (own.length < 100) throw new Error(`only ${own.length} texts to look for in ${words}`);
  return [...new Set(own)];
}

/** What built pages are searched for. */
export const pageMarkers = () => [...new Set([...FIXED, ...siteWords()])];
