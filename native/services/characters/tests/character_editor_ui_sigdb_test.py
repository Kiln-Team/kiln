#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Static anchors of character editor native tabs and draft preview (sigdb/symbols/client.d/character-editor-ui.json).

    python3 -I native/services/characters/tests/character_editor_ui_sigdb_test.py [--client <exe> ...]

Offline (always): verifies fragment parsing, feature qualification builds, constant agreements, and pin coverage.
With archived client exes (KILN_GAME_EXES or --client, read-only): verifies every
symbol resolves uniquely at its pinned RVA on clients 27054636..27410447 (and features are off on 26430625), checks
instruction boundaries and layout constants around the mid-hook taps, and
verifies byte mutations disable ui.character_editor.native and ui.character_editor.preview. For ui.character_editor.open:
the barber's dialogue picks the screen Kiln asks for, the HUD menu draws the barber page for that screen only, and Kiln's
place in the UI frame lies where the UiApp pointer is set.
"""
import argparse
import os
import copy
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
import unittest

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools" / "sigport"))

FRAGMENT = "character-editor-ui.json"
BIN = Path(os.environ.get("KILN_GAME_EXES") or Path.home() / "kiln-runner/game-exes/sfi-binaries")
SHA = {
    26430625: "5d9ef2f140b8ed49e30dbee655841b89d08baec20f799a1817e171a18a850c77",
    27054636: "9dc2f50dbc4e1734e75bdfc1f76cba141e5013529fa2b6b3f1af04398470253c",
    27063612: "20f1d447dffba3f027295ce8923296305b3ca7cd3db7e582c6030b958c306e9d",
    27093864: "12360f808cd3116e4169269e7f8ffd012cdb37ed38956c8dbfebf3bc0bb4bc33",
    27234833: "598f0973a2bc5752f0e9ce1f70a5fccbe1387f9b9a0a19100b8aa80dabdf21d6",
    27410447: "189a2b130a91ebcd87a5735c48e54ec6f6e29f8c91db6d49c3fece672add8478",
}
NEW_CLIENTS = [27054636, 27063612, 27093864, 27234833, 27410447]
FEATURES = {
    "ui.character_editor.controller": NEW_CLIENTS,
    "ui.character_editor.native": NEW_CLIENTS,
    "ui.character_editor.preview": NEW_CLIENTS,
    "ui.character_editor.open": NEW_CLIENTS,
    "ui.character_editor.presets": NEW_CLIENTS,
}

PINNED = {
    26430625: {
        "ui/ScrollNavigation": 0xa498b0,
        "ui/RegisterNavigationNode": 0xa41fb0,
        "ui/FrameFocused": 0xa4d2d0,
        "ui/FrameMousePos": 0x11b2f70,
        "ui/FrameHovered": 0xa4dca0,
        "ui/DrawNine": 0xa487e0,
        "ui/GridLayout": 0xa3cc80,
        "ui/FillRect": 0xa47740,
        "ui/DrawImage": 0xa475b0,
        "ui/ClickTest": 0xa471b0,
        "save/ResolveCharacterSlot": 0xe16380,
        "preview/HairGradientTap": 0x244d14,
    },
    27054636: {
        "ui/ScrollNavigation": 0xa4ff70,
        "ui/RegisterNavigationNode": 0xa48600,
        "ui/FrameFocused": 0xa53990,
        "ui/FrameAction": 0xdbfb60,
        "ui/FrameMousePos": 0x11e1910,
        "ui/FrameHovered": 0xa54360,
        "ui/DrawNine": 0xa4eea0,
        "ui/GridLayout": 0xa432d0,
        "ui/FillRect": 0xa4de00,
        "ui/DrawImage": 0xa4dc70,
        "ui/ClickTest": 0xa4d870,
        "save/CancelNewCharacter": 0xdf8470,
        "save/ResolveCharacterSlot": 0xe34020,
        "ui/BarberAppearancePrefixRet": 0xbfb804,
        "ui/CharSelAppearancePrefixRet": 0x84e77a,
        "preview/HairGradientTap": 0x2471b4,
        "ui/CustomizationTabBarIconTap": 0xb926f9,
        "ui/CustomizationTabBarSizeTap": 0xb92649,
        "ui/CustomizationTabBarHeadingTap": 0xb92a06,
        "ui/CustomizationTilePictureTap": 0xb91dfd,
        "ui/CustomizationTileEndTap": 0xb92177,
        "ui/BarberChangedTap": 0xbfb2df,
    },
    27063612: {
        "ui/ScrollNavigation": 0xa4fee0,
        "ui/RegisterNavigationNode": 0xa48570,
        "ui/FrameFocused": 0xa53900,
        "ui/FrameAction": 0xdbfa50,
        "ui/FrameMousePos": 0x11e23f0,
        "ui/FrameHovered": 0xa542d0,
        "ui/DrawNine": 0xa4ee10,
        "ui/GridLayout": 0xa43240,
        "ui/FillRect": 0xa4dd70,
        "ui/DrawImage": 0xa4dbe0,
        "ui/ClickTest": 0xa4d7e0,
        "save/CancelNewCharacter": 0xdf8360,
        "save/ResolveCharacterSlot": 0xe33f10,
        "ui/BarberAppearancePrefixRet": 0xbfb7a4,
        "ui/CharSelAppearancePrefixRet": 0x84e72a,
        "preview/HairGradientTap": 0x2471b4,
        "ui/CustomizationTabBarIconTap": 0xb926a9,
        "ui/CustomizationTabBarSizeTap": 0xb925f9,
        "ui/CustomizationTabBarHeadingTap": 0xb929b6,
        "ui/CustomizationTilePictureTap": 0xb91dad,
        "ui/CustomizationTileEndTap": 0xb92127,
        "ui/BarberChangedTap": 0xbfb27f,
    },
    27093864: {
        "ui/ScrollNavigation": 0xa50430,
        "ui/RegisterNavigationNode": 0xa48ac0,
        "ui/FrameFocused": 0xa53e50,
        "ui/FrameAction": 0xdc00e0,
        "ui/FrameMousePos": 0x11e1970,
        "ui/FrameHovered": 0xa54820,
        "ui/DrawNine": 0xa4f360,
        "ui/GridLayout": 0xa43790,
        "ui/FillRect": 0xa4e2c0,
        "ui/DrawImage": 0xa4e130,
        "ui/ClickTest": 0xa4dd30,
        "save/CancelNewCharacter": 0xdf89f0,
        "save/ResolveCharacterSlot": 0xe345a0,
        "ui/BarberAppearancePrefixRet": 0xbfbd14,
        "ui/CharSelAppearancePrefixRet": 0x84e83a,
        "preview/HairGradientTap": 0x2472e4,
        "ui/CustomizationTabBarIconTap": 0xb92c09,
        "ui/CustomizationTabBarSizeTap": 0xb92b59,
        "ui/CustomizationTabBarHeadingTap": 0xb92f16,
        "ui/CustomizationTilePictureTap": 0xb9230d,
        "ui/CustomizationTileEndTap": 0xb92687,
        "ui/BarberChangedTap": 0xbfb7ef,
    },
    27234833: {
        "ui/ScrollNavigation": 0xa506a0,
        "ui/RegisterNavigationNode": 0xa48d30,
        "ui/FrameFocused": 0xa540c0,
        "ui/FrameAction": 0xdc0360,
        "ui/FrameMousePos": 0x11e1ea0,
        "ui/FrameHovered": 0xa54a90,
        "ui/DrawNine": 0xa4f5d0,
        "ui/GridLayout": 0xa43a00,
        "ui/FillRect": 0xa4e530,
        "ui/DrawImage": 0xa4e3a0,
        "ui/ClickTest": 0xa4dfa0,
        "save/CancelNewCharacter": 0xdf8cc0,
        "save/ResolveCharacterSlot": 0xe34890,
        "ui/BarberAppearancePrefixRet": 0xbfbf94,
        "ui/CharSelAppearancePrefixRet": 0x84ef0a,
        "preview/HairGradientTap": 0x2472e4,
        "ui/CustomizationTabBarIconTap": 0xb92e79,
        "ui/CustomizationTabBarSizeTap": 0xb92dc9,
        "ui/CustomizationTabBarHeadingTap": 0xb93186,
        "ui/CustomizationTilePictureTap": 0xb9257d,
        "ui/CustomizationTileEndTap": 0xb928f7,
        "ui/BarberChangedTap": 0xbfba6f,
    },
    27410447: {
        "ui/ScrollNavigation": 0xa50770,
        "ui/RegisterNavigationNode": 0xa48e00,
        "ui/FrameFocused": 0xa54190,
        "ui/FrameAction": 0xdc0430,
        "ui/FrameMousePos": 0x11e20f0,
        "ui/FrameHovered": 0xa54b60,
        "ui/DrawNine": 0xa4f6a0,
        "ui/GridLayout": 0xa43ad0,
        "ui/FillRect": 0xa4e600,
        "ui/DrawImage": 0xa4e470,
        "ui/ClickTest": 0xa4e070,
        "save/CancelNewCharacter": 0xdf8d90,
        "save/ResolveCharacterSlot": 0xe34960,
        "ui/BarberAppearancePrefixRet": 0xbfc064,
        "ui/CharSelAppearancePrefixRet": 0x84ef7a,
        "preview/HairGradientTap": 0x2472e4,
        "ui/CustomizationTabBarIconTap": 0xb92f49,
        "ui/CustomizationTabBarSizeTap": 0xb92e99,
        "ui/CustomizationTabBarHeadingTap": 0xb93256,
        "ui/CustomizationTilePictureTap": 0xb9264d,
        "ui/CustomizationTileEndTap": 0xb929c7,
        "ui/BarberChangedTap": 0xbfbb3f,
    },
}

EXPECTED_CONSTS = {
    "ui/customization_page.navigation_open": 0x84,
    "ui/customization_page.hint_count": 0x500,
    "ui/customization_page.hint_stride": 0x50,
    "ui/customization_page.next_tag": 0x2980,
    "ui/customization_page.hint_override": 0x38,
    "ui/customization_page.clock": 0x10,
    "ui/customization_page.time": 0x8,
    "ui/customization_page.heading_mode": 0xe8,
    "save/char_record.name": 0x10,
    "save/char_record.guid": 0x130,
    "save/char_record.setup": 0x168,
    "save/system.fallback_flag": 0x70250,
    "save/system.fallback_slot": 0x7024e,
    "ui/selection_preview.slot": 0x18,
    "ui/selection_preview.records": 0x2c,
    "ui/selection_previews.save_system": 0x140,
    "preview/update.gradients": 0x18,
    "ui/customization_page.current_tab": 0xc0,
    "ui/customization_page.tab_stride": 0xe50,
    "ui/customization_page.grid_resync": 0xb9,
    "ui/customization_page.camera_bundle": 0xd580,
    "ui/customization_page.cam_creation_head": 0x1c,
    "ui/customization_page.cam_barber_head": 0xe0,
    "ui/customization_page.cam_creation_eyes": 0xa8,
    "ui/customization_page.cam_barber_eyes": 0x16c,
    "ui/customization_page.cam_barber_body": 0xc4,
}

PROBES = {
    "@ui/ScrollNavigation.copy",
    "@ui/ScrollNavigation.spatial",
    "@ui/ScrollNavigation.end",
    "@ui/CustomizationPage.next",
    "@ui/CustomizationPage.nextLabel",
    "@ui/CustomizationOptionGrid.clock",
    "@ui/CustomizationTabBar.headingMode",
    "@save/BeginNewCharacter.resolve",
    "@save/CharacterRecord.fields",
    "@ui/CharSelPreviews.slot",
    "@ui/CharSelPreviews.save_system",
    "@ui/CustomizationPage.tabs",
    "@ui/CommitSelections.preset",
    "@ui/CustomizationOptionGrid.resync",
}


def fragment():
    return json.loads((ROOT / "sigdb/symbols/client.d" / FRAGMENT).read_text())


def changed(image, edits):
    raw = bytearray(image.img)
    for at, data in edits:
        raw[at:at + len(data)] = data
    out = copy.copy(image)
    out.img = bytes(raw)
    return out


class OfflineFragment(unittest.TestCase):
    def test_open_uses_the_current_ui_app(self):
        # The public screen snapshot comes from the end of the previous UI frame.
        self.assertLessEqual({"ui/ui.data", "ui/state.ui_state", "ui/state.play", "ui/play.hud_screen"},
                             set(fragment()["features"]["ui.character_editor.open"]["constants"]))

    def test_fragment_parses_and_qualifies(self):
        from sigdb_check import parse  # noqa: E402
        doc = fragment()
        self.assertEqual(doc["side"], "client")
        for name, d in doc["symbols"].items():
            for f in d["find"]:
                parse(f["pattern"])
        self.assertEqual(sorted(doc["features"]), sorted(FEATURES))
        for feat, want in FEATURES.items():
            q = doc["features"][feat]["qualification"]
            self.assertEqual((q["side"], q["level"]), ("client", "static"))
            self.assertEqual([b["steam_build"] for b in q["builds"]], want)
            for b in q["builds"]:
                self.assertEqual(b["exe_sha256"], SHA[b["steam_build"]])

    def test_pins_cover_declared_symbols(self):
        doc = fragment()
        declared_non_probe = (set(doc["symbols"]) - PROBES) | {"save/ResolveCharacterSlot"}
        for b in NEW_CLIENTS:
            self.assertEqual(set(PINNED[b]), declared_non_probe, b)


def subdoc(full_doc, frag_doc):
    """Collect only the symbols, recursive scopes, constants, and features needed by character-editor-ui.json."""
    symbols = {}
    pending = [*frag_doc["symbols"], "@menu/SelectCharacter.layout", "@menu/CharacterSelected.layout",
               "@menu/ResolveCharacterSlot.record"]
    for feat in frag_doc["features"].values():
        pending.extend(feat.get("symbols", []))
    while pending:
        name = pending.pop()
        if name in symbols:
            continue
        if name not in full_doc["symbols"]:
            hole = "{" + name + ":rel32}"
            pending.extend(
                n for n, d in full_doc["symbols"].items()
                if n not in symbols and any(hole in f["pattern"] for f in d.get("find", []))
            )
            continue
        sym = full_doc["symbols"][name]
        symbols[name] = sym
        for f in sym.get("find", []):
            if "scope" in f:
                pending.append(f["scope"]["symbol"])
    consts = {n: full_doc["constants"][n] for n in frag_doc["constants"] if n in full_doc.get("constants", {})}
    for name in ("menu/character.list_job", "menu/character.records", "menu/character.storage_stride", "menu/character.record_size"):
        consts[name] = full_doc["constants"][name]
    for feat in frag_doc["features"].values():
        for n in feat.get("constants", []):
            if n in full_doc.get("constants", {}):
                consts[n] = full_doc["constants"][n]
    feats = {n: full_doc["features"][n] for n in frag_doc["features"] if n in full_doc.get("features", {})}
    return {"symbols": symbols, "constants": consts, "features": feats}


def exe_cases(build, path):
    class Exe(unittest.TestCase):
        @classmethod
        def setUpClass(cls):
            from defs import Tree  # noqa: E402
            from peimg import Image  # noqa: E402
            from sigdb_check import Resolver  # noqa: E402
            with open(path, "rb") as stream:
                cls.sha = hashlib.file_digest(stream, "sha256").hexdigest()
            cls.Resolver = Resolver
            cls.image = Image(path)
            tree = Tree(ROOT / "sigdb/symbols/client.json")
            cls.problems = tree.problems
            cls.doc = subdoc(tree.doc, fragment())
            cls.symbols, cls.constants, cls.features = Resolver(cls.image, cls.doc).run()

        def test_build_and_pins(self):
            self.assertEqual(self.sha, SHA[build])
            self.assertFalse(self.problems, self.problems)
            pins = PINNED[build]
            doc = fragment()
            declared_non_probe = (set(doc["symbols"]) - PROBES) | {"save/ResolveCharacterSlot"}
            for name in sorted(declared_non_probe):
                with self.subTest(symbol=name):
                    r = self.symbols.get(name, {})
                    if name in pins:
                        self.assertTrue(r.get("ok"), r)
                        self.assertEqual(r["rva"], pins[name])
                    else:
                        self.assertFalse(r.get("ok"), r)
            for feat, builds in FEATURES.items():
                self.assertEqual(bool(self.features.get(feat)), build in builds, feat)
            if build in NEW_CLIENTS:
                size = self.constants["menu/character.record_size"]["value"]
                self.assertGreaterEqual(size, EXPECTED_CONSTS["save/char_record.setup"] + 44)
                self.assertEqual(self.constants["menu/character.storage_stride"]["value"], size * 16)
                self.assertGreater(self.constants["menu/character.records"]["value"], self.constants["menu/character.list_job"]["value"])
                for cname, cval in EXPECTED_CONSTS.items():
                    c = self.constants.get(cname, {})
                    self.assertTrue(c.get("ok"), (cname, c))
                    self.assertEqual(c["value"], cval, cname)
            print(f"RESOLVED client {build}: native={self.features.get('ui.character_editor.native')} "
                  f"preview={self.features.get('ui.character_editor.preview')}", flush=True)

        def test_optional_drawing_and_pointer(self):
            # All three are useful without the other two. None is required to open or interact with a tab.
            pins = PINNED[build]
            nine = pins["ui/DrawNine"]
            self.assertEqual(self.image.img[nine + 0x31:nine + 0x3a], bytes.fromhex("4c8b442460 4c8d4b10"))
            pointer = pins["ui/FrameMousePos"]
            self.assertEqual(self.image.img[pointer + 49:pointer + 59], bytes.fromhex("f30f1102 f30f114a04 c3"))
            edits = [(nine + 0x39, b"\x14"), (pointer, b"\x90"), (pins["ui/FrameHovered"], b"\x90")]
            syms, _, features = self.Resolver(changed(self.image, edits), self.doc).run()
            for name in ("ui/DrawNine", "ui/FrameMousePos", "ui/FrameHovered"):
                self.assertFalse(syms.get(name, {}).get("ok"), name)
            self.assertEqual(bool(features.get("ui.character_editor.native")), build in NEW_CLIENTS)

        def test_scroll_navigation(self):
            if build not in NEW_CLIENTS:
                self.skipTest("the older client has no creator grid or frame action")
            raw = self.image.img

            def rva(name):
                if name.startswith("@"):
                    pattern = self.doc["symbols"][name]["find"][0]["pattern"]
                    for key in EXPECTED_CONSTS:
                        pattern = pattern.replace("{" + key + ":d32}", "?? ?? ?? ??").replace("{" + key + ":d8}", "??")
                    at, = self.image.find(pattern)
                    return at
                return self.symbols[name]["rva"]

            def target(disp):
                return disp + 4 + struct.unpack_from("<i", raw, disp)[0]

            def code(at, pattern):
                expected = bytes.fromhex(pattern)
                self.assertEqual(raw[at:at+len(expected)], expected, hex(at))

            # The stock grid starts navigation after ScrollLayoutBegin. It registers the node, not
            # the frame, before checking the rectangle against the viewport. The shoulder bar does too.
            grid = rva("ui/CustomizationOptionGrid")
            nav = rva("ui/ScrollNavigation")
            add = rva("ui/RegisterNavigationNode")
            code(rva("ui/ScrollGamepadActive"), "48 8b 41 10 0f b6 40 01 c3")
            # Default useNavigation is off. Do not stack a second navigator on an automatic one.
            code(rva("ui/ScrollParamsInit") + 0xb5, "c7 43 2a 00 01 00 01")
            code(grid + 0x178, "66 c7 85 a8 00 00 00 01 01")
            code(grid + 0x187, "c6 85 b4 00 00 00 1b 66 c7 85 c8 00 00 00 01 00")
            code(grid + 0x2d7, "c7 85 b0 00 00 00 02 00 00 00 0f 10 48 10 c7 85 ac 00 00 00 01 00 00 00")
            code(grid + 0x2f2, "c6 85 b5 00 00 00 01")
            self.assertEqual(target(grid + 0x95b), rva("ui/ScrollLayoutBegin"))
            self.assertEqual(target(grid + 0x9a6), nav)
            self.assertEqual(target(nav + 17) + 0x27, rva("@ui/ScrollNavigation.copy"))
            code(grid + 0xb13, "48 8b 54 24 48 48 8b 0d")
            self.assertEqual(target(grid + 0xb1b), rva("ui/UiApp"))
            self.assertEqual(target(grid + 0xb20), add)
            self.assertEqual(target(grid + 0xb2a), rva("ui/UiNodeRect"))
            bar = rva("ui/CustomizationTabBar")
            # The navigator and click path share the current button, not the underlying page record.
            # Every visible icon registers one node before the navigator finishes and the heading reads it.
            code(bar + 0x3f, "4c 8d b1 c0 00 00 00 4d 8b 26")
            code(bar + 0x127, "4c 89 75 30")
            self.assertEqual(target(bar + 0x43a), add)
            code(bar + 0x45e, "0f b6 44 24 60 49 89 06")
            self.assertEqual(target(bar + 0x47c), bar + 0x371)
            code(bar + 0x7b9, "4d 39 a7 c0 00 00 00")
            code(bar + 0x7f2, "74 08 41 c6 87 b9 00 00 00 01")
            code(target(add + 9) + 0x5e, "48 8b 4b 08 48 8b 03 48 89 3c c8 48 ff 43 08")
            self.assertEqual(target(grid + 0xfc1), rva("ui/FrameFocused"))
            self.assertEqual(target(grid + 0xfd9), rva("@ui/CustomizationOptionGrid.clock"))
            code(grid + 0xfdd, "ba 00 8c 86 47")  # 1.2 s

            # A single scope over mixed-width rows. Type 6 shares the grid's direction handlers
            # for buttons and stick, then searches by rectangle. Scroll end receives that rectangle.
            finish = target(rva("@ui/ScrollNavigation.end") + 28)
            self.assertEqual(target(target(bar + 0x60b) + 0xc), finish)
            # The selected index is bounded by the number of registered nodes, even when just one remains.
            code(finish + 0x108, "4c 8b 8b 90 00 00 00 4c 8b 83 88 00 00 00 49 8d 49 ff 48 3b f9 48 0f 42 cf")
            code(finish + 0x350, "48 8b 8b 88 00 00 00 48 8b 0c f9 e8")
            self.assertEqual(target(finish + 0x35c), rva("ui/UiNodeRect"))
            move = target(finish + 0x2ae)
            code(move + 0x4c6, "45 8b 55 24")  # navigator kind
            self.assertEqual(move + 0x57c, rva("@ui/ScrollNavigation.spatial"))
            directions = target(move + 0x381)
            for at in (directions + 0x6d4, directions + 0xa04):
                handlers = struct.unpack_from("<7I", raw, at)
                self.assertEqual(handlers[4], handlers[6])
                self.assertNotEqual(handlers[4], handlers[3])
            code(move + 0x5c1, "4d 2b 7d 40")  # last group excluded from the left/right rectangle search
            code(move + 0x16c7, "49 f7 75 40")  # nonzero group width

            # Action 0 on the page increments current_tab. The frame helper uses the same dispatcher,
            # passing its third argument through to the event-consumption bit.
            action = rva("ui/FrameAction")
            code(action + 0xac, "44 88 75 bf 41 b8 10 00 00 00 40 88 75 c0")
            dispatch = target(action + 0xc6)
            code(dispatch + 0x33f, "41 80 7f 17 00 74 04 66 83 cb 02")
            # The game's Proportions selector binds actions 6/7 with repeat, plus optional accept.
            selector = target(grid + 0x908)
            code(selector + 0x206, "66 c7 44 24 40 06 01")
            code(selector + 0x2b6, "66 c7 44 24 40 07 01")
            for at in (0x224, 0x2dc):
                code(selector + at, "c6 44 24 58 01")
            for at in (0x324, 0x35b, 0x460):
                self.assertEqual(target(selector + at), dispatch)
            next_hint = rva("@ui/CustomizationPage.next")
            self.assertEqual(target(next_hint - 4), grid)
            self.assertEqual(target(next_hint + 0x100), dispatch)
            code(next_hint + 0x11a, "48 ff 87 c0 00 00 00")
            _, _, feats = self.Resolver(changed(self.image, [(action, b"\x90")]), self.doc).run()
            self.assertFalse(feats["ui.character_editor.controller"])
            self.assertTrue(feats["ui.character_editor.native"])
            self.assertTrue(feats["ui.character_editor.presets"])

        def test_tab_navigation(self):
            if build not in NEW_CLIENTS:
                self.skipTest("the older client has no custom tab bar")
            raw = self.image.img
            page = self.symbols["ui/CustomizationPage"]["rva"]

            def code(offset, pattern):
                expected = bytes.fromhex(pattern)
                self.assertEqual(raw[page+offset:page+offset+len(expected)], expected)

            def calls(offset, symbol):
                code(offset, "e8")
                target = page + offset + 5 + struct.unpack_from("<i", raw, page+offset+1)[0]
                self.assertEqual(target, self.symbols[symbol]["rva"])

            # The first preset and reset finish before the bar. The page reads the
            # restored record, tests Name, then calls the grid on all other pages.
            calls(0x9d, "ui/BuildCustomizationTabs")
            code(0x1a9, "48 89 b7 c0 00 00 00")
            code(0x318, "41 b7 01 80 bd d0 ee 00 00 00 74 40")
            code(0x35d, "c6 87 b9 00 00 00 01")
            calls(0x3b3, "ui/CustomizationTabBar")
            code(0x3d8, "4c 8b af c0 00 00 00 49 83 fd 09 0f 84 c9 01 00 00")
            calls(0x400, "ui/CustomizationOptionGrid")
            # Only the affirmative Next branch increments current_tab and sets
            # grid_resync. Name signals completion to its caller instead.
            code(0x509, "84 c0 74 44")
            code(0x51f, "48 ff 87 c0 00 00 00")
            code(0x532, "c6 87 b9 00 00 00 01")
            code(0xa4b, "c6 06 01")
            code(0xb27, "41 0f 11 28 66 0f 7e d8 f2 41 0f 11 60 10")
            calls(0xfe2, "ui/CommitSelections")

        def test_bar_layout(self):
            if build not in NEW_CLIENTS:
                self.skipTest("the older client has no custom tab bar")
            raw = self.image.img
            size = PINNED[build]["ui/CustomizationTabBarSizeTap"]
            heading = PINNED[build]["ui/CustomizationTabBarHeadingTap"]

            def target(disp):
                return disp + 4 + struct.unpack_from("<i", raw, disp)[0]

            # Both record arrays contain Name (9). Only the creator shows that button.
            page = self.symbols["ui/CustomizationPage"]["rva"]
            tabs = self.symbols["ui/BuildCustomizationTabs"]["rva"]
            self.assertIn(bytes.fromhex("c6 85 08 39 00 00 09 c6 85 50 47 00 00 01 e8"), raw[tabs:tabs+0xb00])
            call = raw.index(bytes.fromhex("41 0f b6 d6 48 89 85 58 04 00 00 48 c7 85 50 04 00 00 0a 00 00 00 e8"),
                             page, page + 0x400)
            bar_list = target(call + 23)
            self.assertEqual(raw[bar_list+0x2d:bar_list+0x37], bytes.fromhex("0f b6 f2 48 8b d9 48 83 c6 09"))
            self.assertEqual(raw[bar_list+0x331:bar_list+0x339], bytes.fromhex("48 ff c7 48 3b fe 0f 82"))

            # The icon loop iterates over entries->count ([rsi+8]) dynamically (never a hardcoded 9 or 10),
            # and the heading reads entries->data[state->current_tab] without a bounds check (so count >= 1 is required).
            bar = self.symbols["ui/CustomizationTabBar"]["rva"]
            self.assertEqual(raw[bar+0x340:bar+0x346], bytes.fromhex("4c 39 6e 08 0f 86"))
            self.assertEqual(raw[bar+0x476:bar+0x47c], bytes.fromhex("48 3b 7e 08 0f 82"))
            self.assertEqual(raw[bar+0x672:bar+0x679], bytes.fromhex("49 8b 87 c0 00 00 00"))
            self.assertEqual(raw[bar+0x685:bar+0x688], bytes.fromhex("48 8b 06"))

            # The inner horizontal stack gets 10 from xmm9. The icon loop reuses xmm6 for both dimensions.
            gap = size - 0x191
            self.assertEqual(raw[gap:gap+5], bytes.fromhex("f3 44 0f 10 0d"))
            self.assertEqual(struct.unpack_from("<f", raw, target(gap + 5))[0], 10.0)
            self.assertEqual(raw[size-0x39:size-0x35], bytes.fromhex("41 0f 28 c9"))
            self.assertEqual(raw[size:size+8], bytes.fromhex("f2 0f 10 b5 b0 04 00 00"))
            self.assertEqual(raw[size+0x36:size+0x3c], bytes.fromhex("66 48 0f 7e f2 e8"))
            fixed = target(size + 0x3c)
            self.assertEqual(raw[fixed+30:fixed+40], bytes.fromhex("f30f115178 f30f11497c"))
            # Both tapped instructions are eight bytes long, with the heading object already in rcx.
            self.assertEqual(raw[heading:heading+8], bytes.fromhex("f3 0f 11 85 cc 01 00 00"))
            self.assertEqual(target(heading + 16), self.symbols["ui/NativeTextDraw"]["rva"])
            syms, _, feats = self.Resolver(changed(self.image, [(size-1, b"\x00"), (heading-4, b"\x51")]), self.doc).run()
            self.assertFalse(syms["ui/CustomizationTabBarSizeTap"]["ok"])
            self.assertFalse(syms["ui/CustomizationTabBarHeadingTap"]["ok"])
            self.assertTrue(feats["ui.character_editor.native"])

        def test_tap_instruction_boundaries(self):
            if build not in NEW_CLIENTS:
                self.skipTest("features off on 26430625")
            from capstone import Cs, CS_ARCH_X86, CS_MODE_64  # noqa: E402
            md = Cs(CS_ARCH_X86, CS_MODE_64)
            # preview/HairGradientTap: mov edx, [rdi+0xa]; mov r8d, eax (6 bytes straight-line)
            tap1 = PINNED[build]["preview/HairGradientTap"]
            ins1 = list(md.disasm(self.image.img[tap1:tap1 + 16], tap1))
            self.assertGreaterEqual(len(ins1), 2)
            self.assertEqual(ins1[0].mnemonic, "mov")
            self.assertEqual(ins1[1].mnemonic, "mov")
            self.assertGreaterEqual(ins1[0].size + ins1[1].size, 5)
            # ui/CustomizationTabBarIconTap: mov r8, rax; lea r9, [rbp+0x10] (7 bytes straight-line)
            tap2 = PINNED[build]["ui/CustomizationTabBarIconTap"]
            ins2 = list(md.disasm(self.image.img[tap2:tap2 + 16], tap2))
            self.assertGreaterEqual(len(ins2), 2)
            self.assertEqual(ins2[0].mnemonic, "mov")
            self.assertEqual(ins2[1].mnemonic, "lea")
            self.assertGreaterEqual(ins2[0].size + ins2[1].size, 5)

        def test_preset_tiles(self):
            """Kiln tells a mod's tile apart by its index alone, so everything that reads the picked record or that index has
            to be what preset_tiles.h and its made-up page say."""
            if build not in NEW_CLIENTS:
                self.skipTest("features off on 26430625")
            from capstone import Cs, CS_ARCH_X86, CS_MODE_64  # noqa: E402
            md = Cs(CS_ARCH_X86, CS_MODE_64)
            code = lambda at, n: [f"{i.mnemonic} {i.op_str}".strip() for i in md.disasm(self.image.img[at:at + n * 15], at)][:n]
            pins = PINNED[build]
            picture, end, changed_at = (pins[f"ui/{n}Tap"] for n in ("CustomizationTilePicture", "CustomizationTileEnd", "BarberChanged"))
            self.assertEqual(code(picture, 2), ["mov rdx, rax", "lea rcx, [rsp + 0x40]"])
            self.assertEqual(code(picture, 4)[3], "cmp byte ptr [rsi + r15 + 0x2c], 0")  # the record's lock
            self.assertEqual(code(end, 1), ["mov r9b, 1"])
            self.assertEqual(code(end, 4)[3], "lea rcx, [rsp + 0x40]")
            self.assertEqual(code(changed_at, 1), ["xor edx, edx"])
            # Nothing jumps into the bytes a tap replaces, only to its first.
            grid, barber = self.symbols["ui/CustomizationOptionGrid"]["rva"], self.symbols["ui/BarberPage"]["rva"]
            for start, size, taps in ((grid, 4600, (picture, end)), (barber, 4352, (changed_at,))):
                targets = {int(i.op_str, 16) for i in md.disasm(self.image.img[start:start + size], start)
                           if i.mnemonic.startswith("j") and i.op_str.startswith("0x")}
                for tap in taps:
                    self.assertFalse(targets & set(range(tap + 1, tap + 8 if tap != changed_at else tap + 6)), hex(tap))
            # CommitSelections takes the preset's id from the record and nowhere else: one store into draft A's preset, whose
            # value was just loaded from the record at the index.
            commit = self.symbols["ui/CommitSelections"]["rva"]
            lines = code(commit, 110)
            stores = [n for n, line in enumerate(lines) if line == "mov dword ptr [rdx + 8], ecx"]
            self.assertEqual(len(stores), 1, lines)
            self.assertEqual(lines[stores[0] - 1], "mov ecx, dword ptr [rcx + rax + 0x18]")

        def test_open_is_the_dialogues_way(self):
            if build not in NEW_CLIENTS:
                self.skipTest("features off on 26430625")
            img = self.image.img
            types = json.loads((ROOT / f"sigdb/types/client/{SHA[build]}.json").read_text())["types"]
            hud = next(t for t in types if t.get("qualifiedName") == "keen::HudScreenType")
            names = {v["name"]: v["value"] for v in hud["values"]}
            self.assertLessEqual({"InGame", "NoUi", "CharacterCustomization"}, set(names))
            barber = names["CharacterCustomization"]
            # The dialogue: eax = CharacterCustomization; cmp [partner + workshop], the barber; cmovne eax, NpcCrafting
            pick = re.compile(rb"\xBA(....)(?:\x41\x89.....)\xB8(....)\x81\xB9....\x12\xE6\x0E\xB8\x0F\x45\xC2", re.S)
            hits = list(pick.finditer(img))
            self.assertEqual(len(hits), 1, [hex(h.start()) for h in hits])
            other, screen = (struct.unpack("<I", g)[0] for g in hits[0].groups())
            self.assertEqual((screen, other), (barber, names["NpcCrafting"]))
            # The dialogue loads that choice into EDX and *UiApp into RCX for this very call.
            toggle = self.symbols["ui/EntityScreenToggle"]["rva"]
            app = self.symbols["ui/UiApp"]["rva"]
            sites = [m.start() for m in re.finditer(rb"\x41\x0f\xb6\x95....\x48\x8b\x0d(....)\xe8(....)", img, re.S)
                     if m.end(1) + struct.unpack("<i", m[1])[0] == app and m.end(2) + struct.unpack("<i", m[2])[0] == toggle]
            self.assertEqual(len(sites), 1, sites)
            self.assertIn(b"\xb0\x01\x40\x88\x77\x01\xeb\x02\x32\xc0", img[toggle:toggle + 512])  # AL only
            # The HUD menu: one call of BarberPage, reached through its screen table for that screen only
            page = self.symbols["ui/BarberPage"]["rva"]
            calls = [m.start() for m in re.finditer(rb"\xE8", img)
                     if m.start() + 5 <= len(img) and m.start() + 5 + struct.unpack_from("<i", img, m.start() + 1)[0] == page]
            self.assertEqual(len(calls), 1, [hex(c) for c in calls])
            switch = re.compile(rb"\x8D\x43(.)\x83\xF8(.)\x0F\x87....\x48\x8D\x15....\x48\x98\x0F\xB6\x84\x02(....)"
                                rb"\x8B\x8C\x82(....)\x48\x03\xCA\xFF\xE1", re.S)
            sends = []
            for m in switch.finditer(img, calls[0] - 0x2000, calls[0]):
                first = -struct.unpack("<b", m[1])[0]
                cases, jumps = struct.unpack("<I", m[3])[0], struct.unpack("<I", m[4])[0]
                sends += [first + i for i in range(m[2][0] + 1)
                          if struct.unpack_from("<I", img, jumps + 4 * img[cases + i])[0] == calls[0]]
            self.assertEqual(sends, [barber])
            # UiApp is set at the frame's start and cleared at its end: Kiln's place lies between the two
            at = {n: self.symbols[f"ui/{n}"]["rva"]
                  for n in ("ConfirmFramePublish", "ConfirmFrameInsert", "ConfirmFrameClear", "UiApp")}
            self.assertLess(at["ConfirmFramePublish"], at["ConfirmFrameInsert"])
            self.assertLess(at["ConfirmFrameInsert"], at["ConfirmFrameClear"])
            print(f"OPEN client {build}: screen {barber}, page call {calls[0]:#x}, place {at['ConfirmFrameInsert']:#x}", flush=True)

        def mutated(self, anchor_rva, size, old, new, feature):
            if build not in NEW_CLIENTS:
                self.skipTest(f"{feature} off on {build}")
            region = self.image.img[anchor_rva:anchor_rva + size]
            hits = [i for i in range(len(region) - len(old) + 1) if region[i:i + len(old)] == old]
            self.assertEqual(len(hits), 1, (hex(anchor_rva), old.hex(), hits))
            at = anchor_rva + hits[0]
            _, _, feats = self.Resolver(changed(self.image, [(at, new)]), self.doc).run()
            self.assertFalse(feats.get(feature), (feature, hex(at)))

        def test_mutations_fail_closed(self):
            if build not in NEW_CLIENTS:
                self.skipTest("features off on 26430625")
            # Mutate tab stride in ui/CustomizationPage -> ui.character_editor.native off
            cp_rva = self.symbols["ui/CustomizationPage"]["rva"]
            self.mutated(cp_rva, 4365, bytes([0x49, 0x69, 0xD5, 0x50, 0x0E, 0x00, 0x00]),
                         bytes([0x49, 0x69, 0xD5, 0x58, 0x0E, 0x00, 0x00]), "ui.character_editor.native")
            # Mutate gradient registry offset in preview/Update -> ui.character_editor.preview off
            tap = PINNED[build]["preview/HairGradientTap"]
            self.mutated(tap - 16, 20, bytes([0x49, 0x8B, 0x4E, 0x18]),
                         bytes([0x49, 0x8B, 0x4E, 0x20]), "ui.character_editor.preview")
            # Another record size, or another place of the id, in ui/CommitSelections -> no tile is offered
            commit = self.symbols["ui/CommitSelections"]["rva"]
            self.mutated(commit, 160, bytes([0x48, 0x6B, 0x0C, 0xF0, 0x38]), bytes([0x48, 0x6B, 0x0C, 0xF0, 0x40]),
                         "ui.character_editor.presets")
            self.mutated(commit, 120, bytes([0x44, 0x3B, 0x44, 0x01, 0x18]), bytes([0x44, 0x3B, 0x44, 0x01, 0x1C]),
                         "ui.character_editor.presets")

    Exe.__name__ = f"Exe_client_{build}"
    return Exe


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--client", action="append", default=[])
    args = ap.parse_args()
    suite = unittest.TestSuite()
    loader = unittest.TestLoader()
    suite.addTests(loader.loadTestsFromTestCase(OfflineFragment))
    by_sha = {v: k for k, v in SHA.items()}
    given = [Path(p) for p in args.client]
    if not given:
        for b in sorted(SHA):
            exe = BIN / f"client-{b}" / "enshrouded.exe"
            if exe.is_file():
                given.append(exe)
            else:
                print(f"SKIP client {b}: {exe} is not on this machine", flush=True)
    for path in given:
        with open(path, "rb") as stream:
            sha = hashlib.file_digest(stream, "sha256").hexdigest()
        b = by_sha.get(sha)
        if b is None:
            print(f"FAIL {path}: sha256 {sha} is not a measured client build", flush=True)
            return 1
        suite.addTests(loader.loadTestsFromTestCase(exe_cases(b, path)))
    result = unittest.TextTestRunner(verbosity=1).run(suite)
    print(f"character_editor_ui_sigdb: {result.testsRun} run, {len(result.failures) + len(result.errors)} failed, "
          f"{len(result.skipped)} skipped", flush=True)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
