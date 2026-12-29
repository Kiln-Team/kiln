// Characters with learned mod skills (ids outside data/skills.json): open cleanly, every tab works, mod skills show
// in one quiet read-only group on the Skills tab and stay byte-identical (same id, level byte, position) through edits,
// undo/redo and Save. Unknown items + mod skills stays read-only; a garbage skill list is still refused.
import { expect, test, type Page } from "@playwright/test";

const MOD_FIRST: [number, number] = [0x7f110001, 1];
const MOD_MIDDLE: [number, number] = [0x9a220002, 3];
const MOD_LAST: [number, number] = [0xf0330003, 2];

type W = Window & {
  editorSession: any;
  editorCommands: any;
  __kilnMockEditor: {
    save: (f: string) => number[];
    setSave: (f: string, bytes: number[]) => Promise<void>;
  };
};

async function open(page: Page, deck = false) {
  await page.goto(deck ? "/?ui=deck#/deck/editor" : "/#/editor");
  await expect(page.locator(deck ? ".dke-name" : ".k-page-title")).toContainText("Aldric", { timeout: 15000 });
  await page.evaluate(async () => {
    const session = "/src/editor/kiln/session.js", commands = "/src/api/commands.ts";
    Object.assign(window, { editorSession: await import(session), editorCommands: await import(commands) });
  });
}

/** Replaces `targetFile`'s player_character skill list (rebuilt from `sourceFile`) using the real SV2C codec in the page,
 *  then refreshes the save list and opens `targetFile`. Returns the raw player_character bytes before any UI edit. */
async function installModifiedSkills(
  page: Page,
  sourceFile: string,
  targetFile: string,
  mode: "threeModSkills" | "legacyKnown" | "garbageLevel" | "garbageCount" | "zeroId" | "dupId" | "shiftedBuffs",
): Promise<{ path: string; payload: number[]; skillCount: number }> {
  return page.evaluate(async ({ sourceFile, targetFile, mode, modFirst, modMiddle, modLast }) => {
    const load = (p: string) => import(/* @vite-ignore */ p);
    const [sv2c, exact] = await Promise.all([
      load("/src/editor/shared/sv2c-web.mjs"),
      load("/src/editor/shared/character-exact.mjs"),
    ]);
    await sv2c.init();
    const w = window as unknown as W;
    const raw = new Uint8Array(w.__kilnMockEditor.save(sourceFile));
    const save = await sv2c.parse(raw, () => { throw new Error("compressed"); }, ["character_data", "player_character", "player_knowledge"]);
    const pc = save.blocks.find((b: { name: string }) => b.name === "player_character");
    const orig = new Uint8Array(pc.payload);
    const dv = new DataView(orig.buffer, orig.byteOffset, orig.byteLength);
    const oldCount = dv.getUint32(0x42, true);
    const oldSkills: [number, number][] = [];
    for (let i = 0; i < oldCount; i++) {
      oldSkills.push([dv.getUint32(0x46 + 5 * i, true), orig[0x46 + 5 * i + 4]]);
    }
    const oldEnd = 0x46 + 5 * oldCount;

    let nextPayload: Uint8Array;
    let skillCount = oldCount;
    if (mode === "threeModSkills") {
      const mid = Math.floor(oldSkills.length / 2);
      const nextSkills: [number, number][] = [
        modFirst,
        ...oldSkills.slice(0, mid),
        modMiddle,
        ...oldSkills.slice(mid),
        modLast,
      ];
      skillCount = nextSkills.length;
      const head = orig.subarray(0, 0x42);
      const rest = orig.subarray(oldEnd);
      nextPayload = new Uint8Array(head.length + 4 + 5 * nextSkills.length + rest.length);
      nextPayload.set(head, 0);
      const out = new DataView(nextPayload.buffer);
      out.setUint32(0x42, nextSkills.length, true);
      nextSkills.forEach(([id, lv], i) => {
        out.setUint32(0x46 + 5 * i, id >>> 0, true);
        nextPayload[0x46 + 5 * i + 4] = lv;
      });
      nextPayload.set(rest, 0x46 + 5 * nextSkills.length);
      // Sanity: exact codec agrees on the synthetic fixture before the UI ever touches it
      exact.readExactCharacter(nextPayload, pc.head.readUInt32LE(10));
    } else if (mode === "legacyKnown" || mode === "garbageLevel" || mode === "zeroId" || mode === "dupId") {
      const nextSkills: [number, number][] = mode === "legacyKnown"
        ? Array.from({ length: 257 }, (): [number, number] => [oldSkills[0][0], 255])
        : mode === "garbageLevel"
        ? [[0x7f110001, 42], ...oldSkills]
        : mode === "zeroId"
        ? [[0, 1], ...oldSkills]
        : [modFirst, ...oldSkills, modFirst];
      skillCount = nextSkills.length;
      const head = orig.subarray(0, 0x42);
      const rest = orig.subarray(oldEnd);
      nextPayload = new Uint8Array(head.length + 4 + 5 * nextSkills.length + rest.length);
      nextPayload.set(head, 0);
      const out = new DataView(nextPayload.buffer);
      out.setUint32(0x42, nextSkills.length, true);
      nextSkills.forEach(([id, lv], i) => {
        out.setUint32(0x46 + 5 * i, id >>> 0, true);
        nextPayload[0x46 + 5 * i + 4] = lv;
      });
      nextPayload.set(rest, 0x46 + 5 * nextSkills.length);
    } else if (mode === "shiftedBuffs") {
      const nextSkills: [number, number][] = [modFirst, ...oldSkills];
      skillCount = nextSkills.length;
      const head = orig.subarray(0, 0x42);
      const rest = orig.subarray(oldEnd);
      nextPayload = new Uint8Array(head.length + 4 + 5 * nextSkills.length + 4 + rest.length);
      nextPayload.set(head, 0);
      const out = new DataView(nextPayload.buffer);
      out.setUint32(0x42, nextSkills.length, true);
      nextSkills.forEach(([id, lv], i) => {
        out.setUint32(0x46 + 5 * i, id >>> 0, true);
        nextPayload[0x46 + 5 * i + 4] = lv;
      });
      nextPayload.set([1, 2, 3, 4], 0x46 + 5 * nextSkills.length);
      nextPayload.set(rest, 0x46 + 5 * nextSkills.length + 4);
    } else {
      nextPayload = new Uint8Array(orig);
      new DataView(nextPayload.buffer).setUint32(0x42, 0x12345678, true);
    }

    const blocks = save.blocks.map((b: any) => (b === pc ? { ...b, payload: nextPayload, changed: true } : b));
    const built = await sv2c.build({ header: save.header, blocks }, () => { throw new Error("compressed"); });
    await w.__kilnMockEditor.setSave(targetFile, Array.from(built));
    await w.editorSession.refreshSaves();
    const list = w.editorSession.useSession.getState().saves as { path: string; file: string }[];
    const path = list.find((s) => s.file === targetFile)!.path;
    await w.editorSession.openSave(path);
    return { path, payload: Array.from(nextPayload), skillCount };
  }, { sourceFile, targetFile, mode, modFirst: MOD_FIRST, modMiddle: MOD_MIDDLE, modLast: MOD_LAST });
}

async function readPlayerCharacterPayload(page: Page, file: string): Promise<number[]> {
  return page.evaluate(async (file) => {
    const sv2c = await import(/* @vite-ignore */ "/src/editor/shared/sv2c-web.mjs");
    await sv2c.init();
    const raw = new Uint8Array((window as unknown as W).__kilnMockEditor.save(file));
    const save = await sv2c.parse(raw, () => { throw new Error("compressed"); }, ["player_character"]);
    const pc = save.blocks.find((b: { name: string }) => b.name === "player_character");
    return Array.from(new Uint8Array(pc.payload));
  }, file);
}

for (const deck of [false, true]) {
  test(`${deck ? "Deck" : "desktop"}: character with three mod skills opens, edits an item, saves with exact skill bytes`, async ({ page }) => {
    await open(page, deck);
    const { payload: before, skillCount } = await installModifiedSkills(page, "character0.ksd", "character0.ksd", "threeModSkills");
    const say = page.locator(deck ? '[data-testid="deck-editor-say"]' : ".ke .k-page-sub");
    await expect(say).toContainText("Level 25");
    await expect(say).not.toContainText("only be read");

    // With no known names, show the count alone, never a list of IDs.
    if (deck) await page.locator('[data-deck-id="ed-tab-skills"]').click();
    else await page.getByRole("tab", { name: "Skills", exact: true }).click();
    await expect(page.locator(".ke-tree-warn")).toHaveCount(0);
    const modBox = page.getByTestId("mod-skills");
    await expect(modBox).toContainText("Skills from mods: 3");
    await expect(modBox).toContainText("The points shown exclude their costs");
    await expect(modBox).not.toContainText("0x");
    await expect(modBox.locator("button, input, select, ul, details")).toHaveCount(0);

    // Other tabs work as before
    if (deck) await page.locator('[data-deck-id="ed-tab-char"]').click();
    else await page.getByRole("tab", { name: "Equipment", exact: true }).click();
    await expect(page.locator(".ke-gear")).toContainText("Brazen Bull Helmet");
    await page.locator('.ke-facts [aria-label="−1"]').first().click();
    await expect(say).toContainText("Overspending resets all skills on load");
    await page.locator(deck ? '[data-deck-id="ed-undo"]' : '[data-testid="editor-undo"]').click();
    await expect(say).toContainText("Level 25");

    if (deck) await page.locator('[data-deck-id="ed-tab-inv"]').click();
    else await page.getByRole("tab", { name: "Backpack", exact: true }).click();

    // Change one item, undo, redo, then Save
    await page.locator('[data-deck-id="slot-main:0"]').click();
    await page.locator('.ke-insp [aria-label="+1"]').first().click();
    await expect(page.locator('[data-deck-id="slot-main:0"]')).toContainText("121");
    await page.locator(deck ? '[data-deck-id="ed-undo"]' : '[data-testid="editor-undo"]').click();
    await expect(page.locator('[data-deck-id="slot-main:0"]')).toContainText("120");
    await page.locator(deck ? '[data-deck-id="ed-redo"]' : '[data-testid="editor-redo"]').click();
    await expect(page.locator('[data-deck-id="slot-main:0"]')).toContainText("121");

    const saveBtn = page.locator(deck ? '[data-deck-id="ed-save"]' : '.ke .k-page-actions button[title="Ctrl+S"]');
    await expect(saveBtn).toBeEnabled();
    await saveBtn.click();
    await expect(say).not.toContainText("Not saved");
    await expect(say).toContainText("Level 25");

    // Read written player_character bytes back: skill bytes identical, only Diamond count changed (120 -> 121)
    const after = await readPlayerCharacterPayload(page, "character0.ksd");
    expect(after.length).toBe(before.length);
    const skillsEnd = 0x46 + skillCount * 5;
    expect(after.slice(0x42, skillsEnd)).toEqual(before.slice(0x42, skillsEnd));
    const diffs = before.map((b, i) => (b !== after[i] ? i : -1)).filter((i) => i >= 0);
    expect(diffs).toHaveLength(1);
    expect(before[diffs[0]]).toBe(120);
    expect(after[diffs[0]]).toBe(121);
  });
}

test("vanilla skill edits on a character with mod skills save cleanly and preserve mod skills in place", async ({ page }) => {
  await open(page);
  const { payload: before, skillCount } = await installModifiedSkills(page, "character0.ksd", "character0.ksd", "threeModSkills");
  await page.getByRole("tab", { name: "Skills", exact: true }).click();
  const apprentice = page.getByRole("group", { name: "Skill tree", exact: true }).getByRole("button", { name: /^Mage Apprentice/ });
  await apprentice.focus();
  await page.keyboard.press("Enter");
  await expect(apprentice).toHaveAccessibleName(/Mage Apprentice.*3.*3/);
  await page.getByRole("tab", { name: "Backpack", exact: true }).click();
  await expect(page.locator(".ke .k-page-sub")).toContainText("Overspending resets all skills on load");
  await page.getByRole("button", { name: "Save", exact: true }).click();
  await expect(page.locator(".ke .k-page-sub")).toContainText("Level 25");

  const after = await readPlayerCharacterPayload(page, "character0.ksd");
  expect(after.length).toBe(before.length);
  expect(after[0x46 + 5 * 4 + 4]).toBe(3);
  // First, middle (index 3) and last (index skillCount - 1) mod skill 5-byte slices are untouched
  for (const idx of [0, 3, skillCount - 1]) {
    const off = 0x46 + 5 * idx;
    expect(after.slice(off, off + 5)).toEqual(before.slice(off, off + 5));
  }
});

test("the writer rejects even an in-place change to an original mod skill", async ({ page }) => {
  await open(page);
  const { path, payload } = await installModifiedSkills(page, "character0.ksd", "character0.ksd", "threeModSkills");
  const error = await page.evaluate(async (path) => {
    const platform = "/src/editor/src/platform.js";
    const { api } = await import(platform);
    const model = await api.openSave(path);
    model.skills[0].level++;
    try { await api.writeSave(path, model); } catch (e) { return (e as Error).message; }
    return null;
  }, path);
  expect(error).toBe("Invalid skill");
  expect(await readPlayerCharacterPayload(page, "character0.ksd")).toEqual(payload);
});

test("unknown items and mod skills together stays read-only while still showing the mod skills", async ({ page }) => {
  await open(page);
  await installModifiedSkills(page, "character2.ksd", "character2.ksd", "threeModSkills");
  await expect(page.locator(".k-page-title")).toContainText("Mordred");
  await expect(page.locator(".ke .k-page-sub")).toContainText("This save can only be read: Save is off.");
  await expect(page.getByText("Items Kiln does not know yet in this save")).toBeVisible();
  await expect(page.getByRole("button", { name: "Save", exact: true })).toBeDisabled();
  await page.getByRole("tab", { name: "Skills", exact: true }).click();
  await expect(page.locator(".ke-tree-warn")).toContainText("Read-only: Items Kiln does not know yet in this save");
  await expect(page.locator(".ke-tree-warn")).not.toContainText("no link");
  await expect(page.getByTestId("mod-skills")).toContainText("Skills from mods: 3");
});

test("a mod skill name shows only when the launcher knows it from extracted names", async ({ page }) => {
  await page.route("**/assets-local/editor/names/names.json*", (route) => route.fulfill({
    json: { format: 1, languages: { "en-us": { items: {}, skills: { [MOD_MIDDLE[0]]: "Spellblade Surge" }, knowledge: {} } } },
  }));
  await open(page);
  await installModifiedSkills(page, "character0.ksd", "character0.ksd", "threeModSkills");
  await page.getByRole("tab", { name: "Skills", exact: true }).click();
  const modBox = page.getByTestId("mod-skills");
  await expect(modBox).toContainText("Skills from mods: 3");
  await expect(modBox).not.toContainText("0x");
  await expect(modBox.locator(".ke-tree-mods-list li")).toHaveText(["Spellblade Surge level 3"]);
});

test("a garbage skill list is still refused with the same message", async ({ page }) => {
  await open(page);
  for (const mode of ["garbageLevel", "garbageCount", "zeroId", "dupId", "shiftedBuffs"] as const) {
    await installModifiedSkills(page, "character0.ksd", "character3.ksd", mode);
    await expect(page.locator(".ke .k-page-sub")).toContainText("This save could not be parsed for editing.");
    await expect(page.getByText("The editor does not know this save's skill list")).toBeVisible();
    await expect(page.getByRole("tab")).toHaveCount(0);
  }
});

for (const legacy of [false, true]) test(`known skills (${legacy ? "repeated, high levels" : "ordinary"}) still allow an item edit with identical skill bytes`, async ({ page }) => {
  await open(page);
  if (legacy) await installModifiedSkills(page, "character0.ksd", "character0.ksd", "legacyKnown");
  const before = await readPlayerCharacterPayload(page, "character0.ksd");
  await page.getByRole("tab", { name: "Skills", exact: true }).click();
  await expect(page.getByTestId("mod-skills")).toHaveCount(0);
  await page.getByRole("tab", { name: "Backpack", exact: true }).click();
  await page.locator('[data-deck-id="slot-main:0"]').click();
  await page.locator('.ke-insp [aria-label="+1"]').first().click();
  await page.getByRole("button", { name: "Save", exact: true }).click();
  await expect(page.locator(".ke .k-page-sub")).toContainText("Level 25");
  const after = await readPlayerCharacterPayload(page, "character0.ksd");
  expect(after.length).toBe(before.length);
  const diffs = before.map((b, i) => (b !== after[i] ? i : -1)).filter((i) => i >= 0);
  expect(diffs).toHaveLength(1);
  expect(before[diffs[0]]).toBe(120);
  expect(after[diffs[0]]).toBe(121);
});
