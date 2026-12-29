// Mod skills in the save editor (shared/character.mjs, shared/character-exact.mjs, src/treecheck.js, kiln/history.js):
// a character with learned skills from mods (ids outside data/skills.json) opens normally, keeps every mod skill's exact
// id, level byte and position in the list through item edits, skill edits, undo/redo and exact checks; a garbage skill
// list is still refused with the same error; a character without mod skills produces identical bytes; unknown items plus
// unknown skills stays read-only.
import { describe, expect, test } from "bun:test";
import { Buffer } from "buffer";
// @ts-ignore: plain JS editor modules
import { parseCharacter, buildCharacter, readCharacter, characterMatches } from "../src/editor/shared/character.mjs";
// @ts-ignore
import { readExactCharacter, writeExactCharacter } from "../src/editor/shared/character-exact.mjs";
// @ts-ignore
import { replaceSlots } from "../src/editor/shared/inventory.mjs";
// @ts-ignore
import { checkTree, pointsUsed } from "../src/editor/src/treecheck.js";
// @ts-ignore
import { createHistory, recordHistory, undoHistory, redoHistory, describeChange } from "../src/editor/kiln/history.js";
import items from "../src/editor/data/items.json";
import skills from "../src/editor/data/skills.json";

const isItem = (id: number) => Object.hasOwn(items, id);
const isSkill = (id: number) => Object.hasOwn(skills.nodes, id);
const WORN = new Set(["Armour_Head", "Armour_UpperBody", "Armour_Arms", "Armour_LowerBody", "Armour_Feet", "Armour_Ring", "Shield", "HookShot", "Glider", "Backpack"]);
const wearable = (id: number) => WORN.has((items as Record<string, { slot?: string }>)[id]?.slot ?? "");

const I = {
  helm: 63209182, shirt: 3372205, gloves: 27519013, pants: 9501187, boots: 30416182,
  glider: 284247111, backpack: 996296787, diamond: 61577244, scraps: 132545371, iron: 159114158, mana: 3087876,
};
const UNKNOWN_ITEM = 0x7f00abcd;

// Vanilla connected skills from Aldric: Spirit (1), Giant Slayer Hook (1), Mage Apprentice (2/3), Intelligence (1)
const VANILLA_SKILLS: [number, number][] = [
  [31613866, 1],
  [29426941, 1],
  [3166875476, 2],
  [2378964554, 1],
];
// Three synthetic mod skill ids (including high-bit unsigned 32-bit ids) placed first, middle and last
const MOD_FIRST: [number, number] = [0x7f110001, 1];
const MOD_MIDDLE: [number, number] = [0x9a220002, 3];
const MOD_LAST: [number, number] = [0xf0330003, 2];
const MIXED_SKILLS: [number, number][] = [
  MOD_FIRST,
  VANILLA_SKILLS[0],
  VANILLA_SKILLS[1],
  MOD_MIDDLE,
  VANILLA_SKILLS[2],
  VANILLA_SKILLS[3],
  MOD_LAST,
];

interface ItemRow { slot: number; itemId: number; count: number; level?: number }
function exactBlock({
  version = 5,
  level = 25,
  xp = 1200,
  skillList = VANILLA_SKILLS,
  buffs = false,
  main = [
    { slot: 0, itemId: I.diamond, count: 120 },
    { slot: 1, itemId: I.scraps, count: 5 },
    { slot: 2, itemId: I.iron, count: 75 },
  ],
  extra = [{ slot: 0, itemId: I.mana, count: 3 }],
}: {
  version?: number;
  level?: number;
  xp?: number;
  skillList?: [number, number][];
  buffs?: boolean;
  main?: ItemRow[];
  extra?: ItemRow[];
} = {}) {
  const equipment: (ItemRow | null)[] = Array(16).fill(null);
  const worn: [number, number][] = [
    [5, I.helm], [6, I.shirt], [7, I.gloves], [8, I.pants], [9, I.boots], [14, I.glider], [15, I.backpack],
  ];
  worn.forEach(([bit, itemId], slot) => { equipment[bit] = { slot, itemId, count: 1, level: 10 }; });
  const head = Buffer.alloc(version < 5 ? 0x39 : 0x3a);
  const top = Buffer.alloc(12);
  top.writeUInt32LE(level, 0); top.writeUInt32LE(xp, 4); top.writeUInt32LE(skillList.length, 8);
  const skillBytes = Buffer.alloc(5 * skillList.length);
  skillList.forEach(([id, lv], i) => { skillBytes.writeUInt32LE(id >>> 0, 5 * i); skillBytes[5 * i + 4] = lv; });
  const buffBytes = buffs
    ? Buffer.concat([Buffer.from([1, 0, 0, 0]), Buffer.alloc(20), Buffer.from([0x05, 0]), Buffer.alloc(1 + 4)])
    : Buffer.alloc(4);
  const prefix = Buffer.concat([head, top, skillBytes, buffBytes]);
  const tail = Buffer.alloc(version >= 6 ? 30 : 22);
  return writeExactCharacter({
    version, equipment, references: [0, 1, null, null], mainPages: 5, backpackPages: 4,
    main, extra, _prefix: prefix, _tail: tail, _legacyReferences: [],
  });
}

describe("mod skills in character parser and exact codec", () => {
  for (const version of [5, 6]) {
    test(`revision ${version}: three mod skills (first, middle, last) survive item edit, save and exact read-back byte-for-byte`, () => {
      const before = exactBlock({ version, skillList: MIXED_SKILLS, buffs: true });
      const { character: c, unknownItems } = readCharacter(before, isItem, isSkill, wearable);
      expect(unknownItems).toBe(false);
      expect(c.skills).toEqual(MIXED_SKILLS.map(([id, level]) => ({ id, level })));
      expect(characterMatches(before, version, c)).toBe(true);
      expect(Buffer.compare(buildCharacter(c), before)).toBe(0);

      // Edit one item count (Diamond 120 -> 125); rebuild and read back via both parsers
      const editedModel = { ...c, main: c.main.map((e: ItemRow) => (e.slot === 0 ? { ...e, count: 125 } : e)) };
      const after = buildCharacter(editedModel);
      expect(characterMatches(after, version, editedModel)).toBe(true);

      // Skill region (count + all 5-byte skill entries) is byte-for-byte identical
      const skillsSliceEnd = 0x46 + MIXED_SKILLS.length * 5;
      expect(Buffer.compare(before.subarray(0x42, skillsSliceEnd), after.subarray(0x42, skillsSliceEnd))).toBe(0);

      // Only the Diamond count byte differs across the whole player_character block
      const diffs = [...before.keys()].filter((i) => before[i] !== after[i]);
      expect(diffs.length).toBe(1);
      expect(before[diffs[0]]).toBe(120);
      expect(after[diffs[0]]).toBe(125);

      const back = parseCharacter(after, isItem, isSkill, wearable);
      const exactBack = readExactCharacter(after, version);
      expect(back.skills).toEqual(MIXED_SKILLS.map(([id, level]) => ({ id, level })));
      expect(exactBack.skills).toEqual(MIXED_SKILLS.map(([id, level]) => ({ id, level })));
      expect(Buffer.compare(writeExactCharacter(exactBack), after)).toBe(0);
    });
  }

  test("mod skill with level 0 (unlearned multi-level node) is preserved with exact byte and position", () => {
    const withZero: [number, number][] = [[0x7f110001, 0], ...VANILLA_SKILLS, [0xf0330003, 7]];
    const bytes = exactBlock({ skillList: withZero });
    const { character: c, unknownItems } = readCharacter(bytes, isItem, isSkill, wearable);
    expect(unknownItems).toBe(false);
    expect(c.skills).toEqual(withZero.map(([id, level]) => ({ id, level })));
    expect(characterMatches(bytes, 5, c)).toBe(true);
    expect(Buffer.compare(buildCharacter(c), bytes)).toBe(0);
  });

  test("undo and redo keep mod skills at exact indices with exact ids and levels", () => {
    const bytes = exactBlock({ skillList: MIXED_SKILLS });
    const c = parseCharacter(bytes, isItem, isSkill, wearable);
    const orig = { path: "character0.ksd", level: c.level, xp: c.xp, skills: c.skills, equipment: c.equipment, main: c.main, extra: c.extra, knowledge: [] };
    let h = createHistory(orig);
    // Raise vanilla Mage Apprentice (index 4) from 2 to 3, then change an item
    const raised = { ...orig, skills: orig.skills.map((s: { id: number; level: number }) => (s.id === 3166875476 ? { ...s, level: 3 } : s)) };
    h = recordHistory(h, raised, describeChange(h.present, raised));
    const itemChanged = { ...h.present, main: h.present.main.map((e: ItemRow) => (e.slot === 0 ? { ...e, count: 121 } : e)) };
    h = recordHistory(h, itemChanged, describeChange(h.present, itemChanged));
    expect([h.present.skills[0], h.present.skills[3], h.present.skills[6]]).toEqual([
      { id: MOD_FIRST[0], level: MOD_FIRST[1] },
      { id: MOD_MIDDLE[0], level: MOD_MIDDLE[1] },
      { id: MOD_LAST[0], level: MOD_LAST[1] },
    ]);
    h = undoHistory(undoHistory(h));
    expect(h.present.skills).toEqual(orig.skills);
    expect(Buffer.compare(buildCharacter({ ...c, skills: h.present.skills, main: h.present.main }), bytes)).toBe(0);
    h = redoHistory(h);
    expect([h.present.skills[0], h.present.skills[3], h.present.skills[6]]).toEqual([
      { id: MOD_FIRST[0], level: MOD_FIRST[1] },
      { id: MOD_MIDDLE[0], level: MOD_MIDDLE[1] },
      { id: MOD_LAST[0], level: MOD_LAST[1] },
    ]);
  });

  test("character without mod skills gives byte-for-byte identical output as before", () => {
    const bytes = exactBlock({ version: 5, skillList: VANILLA_SKILLS });
    const { character: c, unknownItems } = readCharacter(bytes, isItem, isSkill, wearable);
    expect(unknownItems).toBe(false);
    expect(characterMatches(bytes, 5, c)).toBe(true);
    expect(Buffer.compare(buildCharacter(c), bytes)).toBe(0);
  });

  test("revision 4 edits write level at the end of the shorter head, including with no skills", () => {
    for (const skillList of [[], VANILLA_SKILLS, MIXED_SKILLS]) {
      const bytes = exactBlock({ version: 4, xp: 0, skillList });
      const { character: c } = readCharacter(bytes, isItem, isSkill, wearable, 4);
      expect(c.level).toBe(25);
      expect(characterMatches(bytes, 4, c)).toBe(true);
      const expected = Buffer.from(bytes);
      expected.writeUInt32LE(26, 0x39);
      expect(buildCharacter({ ...c, level: 26 })).toEqual(expected);
    }
  });

  test("unknown items and unknown skills together stays read-only (unknownItems: true) and keeps mod skills intact", () => {
    const bytes = exactBlock({
      skillList: MIXED_SKILLS,
      main: [
        { slot: 0, itemId: I.diamond, count: 120 },
        { slot: 9, itemId: UNKNOWN_ITEM, count: 12 },
      ],
    });
    const r = readCharacter(bytes, isItem, isSkill, wearable);
    expect(r.unknownItems).toBe(true);
    expect(r.character.skills).toEqual(MIXED_SKILLS.map(([id, level]) => ({ id, level })));
    expect(r.character.main.some((e: ItemRow) => e.itemId === UNKNOWN_ITEM)).toBe(true);
    expect(Buffer.compare(buildCharacter(r.character), bytes)).toBe(0);
  });

  test("an unknown worn item after known gear cannot disappear into the bytes before the bag", () => {
    const exact = readExactCharacter(exactBlock({ skillList: MIXED_SKILLS }), 5);
    exact.equipment[15].itemId = UNKNOWN_ITEM;
    const bytes = writeExactCharacter(exact);
    const r = readCharacter(bytes, isItem, isSkill, wearable);
    expect(r.unknownItems).toBe(true);
    expect(r.character.equipment.at(-1).itemId).toBe(UNKNOWN_ITEM);
  });

  test("taking off gear preserves references and page counts even when the last piece comes off", () => {
    for (const skillList of [VANILLA_SKILLS, MIXED_SKILLS]) {
      const original = readExactCharacter(exactBlock({ skillList }), 5);
      for (const references of [original.references, Array(4).fill(null)]) {
        const bytes = writeExactCharacter({ ...original, references });
        const c = parseCharacter(bytes, isItem, isSkill, wearable);
        const after = buildCharacter({ ...c, equipment: skillList === MIXED_SKILLS ? [] : c.equipment.slice(1) });
        const saved = readExactCharacter(after, 5);
        expect(saved.references).toEqual(references);
        expect(saved.mainPages).toBe(5);
        const back = parseCharacter(after, isItem, isSkill, wearable);
        expect(back.skills).toEqual(c.skills);
        expect(characterMatches(after, 5, back)).toBe(true);
      }
    }
  });

  test("an amount edit preserves unsorted bag rows and the saved indices that refer to them", () => {
    for (const skillList of [VANILLA_SKILLS, MIXED_SKILLS]) {
      const bytes = exactBlock({
        skillList,
        main: [{ slot: 5, itemId: I.diamond, count: 1 }, { slot: 0, itemId: I.iron, count: 1 }],
        extra: [{ slot: 3, itemId: I.scraps, count: 2 }, { slot: 1, itemId: I.mana, count: 1 }],
      });
      const { character: c, unknownItems } = readCharacter(bytes, isItem, isSkill, wearable);
      expect(unknownItems).toBe(false);
      expect(characterMatches(bytes, 5, c)).toBe(true);
      const edited = replaceSlots(c, [["main:5", { ...c.main[0], count: 2 }]]);
      const expected = Buffer.from(bytes);
      expected.writeUInt16LE(2, c._invStart + 5);
      expect(buildCharacter(edited)).toEqual(expected);
    }
  });

  test("garbage skill lists are refused with the same error", () => {
    const base = exactBlock({ skillList: MIXED_SKILLS });
    const err = "Lista de habilidades não reconhecida";

    // Truncated before skill header
    expect(() => readCharacter(base.subarray(0, 0x40), isItem, isSkill, wearable)).toThrow(err);

    // Count past block end
    const hugeCount = Buffer.from(base);
    hugeCount.writeUInt32LE(0x12345678, 0x42);
    expect(() => readCharacter(hugeCount, isItem, isSkill, wearable)).toThrow(err);

    // Count > 256 (engine knownSkillNodes[256] cap)
    const tooManySkills: [number, number][] = Array.from({ length: 257 }, (_, i) => [0x7f100000 + i + 1, 1]);
    expect(() => readCharacter(exactBlock({ skillList: tooManySkills }), isItem, isSkill, wearable)).toThrow(err);

    // Skill id 0
    const zeroId = exactBlock({ skillList: [[0, 1], ...VANILLA_SKILLS] });
    expect(() => readCharacter(zeroId, isItem, isSkill, wearable)).toThrow(err);

    // Duplicate skill id
    const dupId = exactBlock({ skillList: [MOD_FIRST, ...VANILLA_SKILLS, MOD_FIRST] });
    expect(() => readCharacter(dupId, isItem, isSkill, wearable)).toThrow(err);

    // Level byte outside 0..7 (the 3-bit range the game writes)
    for (const badLevel of [8, 42, 255]) {
      const badLv = exactBlock({ skillList: [[0x7f110001, badLevel], ...VANILLA_SKILLS] });
      expect(() => readCharacter(badLv, isItem, isSkill, wearable)).toThrow(err);
    }

    // Wrong offset / extra bytes between skills and buffs (e.g. count lowered by 1 so trailing skill bytes leak into mid)
    const wrongCount = Buffer.from(base);
    wrongCount.writeUInt32LE(MIXED_SKILLS.length - 1, 0x42);
    expect(() => readCharacter(wrongCount, isItem, isSkill, wearable)).toThrow(err);

    // Extra padding between skills and buffs breaks the exact buff walk to the equipment mask
    const skillsEnd = 0x46 + MIXED_SKILLS.length * 5;
    const shifted = Buffer.concat([base.subarray(0, skillsEnd), Buffer.from([1, 2, 3, 4]), base.subarray(skillsEnd)]);
    expect(() => readCharacter(shifted, isItem, isSkill, wearable)).toThrow(err);

    // A revision 4 layout passed off as revision 5 shifts the skill header by 1 byte.
    const rev4Prefix = Buffer.concat([Buffer.alloc(0x39), base.subarray(0x3a, 0x46 + MIXED_SKILLS.length * 5 + 4)]);
    const rev4 = writeExactCharacter({
      ...readExactCharacter(base, 5),
      version: 4,
      _prefix: rev4Prefix,
    });
    expect(() => readCharacter(rev4, isItem, isSkill, wearable)).toThrow(err);

    // Unknown revision (version 7) fails exact byte-for-byte check before editing
    const parsed = parseCharacter(base, isItem, isSkill, wearable);
    expect(characterMatches(base, 7, parsed)).toBe(false);
    // Trailing garbage byte fails exact byte-for-byte check
    const trailing = Buffer.concat([base, Buffer.from([0xaa])]);
    expect(characterMatches(trailing, 5, parseCharacter(trailing, isItem, isSkill, wearable))).toBe(false);
  });

  test("checkTree ignores mod skills for orphan checks while still guarding vanilla skills and point budgets", () => {
    const model = {
      path: "/x/character0.ksd",
      level: 25,
      knowledge: [],
      skills: MIXED_SKILLS.map(([id, level]) => ({ id, level })),
    };
    const vanillaOnly = VANILLA_SKILLS.map(([id, level]) => ({ id, level }));
    expect(pointsUsed(model.skills)).toBe(pointsUsed(vanillaOnly));
    expect(checkTree(model).problems).toEqual([]);

    // Adding a disconnected vanilla skill is still caught even when mod skills are present, and mod skills are not listed as orphans
    const disconnectedVanilla = Object.keys(skills.nodes)
      .map(Number)
      .find((id) => (skills.nodes as Record<string, { type: string }>)[id].type !== "Root"
        && !VANILLA_SKILLS.some(([v]) => v === id)
        && checkTree({ ...model, skills: [...vanillaOnly, { id, level: 1 }] }).problems.length > 0)!;
    const withOrphan = { ...model, skills: [...model.skills, { id: disconnectedVanilla, level: 1 }] };
    const checked = checkTree(withOrphan);
    expect(checked.problems).toHaveLength(1);
    expect(checked.problems[0]).not.toContain(String(MOD_FIRST[0]));
    expect(checked.problems[0]).not.toContain(String(MOD_MIDDLE[0]));
    expect(checked.problems[0]).not.toContain(String(MOD_LAST[0]));

    // Vanilla points alone exceeding the character's total is still caught
    expect(checkTree({ ...model, level: 2 }).problems.length).toBe(1);
  });
});
