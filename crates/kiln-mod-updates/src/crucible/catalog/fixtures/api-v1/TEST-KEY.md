# The fixtures' test signing key

**This key signs test data only. No production code path may accept it.** It is derived from a seed that is written
below and in `crucible/scripts/make-api-fixtures.mjs`, so anyone can sign with it. A launcher or server build that
trusts it would trust anything.

| | |
|---|---|
| Algorithm | Ed25519 (`alg: "ed25519"` in every envelope) |
| Public key (raw 32 bytes, base64) | `3e0qDYB4E7ni0mbUacaa1dVD6pRTc8/wKOzB/dXGOfU=` |
| `keyId` (first 16 hex characters of the sha256 of the raw public key) | `bd1eb9e16f2c5785` |
| Seed text | `kiln-nexus api-v1 fixtures: test key 1. It signs test data only.` |
| Private key | the 32-byte Ed25519 seed is the sha256 of the seed text's UTF-8 bytes (PKCS#8 DER: `302e020100300506032b657004220420` followed by those 32 bytes) |

It verifies every signed fixture in this folder (`record*.json`, `feed*.json`) except the ones the document's table
(5.5) says fail with `bad-signature` or `unknown-key`. `record-fail-unknown-key.json` is signed by a second test
key that nobody trusts:

| | |
|---|---|
| Public key (base64) | `fPi5mG3YMsfYf6U61u+IpBJFpmp6wnCQGCrQFaLxvUM=` |
| `keyId` | `7478056b12068185` |
| Seed text | `kiln-nexus api-v1 fixtures: test key 2, trusted by nobody. It signs test data only.` |

The fixtures' clock: the feed's 48-hour rule is checked against **2026-12-19T12:00:00.000Z** (epoch milliseconds
1797681600000). A test that wants a fresh feed of its own signs one with this key and its own `generated`.

## Rules for the Kiln launcher (K1, K8)

1. **Never in `KEYS`.** Neither key's public key or `keyId` is in the launcher's compiled key list, in any list a
   build reads from a file, a setting or the environment, or in the "a dev build may add one key" path of
   `crucible/sign.rs`. A test key reaches the verifier only as an argument in test code.
2. **Test code only.** The fixtures and this file are read only by `#[cfg(test)]` code and the browser mock's tests:
   never `include_str!` or `include_bytes!` them from code that is compiled into a release, never ship them in an
   installer or a front-end bundle.
3. **A cargo test fails the build** if `KEYS` (or whatever list the verifier trusts in a build without
   `cfg(test)`) contains `keyId` `bd1eb9e16f2c5785` or `7478056b12068185`, or either public key.
4. **The release check** (GATE-DESIGN 11.5: the search of the built bundle and binary for forbidden words) also
   searches for both `keyId`s and both public keys, and fails the release on a hit.
5. **Keys are tied to kinds** (K8): even in tests, the test key is trusted only for `signed-mod-version`,
   `signed-feed` and `signed-feed-index`, as the production catalog key will be. A test that needs a
   "shared key" case (owner decision D19) says so in its name.

## Crucible's side

The key is made only by `scripts/make-api-fixtures.mjs`. No file under `src/`, `data/`, `static/` or
`ops/` names it, its seed or its `keyId` (`test/unit-api-fixtures.test.mjs` checks this), the service's images
copy only `src/`, `data/`, `static/` and `package.json` (`ops/Dockerfile`, `ops/Dockerfile.worker`), and
Crucible itself never verifies a catalog envelope: it signs with the key its environment names.
