# SPDX-License-Identifier: MIT
"""shader_places.py: what it says about shaders that keep a material's place whole, and about ones that don't. No game files: the
shaders are written here.

    python3 -m unittest discover -s tools/kfc/tests -p test_shader_places.py
"""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import shader_places as P  # noqa: E402
from kfc.spirv import MAGIC  # noqa: E402

UINT, FLOAT, BOOL, TABLE, TABLES, TABLE_P, DRAW, DRAWS, DRAWS_P, ONE_P, IN_P, OUT_P, BLOCK, BLOCK_P = range(1, 15)
MATERIALS, DRAWN, TAKEN, GIVEN, LISTS, ZERO = 20, 21, 22, 23, 24, 25
NAMES = {(0, 0): "g_rfxMaterials", (0, 1): "g_meshDrawData", (0, 2): "g_textureFeedbackBuffer"}


class Code:
    """One shader: a table of materials (1), a buffer of draws with the place at +12 (2), the feedback counters (3), one input, one output."""

    def __init__(self):
        self.words, self.next, self.numbers = [MAGIC, 0x10600, 0, 1000, 0], 100, {}
        for op, *a in ((21, UINT, 32, 0), (22, FLOAT, 32), (20, BOOL), (30, DRAW, UINT, UINT, UINT, UINT), (30, TABLE, UINT),
                       (29, TABLES, TABLE), (29, DRAWS, DRAW), (32, TABLE_P, 12, TABLES), (32, DRAWS_P, 12, DRAWS), (32, ONE_P, 12, UINT),
                       (32, IN_P, 1, UINT), (32, OUT_P, 3, UINT), (29, BLOCK, UINT), (32, BLOCK_P, 12, BLOCK), (43, UINT, ZERO, 0),
                       (59, TABLE_P, MATERIALS, 12), (59, DRAWS_P, DRAWN, 12), (59, IN_P, TAKEN, 1), (59, OUT_P, GIVEN, 3), (59, BLOCK_P, LISTS, 12),
                       (71, MATERIALS, 34, 0), (71, MATERIALS, 33, 0), (71, DRAWN, 34, 0), (71, DRAWN, 33, 1), (71, LISTS, 34, 0), (71, LISTS, 33, 2),
                       (71, TAKEN, 30, 4), (71, GIVEN, 30, 4), *((72, DRAW, i, 35, i * 4) for i in range(4))):
            self.op(op, *a)

    def op(self, op, *a):
        self.words += [(len(a) + 1) << 16 | op, *a]

    def make(self, op, *a, kind=UINT):
        self.next += 1
        self.op(op, kind, self.next, *a)
        return self.next

    def number(self, n):
        if n not in self.numbers:
            self.numbers[n] = self.make(43, n)
        return self.numbers[n]

    def drawn(self, member=3):
        return self.make(61, self.make(65, DRAWN, ZERO, self.number(member), kind=ONE_P))

    def taken(self):
        return self.make(61, TAKEN)

    def material(self, index):
        self.make(65, MATERIALS, index, ZERO, kind=ONE_P)
        return self

    def count(self, index):
        self.make(65, LISTS, index, kind=ONE_P)
        return self

    def give(self, value):
        self.op(62, GIVEN, value)
        return self

    def code(self):
        return struct.pack(f"<{len(self.words)}I", *self.words)


def scan(*stages):
    """What is wrong with one pipeline of these shaders: {stage: Code}."""
    blob, p = b"", {"name": "Test", "pipelineLayoutIndex": 0}
    for name, code in dict(*stages).items():
        p[name] = {"variants": [{"strippedCode": {"range": {"start": len(blob), "count": len(code.code())}}}]}
        blob += code.code()
    box = {"rasterPipelines": [p], "computePipelines": [], "pipelineLayouts": [{"descriptorSetLayoutIndices": [0]}],
           "descriptorSetLayouts": [{"bindings": [{"debugName": NAMES[0, i]} for i in range(3)]}]}
    text, bad = P.scan([("test.gpc", box, blob)])
    return "\n".join(text), [b for b in bad if "no shader indexes" not in b]


class ShaderPlaces(unittest.TestCase):
    def one(self, change, count=False):
        c = Code()
        index = change(c)
        return scan({"vsShaderCode": c.count(index) if count else c.material(index)})

    def test_a_whole_place_and_one_of_16_bits_are_enough(self):
        text, bad = self.one(lambda c: c.drawn())
        self.assertFalse(bad)
        self.assertIn("32 bits of buffer g_meshDrawData +0xc", text)
        for change in (lambda c: c.make(199, c.drawn(), c.number(0xFFFF)), lambda c: c.make(194, c.drawn(), c.number(16)),
                       lambda c: c.make(203, c.drawn(), c.number(4), c.number(16)),
                       lambda c: c.make(199, c.make(197, c.drawn(), c.make(196, c.drawn(0), c.number(16))), c.number(0xFFFF))):
            text, bad = self.one(change)
            self.assertFalse(bad)
            self.assertIn("16 bits of buffer g_meshDrawData +0xc", text)

    def test_fewer_bits_are_seen(self):
        for bits, change in ((12, lambda c: c.make(199, c.drawn(), c.number(0xFFF))), (12, lambda c: c.make(199, c.number(0xFFF), c.drawn())),
                             (12, lambda c: c.make(194, c.drawn(), c.number(20))), (13, lambda c: c.make(203, c.drawn(), ZERO, c.number(13))),
                             (12, lambda c: c.make(137, c.drawn(), c.number(4096))), (15, lambda c: c.make(199, c.make(124, c.drawn()), c.number(0x7FFF)))):
            bad = self.one(change)[1]
            self.assertEqual(len(bad), 1, bad)
            self.assertIn(f"only {bits} bits of g_meshDrawData +0xc", bad[0])

    def test_a_bound_and_an_unknown_source_are_seen(self):
        def bounded(c):
            place = c.drawn()
            c.make(176, place, c.number(4096), kind=BOOL)
            return place
        self.assertIn("compared with 4096", self.one(bounded)[1][0])
        self.assertIn("comes from worked out", self.one(lambda c: c.make(109, c.make(112, c.drawn(), kind=FLOAT)))[1][0])
        self.assertIn("comes from unknown", self.one(lambda c: c.make(5000, c.drawn()))[1][0])

    def test_it_follows_the_place_into_the_shader_before(self):
        for cut, bad_bits in ((None, None), (0xFFFF, None), (0xFFF, 12)):
            before, after = Code(), Code()
            place = before.drawn()
            before.give(place if cut is None else before.make(199, place, before.number(cut)))
            text, bad = scan({"vsShaderCode": before, "fsShaderCode": after.material(after.taken())})
            self.assertIn("of buffer g_meshDrawData +0xc", text)
            self.assertEqual([f"only {bad_bits} bits" in b for b in bad], [True] if bad_bits else [])
        alone = Code()
        self.assertIn("which nothing fills", scan({"fsShaderCode": alone.material(alone.taken())})[1][0])

    def test_a_place_handed_on_in_fewer_bits_is_seen(self):
        reader = Code()
        reader.material(reader.drawn())
        for bits, mask in ((None, 0xFFFF), (8, 0xFF)):
            writer = Code()
            at = writer.make(65, DRAWN, ZERO, writer.number(0), kind=ONE_P)
            writer.op(62, at, writer.make(199, writer.drawn(), writer.number(mask)))
            bad = scan({"vsShaderCode": reader, "msShaderCode": writer})[1]
            self.assertEqual([f"only {bits} bits of g_meshDrawData +0xc are written to" in b for b in bad], [True] if bits else [])

    def test_a_list_needs_18_bits_and_has_a_level_added(self):
        def index(c, mask=None):
            value = c.drawn()
            level = c.make(109, c.make(112, c.drawn(1), kind=FLOAT))
            return c.make(128, value if mask is None else c.make(199, value, c.number(mask)), level)
        self.assertFalse(self.one(index, count=True)[1])
        self.assertFalse(self.one(lambda c: index(c, 0x3FFFF), count=True)[1])
        self.assertIn("only 17 bits", self.one(lambda c: index(c, 0x1FFFF), count=True)[1][0])
        self.assertIn("no place in an index", self.one(lambda c: c.make(109, c.make(112, c.drawn(), kind=FLOAT)), count=True)[1][0])


if __name__ == "__main__":
    unittest.main()
