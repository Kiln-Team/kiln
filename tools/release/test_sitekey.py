"""A release can't ship a direct launcher without kiln.nexus's key by mistake (lib/sitekey.py)."""
import base64
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "lib"))
import sitekey  # noqa: E402

PACK = base64.b64encode(bytes(range(32))).decode()
SITE = base64.b64encode(bytes(range(100, 132))).decode()
PACK_RS = f'pub const CDN: &str = "x";\npub const KEYS: &[&str] = &["{PACK}"];\n'


def keys_rs(key):
    return f'/// The catalog\'s own public key.\npub const CATALOG_KEY: &str = "{key}";\n'


class SiteKey(unittest.TestCase):
    def test_a_key_of_its_own_builds(self):
        ok, said = sitekey.verdict(keys_rs(SITE), PACK_RS, False)
        self.assertTrue(ok, said)

    def test_an_empty_line_stops_and_is_named(self):
        ok, said = sitekey.verdict(keys_rs(""), PACK_RS, False)
        self.assertFalse(ok)
        self.assertIn("catalog/keys.rs:2: CATALOG_KEY is empty", said)
        self.assertIn("--without-site", said)

    def test_without_the_site_on_purpose(self):
        ok, said = sitekey.verdict(keys_rs(""), PACK_RS, True)
        self.assertTrue(ok, said)
        self.assertIn("on purpose", said)
        # but not with a key that would put the site in after all
        ok, said = sitekey.verdict(keys_rs(SITE), PACK_RS, True)
        self.assertFalse(ok, said)

    def test_the_pack_key_and_what_is_no_key_always_stop(self):
        bad = [PACK, "abc", SITE[:-1], SITE + "=", "not base64 " * 4, base64.b64encode(bytes(31)).decode(),
               base64.b64encode(bytes(64)).decode()]
        for key in bad:
            for without in (False, True):
                ok, said = sitekey.verdict(keys_rs(key), PACK_RS, without)
                self.assertFalse(ok, f"{key!r} {without}: {said}")

    def test_files_it_cannot_read_stop(self):
        self.assertFalse(sitekey.verdict("nothing here", PACK_RS, True)[0])
        self.assertFalse(sitekey.verdict(keys_rs(SITE), "nothing here", False)[0])

    def test_the_files_of_this_tree_are_readable(self):
        root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
        with open(os.path.join(root, sitekey.KEYS_RS), encoding="utf-8") as keys, \
                open(os.path.join(root, sitekey.PACK_RS), encoding="utf-8") as pack:
            keys, pack = keys.read(), pack.read()
        self.assertIsNotNone(sitekey.catalog_line(keys))
        self.assertEqual(len(sitekey.pack_keys(pack)), 1)
        self.assertTrue(sitekey.is_public_key(sitekey.pack_keys(pack)[0]))


if __name__ == "__main__":
    unittest.main()
