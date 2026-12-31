// The finished programs: the Nexus Mods launcher and `kilnctl` hold nothing of kiln.nexus, a direct launcher does.
//
//   bun scripts/catalog-off-programs.ts --absent  --dist <pages> <launcher>...   the Nexus Mods build
//   bun scripts/catalog-off-programs.ts --absent  --no-pages <program>...        kilnctl, either build
//   bun scripts/catalog-off-programs.ts --present --dist <pages> <launcher>...   the direct build: else the two above
//                                                                                would prove nothing
//
// A launcher carries its pages compressed (brotli, by Tauri), so they are unpacked from the program itself and searched
// like built pages (site-markers.ts). `--dist` names the pages the program was built from: every script and style of
// them must have been unpacked, so a check that could not read the program never passes. Rust's strings are stored as
// they are and searched for: the site's address, its signed formats, API paths, link form, the sentences of the engine's
// site code, and the catalog's key once keys.rs has one. The test hook is in none of them. Exit 0 as wanted, 1 not, 2 bad use.
import { existsSync, readdirSync, readFileSync } from "node:fs";
import { constants, brotliDecompressSync } from "node:zlib";
import { join } from "node:path";
import { decode, files, pageMarkers, siteWords, withoutMap } from "./site-markers";

const repo = new URL("../../", import.meta.url).pathname;
const catalog = join(repo, "crates/kiln-mod-updates/src/crucible/catalog");

/** Kiln's own Rust, without its test files. */
export function rust(): string[] {
  const roots = [...["crates", "runner"].flatMap((group) => readdirSync(join(repo, group)).map((name) => join(repo, group, name, "src"))),
    join(repo, "launcher/src-tauri/src")].filter((root) => existsSync(root));
  return roots.flatMap((root) => files(root)).filter((f) => f.endsWith(".rs") && !/\/tests(\.rs|\/)|_tests\.rs$|\/e2e\.rs$/.test(f));
}

/** The catalog's public key as keys.rs has it (empty until the site's is written there). */
export const catalogKey = () => {
  const found = /pub const CATALOG_KEY: &str = "([^"]*)";/.exec(readFileSync(join(catalog, "keys.rs"), "utf8"));
  if (!found) throw new Error("no CATALOG_KEY line in keys.rs");
  return found[1];
};

/**
 * Every sentence of Kiln's Rust that names the site (the longest piece that does, between {placeholders}). The site code
 * of the engine says it freely. Code that a Nexus Mods build or `kilnctl` carries says "the mod's own page" instead, so
 * a sentence of theirs that names the site is found here and then in the program.
 *
 * The bare word `kiln.nexus` is allowed everywhere: it is the value of `source.type` in the pack format, which every
 * build reads and writes. It is data, not a sentence (and it is the host of today's public "Install with Kiln" page).
 */
export function engineSentences(): string[] {
  const out = new Set<string>();
  for (const f of rust()) {
    const site = f.startsWith(catalog + "/");
    // (a sentence written over several lines is one)
    for (const line of readFileSync(f, "utf8").replace(/\\\r?\n\s*/g, "").split("\n")) {
      if (/^\s*\/\//.test(line)) continue;
      for (const [, literal] of line.matchAll(/"((?:[^"\\]|\\.)*)"/g)) {
        const piece = literal.replace(/\\(["'\\])/g, "$1").split(/\{[^}]*\}/)
          .filter((p) => p.includes("kiln.nexus")).sort((a, b) => b.length - a.length)[0]?.trim();
        // outside the site code an address of today's public pages may stand; a sentence has a space in it
        if (piece && (site ? piece.length >= 14 : piece.includes(" "))) out.add(piece);
      }
    }
  }
  return [...out];
}

/** What the engine leaves in a program, by kind. A direct launcher must have one of each. */
export function engineMarkers(key = catalogKey()): Record<string, string[]> {
  return {
    address: ["kiln.nexus/api", "kiln.nexus/mods"],
    format: ["crucible.mod-version", "crucible.feed", "signed-mod-version", "signed-feed"],
    path: ["/mod-versions/"],
    link: ["crucible/mod/"],
    sentence: engineSentences(),
    ...(key ? { key: [key] } : {}),
  };
}

/**
 * A sentence of the test hook for a site on this machine (`KILN_CRUCIBLE_DEV`, catalog/dev.rs): it is compiled into debug
 * and test builds only, so no program that ships holds it, not even a direct launcher.
 */
export const TEST_HOOK = "KILN_CRUCIBLE_DEV: catalog-api";

/** Where a program keeps data (ELF and PE: every section that isn't code); any other file, all of it. */
export function dataRanges(b: Buffer): [number, number][] {
  const out: [number, number][] = [];
  const range = (from: number, length: number) => { if (length && from < b.length) out.push([from, Math.min(b.length, from + length)]); };
  if (b.length > 64 && b.readUInt32BE(0) === 0x7f454c46 && b[4] === 2 && b[5] === 1) {
    const at = Number(b.readBigUInt64LE(0x28)), size = b.readUInt16LE(0x3a), count = b.readUInt16LE(0x3c);
    for (let i = 0; i < count && at + i * size + 64 <= b.length; i++) {
      const h = at + i * size, type = b.readUInt32LE(h + 4), flags = Number(b.readBigUInt64LE(h + 8));
      // PROGBITS, loaded (ALLOC), not code (EXECINSTR)
      if (type === 1 && flags & 2 && !(flags & 4)) range(Number(b.readBigUInt64LE(h + 0x18)), Number(b.readBigUInt64LE(h + 0x20)));
    }
  } else if (b.length > 0x40 && b[0] === 0x4d && b[1] === 0x5a) {
    const pe = b.readUInt32LE(0x3c);
    if (pe + 24 < b.length && b.readUInt32LE(pe) === 0x4550) {
      const count = b.readUInt16LE(pe + 6), first = pe + 24 + b.readUInt16LE(pe + 20);
      for (let i = 0; i < count && first + i * 40 + 40 <= b.length; i++) {
        const h = first + i * 40;
        // not code, not executable
        if (!(b.readUInt32LE(h + 36) & 0x20000020)) range(b.readUInt32LE(h + 20), b.readUInt32LE(h + 16));
      }
    }
  }
  return out.length ? out : [[0, b.length]];
}

/** Whether a brotli stream as Tauri writes it (a 4 MB window) could start here: its first bits make sense. */
function mayStart(b: Buffer, i: number): boolean {
  if ((b[i] & 0x0f) !== 0x0b) return false;
  const bits = b.readUInt32LE(i) >>> 4;
  const last = bits & 1;
  if (last && bits & 2) return false; // an empty stream
  const at = last ? 2 : 1;
  const nibbles = ((bits >>> at) & 3) + 4;
  if (nibbles === 7) return false;
  return nibbles === 4 || ((bits >>> (at + 2 + 4 * (nibbles - 1))) & 0xf) !== 0;
}

/** Every brotli stream in the program's data that `keep` wants. */
export function unpacked(b: Buffer, keep: (stream: Buffer) => boolean = () => true): Buffer[] {
  const out: Buffer[] = [];
  const peek = { finishFlush: constants.BROTLI_OPERATION_FLUSH, maxOutputLength: 1 << 24 };
  for (const [from, to] of dataRanges(b)) {
    for (let i = from; i + 4 <= to; i++) {
      if (!mayStart(b, i)) continue;
      // a short look first: nearly every such place is no stream, and says so at once
      try { brotliDecompressSync(b.subarray(i, Math.min(to, i + 96)), peek); }
      catch (e) { if ((e as { code?: string }).code !== "ERR_BUFFER_TOO_LARGE") continue; }
      try {
        const bytes = brotliDecompressSync(b.subarray(i, to), { maxOutputLength: 1 << 26 });
        if (bytes.length > 16 && keep(bytes)) out.push(bytes);
      } catch { /* not a stream after all */ }
    }
  }
  return out;
}

export interface Look { engine: Record<string, string[]>; pages: string[]; stored: string[]; streams: Buffer[]; hook: boolean }

/**
 * Whether a "stream" is only the program's data again: the four places looked at all stand in the data as they are.
 * Packed text never does. Nearly all that unpacks is this (chance readings of data as stored blocks, hundreds of
 * megabytes of it), and the data itself is searched as it is: searching those too took minutes for each program.
 */
function again(data: Buffer, stream: Buffer): boolean {
  const width = Math.min(48, stream.length);
  return [0, 1, 2, 3].every((k) => {
    const at = Math.floor(((stream.length - width) * k) / 3);
    return data.indexOf(stream.subarray(at, at + width)) >= 0;
  });
}

/** How much around a word shows where it was read from. */
const AROUND = 24;

/**
 * Whether a word, where it stands in a "stream", is the program's own data: with the bytes before it, or after it, it
 * stands in the program as it is. Packed text never does. What looks like a stream and does in part is a chance reading
 * that runs from the program's data into something else; Rust's literals (`source.type` among them) then look like a
 * page. The site's sentences are looked for in the data itself.
 */
function copied(data: Buffer, stream: Buffer, word: string): boolean {
  const w = Buffer.from(word);
  let at = stream.indexOf(w);
  if (at < 0) return false; // (it is there only once escapes are undone: a script)
  for (; at >= 0; at = stream.indexOf(w, at + 1)) {
    const before = stream.subarray(Math.max(0, at - AROUND), at + w.length);
    const after = stream.subarray(at, at + w.length + AROUND);
    if (![before, after].some((around) => around.length >= w.length + AROUND && data.indexOf(around) >= 0)) return false;
  }
  return true;
}

/** What of the site a program holds. */
export function look(b: Buffer, markers = engineMarkers(), pageWords = pageMarkers(), dist: string | null = null, words = siteWords()): Look {
  // the program's data, for the site's sentences as the Rust side would hold them
  const data = Buffer.concat(dataRanges(b).map(([from, to]) => b.subarray(from, to)));
  // a file of the pages is a page, however it was stored (most are found this way, without another look)
  const own = dist ? files(dist).map((f) => readFileSync(f)) : [];
  const isOwn = (s: Buffer) => own.some((f) => f.equals(s));
  const streams = unpacked(b, (s) => isOwn(s) || !again(data, s));
  const texts = streams.map((s) => withoutMap(decode(s.toString("utf8"))));
  const page = streams.map(isOwn);
  const holds = (m: string) => b.indexOf(m, 0, "utf8") >= 0 || b.indexOf(m, 0, "utf16le") >= 0 || texts.some((t) => t.includes(m));
  return {
    engine: Object.fromEntries(Object.entries(markers).map(([kind, list]) => [kind, list.filter(holds)])),
    pages: pageWords.filter((w) => texts.some((t, i) => t.includes(w) && (page[i] || !copied(data, streams[i], w)))),
    stored: words.filter((w) => data.indexOf(w, 0, "utf8") >= 0),
    streams,
    hook: holds(TEST_HOOK),
  };
}

/** The scripts and styles of `dist` that were not among the streams: what the check could not read. */
export function unread(dist: string, streams: Buffer[]): string[] {
  const pages = files(dist).filter((f) => /\.(m?js|css)$/i.test(f));
  if (!pages.length) return [`no scripts or styles in ${dist}`];
  return pages.filter((f) => { const bytes = readFileSync(f); return !streams.some((s) => s.equals(bytes)); });
}

/** The site's words a direct launcher must be seen to hold: fewer, and the search isn't reading its pages. */
export const WORDS_A_DIRECT_BUILD_HOLDS = 100;

/** What is wrong with a program; nothing when it is as wanted. */
export function judge(found: Look, want: "present" | "absent", dist: string | null, markers = engineMarkers()): string[] {
  const wrong: string[] = [];
  if (found.hook) wrong.push("holds the test hook for a local site: not a build to ship");
  if (dist) wrong.push(...unread(dist, found.streams).map((f) => `could not read the program's pages: ${f}`));
  if (want === "absent") {
    for (const [kind, list] of Object.entries(found.engine)) wrong.push(...list.map((m) => `holds the site's ${kind}: ${JSON.stringify(m)}`));
    wrong.push(...found.pages.map((m) => `its pages hold the site's: ${JSON.stringify(m)}`));
    wrong.push(...found.stored.map((m) => `holds the site's word: ${JSON.stringify(m)}`));
  } else {
    for (const kind of Object.keys(markers)) if (!found.engine[kind]?.length) wrong.push(`no ${kind} of the site found`);
    if (dist && found.pages.length < WORDS_A_DIRECT_BUILD_HOLDS) wrong.push(`only ${found.pages.length} of the site's words found in its pages`);
  }
  return wrong;
}

function main(args: string[]): number {
  const usage = "usage: bun scripts/catalog-off-programs.ts --present|--absent (--dist <pages> | --no-pages) <program>...";
  const want = args[0] === "--present" ? "present" : args[0] === "--absent" ? "absent" : null;
  const dist = args[1] === "--dist" ? args[2] : null;
  const programs = args.slice(args[1] === "--dist" ? 3 : 2);
  if (!want || (args[1] !== "--dist" && args[1] !== "--no-pages") || (args[1] === "--dist" && !dist) || !programs.length) {
    console.error(usage);
    return 2;
  }
  const markers = engineMarkers();
  const words = pageMarkers();
  if (markers.sentence.length < 10) {
    console.error(`only ${markers.sentence.length} sentences of the engine's site code to look for`);
    return 2;
  }
  const sentences = siteWords(); // (throws when the words are gone)
  let bad = 0;
  for (const program of programs) {
    const at = Date.now();
    const found = look(readFileSync(program), markers, words, dist, sentences);
    const wrong = judge(found, want, dist, markers);
    bad += wrong.length ? 1 : 0;
    for (const w of wrong.slice(0, 30)) console.log(`${program}: ${w}`);
    const held = Object.entries(found.engine).map(([k, v]) => `${k} ${v.length}/${markers[k].length}`).join(", ");
    console.log(`${wrong.length ? "FAIL" : "ok"}: ${program} (${want}): ${held}; ${found.pages.length} words in ${found.streams.length} unpacked file(s), ${((Date.now() - at) / 1000).toFixed(0)}s`
      + (markers.key ? "" : "; no catalog key in keys.rs, so none looked for"));
  }
  return bad ? 1 : 0;
}

if (import.meta.main) process.exit(main(process.argv.slice(2)));
