import { expect, test } from "bun:test";
import { fileNameOf, parseCode, shareUrl, validDescription, validName } from "../src/modInstall/site/browse/blueprints/api";

test("KS codes stay distinct from pack codes and foreign links", () => {
  for (const value of ["KS-7H2K-9M3P", "ks 7h2k9m3p", "Ks7h 2k 9m 3P", shareUrl("KS-7H2K-9M3P")]) {
    expect(parseCode(value)).toBe("KS-7H2K-9M3P");
  }
  for (const value of ["7H2K-9M3P", "KS-7777-UUUU", "KS-7H2K-9M3P", "\u00a0KS-7H2K-9M3P", " ".repeat(40) + "KS-7H2K-9M3P", "KS-AAAA-0000", "../KS-7H2K-9M3P", "https://example.com/blueprints/KS-7H2K-9M3P"]) {
    expect(parseCode(value)).toBeNull();
  }
});

test("the creator validates Crucible plain text and UTF-16 lengths", () => {
  expect(validName("🏠".repeat(50))).toBe(true);
  for (const s of ["  ", "a\nb", "a\u202eb", "🏠".repeat(51)]) expect(validName(s)).toBe(false);
  expect(validDescription("1\n2\r\n👩‍🔧")).toBe(true);
  expect(validDescription("a\u0000b")).toBe(false);
  expect(validDescription("a".repeat(2000))).toBe(true);
  expect(validDescription("a".repeat(2001))).toBe(false);
})

test("a saved build gets its name as a file name every system takes, else its code", () => {
  const of = (name: string) => fileNameOf({ name, code: "KS-7H2K-9M3P" });
  expect(of("River house")).toBe("River house.kschem");
  expect(of("Хижина 🏠")).toBe("Хижина 🏠.kschem");
  expect(of("../a\\b:c?  d. ")).toBe("a b c d.kschem");
  for (const name of ["???", "...", "CON", "com1.x"]) expect(of(name)).toBe("KS-7H2K-9M3P.kschem");
});
