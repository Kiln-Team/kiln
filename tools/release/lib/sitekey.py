#!/usr/bin/env python3
"""A direct launcher without kiln.nexus's key refuses everything from it: a release must not ship that by mistake.

    sitekey.py <catalog keys.rs> <crucible mod.rs> [--without-site]

Reads the two files of the commit being built. Exit 0: build it (the line printed says what it is built with).
Exit 1: don't; the line says which line of which file is wrong."""
import argparse
import base64
import binascii
import re
import sys

KEYS_RS = "crates/kiln-mod-updates/src/crucible/catalog/keys.rs"
PACK_RS = "crates/kiln-manage/src/crucible/mod.rs"


def catalog_line(text):
    """(line number, key) of CATALOG_KEY, or None."""
    for number, line in enumerate(text.splitlines(), 1):
        found = re.match(r'\s*pub const CATALOG_KEY: &str = "([^"]*)";', line)
        if found:
            return number, found.group(1)
    return None


def pack_keys(text):
    found = re.search(r"pub const KEYS: &\[&str\] = &\[([^\]]*)\];", text)
    return re.findall(r'"([^"]*)"', found.group(1)) if found else []


def is_public_key(value):
    """A raw Ed25519 public key as keys.rs holds one: 32 bytes in base64."""
    try:
        return len(value) == 44 and len(base64.b64decode(value, validate=True)) == 32
    except (binascii.Error, ValueError):
        return False


def verdict(keys_rs, pack_rs, without_site):
    """(build it?, what to say)"""
    line = catalog_line(keys_rs)
    if line is None:
        return False, f"{KEYS_RS}: no 'pub const CATALOG_KEY: &str = \"...\";' line: this check can't read it"
    number, key = line
    at = f"{KEYS_RS}:{number}"
    packs = pack_keys(pack_rs)
    if not packs:
        return False, f"{PACK_RS}: no pack key found: this check can't compare CATALOG_KEY with it"
    if not key:
        if without_site:
            return True, f"released without kiln.nexus on purpose ({at}: CATALOG_KEY is empty)"
        return False, (f"{at}: CATALOG_KEY is empty, so the direct launcher would refuse everything from kiln.nexus. "
                       "Write the site's mods key there, or pass --without-site to release without the site on purpose.")
    # these two stop every release, asked for or not
    if key in packs:
        return False, f"{at}: CATALOG_KEY is the pack key: the site signs its mods with a key of its own"
    if not is_public_key(key):
        return False, f"{at}: CATALOG_KEY is not a public key (32 bytes in base64, 44 characters)"
    if without_site:
        return False, (f"--without-site, but {at} has a CATALOG_KEY: this build would have the site. "
                       "Drop --without-site, or empty the line in the commit you release.")
    return True, f"kiln.nexus: built with the key in {at}"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("keys_rs")
    parser.add_argument("pack_rs")
    parser.add_argument("--without-site", action="store_true")
    a = parser.parse_args(argv)
    with open(a.keys_rs, encoding="utf-8") as keys, open(a.pack_rs, encoding="utf-8") as pack:
        ok, said = verdict(keys.read(), pack.read(), a.without_site)
    print(said, file=sys.stdout if ok else sys.stderr)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
