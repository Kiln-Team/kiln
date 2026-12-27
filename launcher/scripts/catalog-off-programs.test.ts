// The check of finished programs (catalog-off-programs.ts), on made-up ones: clean, dirty, packed.
import { afterAll, expect, test } from "bun:test";
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { brotliCompressSync, constants } from "node:zlib";
import { TEST_HOOK, dataRanges, engineMarkers, engineSentences, judge, look, unpacked } from "./catalog-off-programs";
import { pageMarkers, siteWords } from "./site-markers";

const dir = mkdtempSync(join(tmpdir(), "catalog-off-"));
afterAll(() => rmSync(dir, { recursive: true, force: true }));

/** Bytes that are the same on every run. */
function noise(length: number, seed = 7): Buffer {
  const out = Buffer.alloc(length);
  for (let i = 0, x = seed; i < length; i++) {
    x = (Math.imul(x, 1103515245) + 12345) >>> 0;
    out[i] = x >>> 23;
  }
  return out;
}
/** As Tauri packs a page: brotli, quality 9. */
const packed = (text: string) => brotliCompressSync(Buffer.from(text), { params: { [constants.BROTLI_PARAM_QUALITY]: 9 } });
const program = (...parts: (string | Buffer)[]) => Buffer.concat(parts.flatMap((p, i) => [noise(4096, i + 1), Buffer.from(p as Buffer)]));

const key = "Tm90IGEga2V5LCBvbmx5IGEgbWFkZS11cCBzdHJpbmc=";
const markers = engineMarkers(key);
const words = pageMarkers();

/** A dist folder and its two files packed, as a program built from it carries them. */
function pages(name: string, script: string) {
  const dist = join(dir, name);
  mkdirSync(join(dist, "assets"), { recursive: true });
  const style = ".k-button{color:red}".repeat(8);
  writeFileSync(join(dist, "assets", "index.js"), script);
  writeFileSync(join(dist, "assets", "index.css"), style);
  writeFileSync(join(dist, "index.html"), "<!doctype html><html></html>");
  return { dist, parts: [packed(script), packed(style), packed("<!doctype html><html></html>")] };
}

// what today's launcher says of kiln.nexus and of packs: none of it is the site's
const PUBLIC = ["https://kiln.nexus/install/", "kiln.nexus", "www.kiln.nexus", "https://assets.kiln.nexus/map", "kiln://crucible/",
  "signed-pack", "https://frostdev.io/kiln/crucible/api/v1"];
const clean = pages("clean", `const map="https://assets.kiln.nexus";const x="${"Install with Kiln. ".repeat(20)}";`);

test("there is something to look for", () => {
  expect(engineSentences().length).toBeGreaterThanOrEqual(10);
  expect(engineSentences()).toContain("https://kiln.nexus/mods/");
  // the pack format's `source.type` is the site's name: data, never taken for a sentence
  expect(engineSentences()).not.toContain("kiln.nexus");
  expect(siteWords().length).toBeGreaterThanOrEqual(100);
});

test("a clean program passes, with what is public in it", () => {
  const b = program(...PUBLIC, ...clean.parts);
  const found = look(b, markers, words);
  expect(found.streams.length).toBeGreaterThanOrEqual(3);
  expect(judge(found, "absent", clean.dist, markers)).toEqual([]);
  // and it is no direct build
  expect(judge(found, "present", clean.dist, markers).length).toBeGreaterThan(0);
});

test("each thing of the site is found where it stands as it is", () => {
  for (const [kind, list] of Object.entries(markers)) {
    for (const marker of [list[0], list[list.length - 1]]) {
      const wrong = judge(look(program(...clean.parts, marker), markers, words), "absent", clean.dist, markers);
      expect(wrong.some((w) => w.includes(`site's ${kind}:`))).toBe(true);
    }
  }
});

test("a sentence of the site that stands in the program is found", () => {
  const word = siteWords().find((w) => w.length > 30 && /^[\x20-\x7e]+$/.test(w))!;
  const wrong = judge(look(program(...clean.parts, word), markers, words, clean.dist), "absent", clean.dist, markers);
  expect(wrong).toContain(`holds the site's word: ${JSON.stringify(word)}`);
});

test("data of the program that reads as stored blocks is no page", () => {
  // brotli stores what it can't pack as it is: such a stretch stands in the program, and is found as a "stream"
  const stretch = Buffer.concat([noise(3000, 11), Buffer.from("k-mi-target"), noise(3000, 12)]);
  const stored = packed(stretch as unknown as string);
  expect(stored.indexOf(stretch)).toBeGreaterThanOrEqual(0);
  const made = program(...clean.parts, stored);
  expect(unpacked(made).some((s) => s.equals(stretch))).toBe(true);
  const found = look(made, markers, words, clean.dist);
  // it is the program's data again: not searched a second time, and no page
  expect(found.streams.some((s) => s.equals(stretch))).toBe(false);
  expect(found.pages).toEqual([]);
  // nor when only what stands before the word is the program's (a reading that goes on into something else)
  const lead = "what a literal of the program says before: ";
  const half = packed(`${"x".repeat(200)}${lead}k-mi-target${"y".repeat(50)}`);
  expect(look(program(...clean.parts, half), markers, words, clean.dist).pages).toEqual(["k-mi-target"]);
  expect(look(program(...clean.parts, half, `${lead}k-mi-target`), markers, words, clean.dist).pages).toEqual([]);
});

test("a word of the site in a packed page is found", () => {
  const word = siteWords().find((w) => w.length > 30 && /^[\x20-\x7e]+$/.test(w))!;
  const dirty = pages("dirty", `const a="${"Install with Kiln. ".repeat(20)}";const b=${JSON.stringify(word)};`);
  const found = look(program(...PUBLIC, ...dirty.parts), markers, words);
  expect(found.pages).toContain(word);
  expect(judge(found, "absent", dirty.dist, markers).join("\n")).toContain("its pages hold the site's");
});

test("a direct build holds one of each, and its words", () => {
  const direct = pages("direct", `const words=${JSON.stringify(siteWords())};const a="https://kiln.nexus/mods/";`);
  const b = program(...Object.values(markers).map((l) => l[0]), ...direct.parts);
  const found = look(b, markers, words);
  expect(judge(found, "present", direct.dist, markers)).toEqual([]);
  expect(judge(found, "absent", direct.dist, markers).length).toBeGreaterThan(5);
});

test("no program that ships holds the test hook, a direct launcher neither", () => {
  // the sentence is the one of the hook's own code
  expect(readFileSync(join(import.meta.dir, "../../crates/kiln-mod-updates/src/crucible/catalog/dev.rs"), "utf8")).toContain(TEST_HOOK);
  const direct = pages("hooked", `const words=${JSON.stringify(siteWords())};const a="https://kiln.nexus/mods/";`);
  const b = program(...Object.values(markers).map((l) => l[0]), TEST_HOOK, ...direct.parts);
  expect(judge(look(b, markers, words), "present", direct.dist, markers)).toEqual(["holds the test hook for a local site: not a build to ship"]);
  expect(judge(look(program(...clean.parts, TEST_HOOK), markers, words), "absent", clean.dist, markers).join("\n")).toContain("test hook");
});

test("a program whose pages can't be read never passes", () => {
  const unpackedPages = program("const a='plain, not packed';".repeat(20));
  const wrong = judge(look(unpackedPages, markers, words), "absent", clean.dist, markers);
  expect(wrong.join("\n")).toContain("could not read the program's pages");
  // built from other pages than the ones named
  const other = pages("other", `const y="${"Other pages entirely. ".repeat(20)}";`);
  expect(judge(look(program(...other.parts), markers, words), "absent", clean.dist, markers).join("\n")).toContain("could not read");
});

test("only data is searched for packed files: not code", () => {
  // an ELF with one code and one data section
  const elf = Buffer.alloc(64 + 3 * 64 + 2000);
  elf.writeUInt32BE(0x7f454c46, 0);
  elf[4] = 2; elf[5] = 1;
  elf.writeBigUInt64LE(64n, 0x28); elf.writeUInt16LE(64, 0x3a); elf.writeUInt16LE(3, 0x3c);
  const section = (i: number, flags: bigint, from: number, length: number) => {
    const h = 64 + i * 64;
    elf.writeUInt32LE(1, h + 4); elf.writeBigUInt64LE(flags, h + 8);
    elf.writeBigUInt64LE(BigInt(from), h + 0x18); elf.writeBigUInt64LE(BigInt(length), h + 0x20);
  };
  section(1, 6n, 256, 1000); // code
  section(2, 2n, 1256, 1000); // data
  expect(dataRanges(elf)).toEqual([[1256, 2256]]);
  const page = packed("const inData=1;".repeat(30));
  page.copy(elf, 1300);
  expect(unpacked(elf).map((b) => b.toString()).some((t) => t.startsWith("const inData"))).toBe(true);
  // a file that is neither: all of it
  expect(dataRanges(Buffer.alloc(100))).toEqual([[0, 100]]);
  // a PE with one code and one data section
  const pe = Buffer.alloc(2048);
  pe[0] = 0x4d; pe[1] = 0x5a; pe.writeUInt32LE(0x80, 0x3c); pe.writeUInt32LE(0x4550, 0x80);
  pe.writeUInt16LE(2, 0x86); pe.writeUInt16LE(0, 0x94);
  const head = 0x80 + 24;
  pe.writeUInt32LE(0x60000020, head + 36); pe.writeUInt32LE(512, head + 16); pe.writeUInt32LE(512, head + 20);
  pe.writeUInt32LE(0x40000040, head + 40 + 36); pe.writeUInt32LE(512, head + 40 + 16); pe.writeUInt32LE(1024, head + 40 + 20);
  expect(dataRanges(pe)).toEqual([[1024, 1536]]);
});
