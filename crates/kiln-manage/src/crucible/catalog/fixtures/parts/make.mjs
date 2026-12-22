// Records with `parts` (several mods in one upload), signed with the contract's test key (../api-v1/TEST-KEY.md): the
// client's tests read them until the site's fixtures have such records, which can then take their place.
// Run `node make.mjs` in this folder.
import { createHash, createPrivateKey, sign } from 'node:crypto';
import { writeFileSync } from 'node:fs';

const seed = createHash('sha256').update('kiln-nexus api-v1 fixtures: test key 1. It signs test data only.').digest();
const key = createPrivateKey({ key: Buffer.concat([Buffer.from('302e020100300506032b657004220420', 'hex'), seed]), format: 'der', type: 'pkcs8' });

const sha = 'a'.repeat(64);
const part = (kind, mod, version, side = 'both', api = null) => ({ kind, mod, version, side, api });
const beastmaster = [
  part('emf', 'beastmaster', '1.2.0', 'both', '>=0.2.60'),
  part('eml', 'emf_beastmaster_bear', '1.0.0'),
  part('eml', 'emf_beastmaster_beasts', ''),
  part('eml', 'emf_beastmaster_wilds', '1.0.0', 'server'),
];
const many = (n) => [beastmaster[0], ...Array.from({ length: n - 1 }, (_, i) => part('eml', `pack_${i}`, '1'))];

const record = (parts) => ({
  format: 'crucible.mod-version', id: 'mv_beastmasterpartsfixture234', project: 'prj_beastmasterpartsfixtures23', slug: 'beastmaster',
  kind: 'emf', mod: 'beastmaster', version: '1.2.0', channel: 'release',
  files: [{ role: 'primary', name: 'beastmaster-1.2.0.zip', sha256: sha, size: 4096, key: `f/${sha}.zip` }],
  deps: [], api: '>=0.2.60', builds: ['any'], side: 'both', published: 1797586200000, parts,
});

const cases = {
  'parts-four': beastmaster,
  'parts-twenty': many(20),
  'parts-fail-one': [beastmaster[0]],
  'parts-fail-none': [],
  'parts-fail-null': null,
  'parts-fail-too-many': many(21),
  'parts-fail-main-not-first': [beastmaster[1], beastmaster[0]],
  'parts-fail-twice': [beastmaster[0], beastmaster[1], { ...beastmaster[1], mod: 'EMF_Beastmaster_Bear' }],
  'parts-fail-no-version': [beastmaster[0], { kind: 'eml', mod: 'emf_beastmaster_bear', side: 'both', api: null }],
  'parts-fail-no-api': [beastmaster[0], { kind: 'eml', mod: 'emf_beastmaster_bear', version: '1', side: 'both' }],
  'parts-fail-bad-mod': [beastmaster[0], part('eml', '../bear', '1')],
  'parts-fail-not-a-list': 'emf_beastmaster_bear',
};

for (const [name, parts] of Object.entries(cases)) {
  const payload = Buffer.from(JSON.stringify(record(parts)));
  const envelope = { format: 2, kind: 'signed-mod-version', alg: 'ed25519', keyId: 'bd1eb9e16f2c5785', payload: payload.toString('base64'), signature: sign(null, payload, key).toString('base64') };
  writeFileSync(new URL(`./${name}.json`, import.meta.url), JSON.stringify(envelope) + '\n');
}
