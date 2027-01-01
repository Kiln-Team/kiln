// The question before a step back to a Kiln without room for a world (since 1.0.6): its words (shell/olderKiln.ts), what
// each answer means (shell/sfiWarnings.ts askOlderKiln), and the texts of all languages.
import { afterEach, describe, expect, test } from "bun:test";
import { readdirSync, readFileSync } from "node:fs";
import type { OlderKiln, OlderKilnPlace, TightReason, TightWorld } from "../src/api/commands";
import { t } from "../src/i18n";
import en from "../src/i18n/en.json";
import { flatten, placeholderTokens, pluralBase } from "../src/i18n/format";
import { backupLines, canBackUp, goesBack, reasonLine, shortKiln, worldLines, worldTitle } from "../src/shell/olderKiln";
import { askOlderKiln, mountStartWarningHost, useStartWarnings } from "../src/shell/sfiWarnings";

const reason = (kind: string, count = 9310, room = 8192): TightReason => ({ kind, count, room, kiln: "1.0.6" });
const world = (reasons: TightReason[], name: string | undefined = "Embervale"): TightWorld => ({ world: "6f1c", name, files: ["/saves/world0.ksd"], kiln: "1.0.6", reasons });
const game = (worlds: TightWorld[]): OlderKilnPlace => ({ gameId: "client-steam", serverId: null, name: null, worlds });
const server = (worlds: TightWorld[]): OlderKilnPlace => ({ gameId: null, serverId: "lab", name: "Lab server", worlds });
const older = (...places: OlderKilnPlace[]): OlderKiln => ({ from: "1.0.6", version: "1.0.5", places });

describe("the words", () => {
  test("each reason says what that Kiln does to the world, with its numbers", () => {
    expect(reasonLine(reason("items"), "1.0.5+20270103.abc1234", t)).toBe(
      "With its mods it had 9,310 kinds of items, and Kiln 1.0.5 has room for 8,192. Stacks of the others can go missing from chests and backpacks, and the next save there makes that final.");
    expect(reasonLine(reason("templates-placed"), "1.0.5", t)).toContain("9,310 different things stand in it, and Kiln 1.0.5 can't save a world with more than 8,192.");
    expect(reasonLine(reason("templates-list", 17_001, 16_384), "1.0.5", t)).toContain("17,001 different things to build and meet, and Kiln 1.0.5 has room for 16,384.");
  });

  test("without the version, without a reason and for a later Kiln's reason: what the world needs, once", () => {
    const needs = "It needs Kiln 1.0.6 or newer.";
    expect(worldLines(world([reason("items"), reason("templates-list")]), null, t)).toEqual([needs]);
    expect(worldLines(world([]), "1.0.5", t)).toEqual([needs]);
    expect(worldLines(world([reason("moons")]), "1.0.5", t)).toEqual([needs]);
    expect(worldLines(world([reason("items"), reason("templates-placed")]), "1.0.5", t)).toHaveLength(2);
  });

  test("a world by its name, with its server's; one that has none by its id", () => {
    const w = world([]), nameless = { ...w, name: undefined };
    expect(worldTitle(w, game([w]), t)).toBe("Embervale");
    expect(worldTitle(w, server([w]), t)).toBe("Embervale, on the server Lab server");
    expect(worldTitle(nameless, game([nameless]), t)).toBe("World 6f1c");
  });

  test("what the backup can't bring back is said where things go missing", () => {
    const items = [world([reason("items")])], placed = [world([reason("templates-placed")])];
    expect(backupLines(older(game(items)), t)).toEqual([expect.stringContaining("your own characters")]);
    expect(backupLines(older(server(items)), t)).toEqual([expect.stringContaining("the server's world")]);
    expect(backupLines(older(game(items), server(items)), t)).toHaveLength(2);
    expect(backupLines(older(game(placed)), t)).toEqual([]);
    expect(backupLines(older(game([world([])])), t)).toHaveLength(1);
  });

  test("a folder nobody knows as a game or server here can't be backed up from the window", () => {
    expect(canBackUp(older(game([]), server([])))).toBe(true);
    expect(canBackUp(older({ ...game([]), gameId: null }))).toBe(false);
  });

  test("a version for people", () => {
    expect(shortKiln("1.0.6+20270105.abc1234")).toBe("1.0.6");
    expect(shortKiln("1.0.6+beta.3")).toBe("1.0.6 beta 3");
    expect(shortKiln("0.2.0-dev.33.47")).toBe("0.2.0-dev.33.47");
  });
});

describe("the answers", () => {
  let unmount: (() => void) | null = null;
  afterEach(() => { unmount?.(); unmount = null; });
  const ask = () => {
    const a = useStartWarnings.getState().asks[0];
    if (a?.kind !== "older-kiln") throw new Error("not asked");
    return a;
  };

  test("stay, back anyway, or the window closed without an answer", async () => {
    unmount = mountStartWarningHost();
    const what = older(game([world([reason("items")])]));
    let p = askOlderKiln(what);
    expect(ask().older).toEqual(what);
    ask().stay(); ask().answer(false);
    expect(await p).toBe("stay");
    p = askOlderKiln(what); ask().answer(true);
    expect(await p).toBe("anyway");
    p = askOlderKiln(what); ask().answer(false);
    expect(await p).toBe("cancel");
    expect([goesBack("stay"), goesBack("cancel"), goesBack("go"), goesBack("anyway")]).toEqual([false, false, true, true]);
  });

  test("no window to ask in, or one that goes away, never goes back", async () => {
    const what = older(game([world([reason("items")])]));
    expect(await askOlderKiln(what)).toBe("cancel");
    const gone = mountStartWarningHost(), p = askOlderKiln(what);
    gone();
    expect(await p).toBe("cancel");
  });
});

test("every language has the window's texts, translated, with the same values in them", () => {
  const dir = new URL("../src/i18n/", import.meta.url);
  const english = flatten(en), own = (k: string) => k.startsWith("olderKiln.");
  const files = readdirSync(dir).filter((n) => n.endsWith(".json")).sort();
  expect(files).toHaveLength(11);
  for (const name of files) {
    const table = flatten(JSON.parse(readFileSync(new URL(name, dir), "utf8")));
    const rules = new Intl.PluralRules(name.slice(0, -5));
    const forms = [...new Set(["other", ...[0, 1, 2, 5, 11, 21].map((n) => rules.select(n))])];
    const wanted = Object.keys(english).filter(own).flatMap((k) => (k.endsWith(".one") ? [] : k.endsWith(".other") ? forms.map((f) => `${pluralBase(k)}.${f}`) : [k]));
    expect(Object.keys(table).filter(own).sort(), name).toEqual(wanted.sort());
    for (const k of wanted) {
      const source = english[k] ?? english[`${pluralBase(k)}.other`];
      expect(placeholderTokens(table[k]).sort(), `${name} ${k}`).toEqual(placeholderTokens(source).sort());
      if (name !== "en.json") expect(table[k], `${name} ${k}`).not.toBe(source);
    }
  }
});
