// Which layer of the Deck UI has the controller (src/deck/layers.ts).
import { expect, test } from "bun:test";
import { placed, type Layer } from "../src/deck/layers";

const layer = (id: number, modal: boolean): Layer => ({ id, el: { current: null }, actions: [], modal, memo: null });
const stack = (...layers: [number, boolean][]) => layers.reduce<Layer[]>((s, [id, modal]) => placed(s, layer(id, modal)), []).map((l) => l.id);

test("a dialog opens on top, and so does a screen while none is open", () => {
  expect(stack([1, false], [2, true], [3, true])).toEqual([1, 2, 3]);
  expect(stack([1, false], [2, false])).toEqual([1, 2]);
});

test("a screen that comes after a dialog goes under it", () => {
  expect(stack([1, true], [2, false])).toEqual([2, 1]);
  expect(stack([1, false], [2, true], [3, true], [4, false])).toEqual([1, 4, 2, 3]);
});
