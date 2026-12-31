#!/usr/bin/env node
// End to end: the launcher's mod catalog against the real kiln.nexus service on this machine. MinIO (in Docker) stands
// for R2 and the CDN, the service's testkit relay for the Discord sign-in, and the real service is started from an env
// file with its review engine on. A version is published the way an author does it (API token, presigned upload,
// publish); only the checks' verdicts come from the service's testkit, and they describe the file that was uploaded.
// A small proxy in front of the service and the CDN writes down what the launcher asked for and can refuse or cut one
// answer. Then the ignored tests site::e2e run, one process and one empty data folder per scenario, and drive
// the site through the control server below.
//
//   node launcher/scripts/site-e2e.mjs --crucible <the service's folder> [--only s01,s05] [--page]      (from the repo root)
//
// --page: also s18, the pages themselves in a browser over the same commands (needs bun, the launcher's packages and
// Playwright's chromium).
//
// Needs Node 24, Docker and cargo. Nothing here asks a server outside this machine: the tests run with a dead HTTP proxy
// for everything but 127.0.0.1 and localhost. No shell is used, so it runs on Windows too (Docker Desktop for MinIO).
import { spawn, execFileSync } from 'node:child_process';
import crypto from 'node:crypto';
import http from 'node:http';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const arg = (name) => { const i = process.argv.indexOf(name); return i > 0 ? process.argv[i + 1] : undefined; };
const repo = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const svcArg = arg('--crucible') ?? process.env.CRUCIBLE_DIR;
if (!svcArg) { console.error('name the service\'s folder: --crucible <dir>'); process.exit(2); }
const svc = path.resolve(svcArg);
const only = (arg('--only') ?? '').split(',').filter(Boolean);
const pages = process.argv.includes('--page');
const load = (p) => import(pathToFileURL(path.join(svc, p)).href);

const { s3Client } = await load('src/s3.mjs');
const { workOnce } = await load('src/worker.mjs');
const { loadJobs, jobRegistry } = await load('src/jobs/index.mjs');
const { reviewerConfig, reviewOnce } = await load('src/review/reviewer.mjs');
const { fakeRelay, newAccountId } = await load('testkit/fake-relay.mjs');
const { fakeOpenRouter } = await load('testkit/fake-openrouter.mjs');
const { minio } = await load('testkit/minio.mjs');
const { makeZip, kdh1 } = await load('testkit/zip.mjs');
const { jobAnswer, dep } = await load('test/unit-modcheck-kit.mjs');
const { scanReport } = await load('test/unit-review-run-fixture.mjs');
const { report: analyzeReport, dataFile } = await load('test/samples/reports.mjs');

const t0 = Date.now();
const say = (...a) => console.log(`[${((Date.now() - t0) / 1000).toFixed(1)}s]`, ...a);
const sha256 = (b) => crypto.createHash('sha256').update(b).digest('hex');
const secret = () => crypto.randomBytes(24).toString('hex');
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const dir = mkdtempSync(path.join(tmpdir(), 'kiln-site-e2e-'));
let service = null;
let serviceLog = [];
let stopping = false;
const cleanup = () => {
  stopping = true;
  if (service && service.exitCode === null) service.kill('SIGTERM');
  try { rmSync(dir, { recursive: true, force: true }); } catch { /* Windows may hold a file a moment longer */ }
};
process.on('exit', cleanup);

/** One HTTP request to this machine, with any Host header. -> { status, headers, body, json } */
function request(method, port, urlPath, { headers = {}, body = null } = {}) {
  return new Promise((resolve, reject) => {
    const req = http.request({ host: '127.0.0.1', port, method, path: urlPath, headers: { ...headers, ...(body != null && { 'content-length': Buffer.byteLength(body) }) } }, (res) => {
      const chunks = [];
      res.on('data', (c) => chunks.push(c));
      res.on('error', reject);
      res.on('end', () => {
        const all = Buffer.concat(chunks);
        let json = null;
        try { json = JSON.parse(all.toString('utf8')); } catch { /* not JSON */ }
        resolve({ status: res.statusCode, headers: res.headers, body: all, json });
      });
    });
    req.on('error', reject);
    req.setTimeout(30_000, () => req.destroy(new Error(`no answer in 30 s: ${method} ${urlPath}`)));
    if (body != null) req.write(body);
    req.end();
  });
}

// ---- the proxy: what was asked, and one answer refused or cut -------------------------------------------------------
const asked = [];
// The site limits requests per client address, which the web server in front of it names in x-real-ip. Here each
// scenario's launcher is one player with an address of its own, and every request of this script comes from a new one.
let player = '198.51.100.1';
let hops = 0;
const elsewhere = () => { hops += 1; return `10.${(hops >> 16) & 255}.${(hops >> 8) & 255}.${hops & 255}`; };
// { side, match, kind: 'cut', 'forge' or a status ('429', '401', '302', ...), times, retryAfter, after, from, to }
let faults = [];
function proxy(side, targetPort) {
  const server = http.createServer((req, res) => {
    const entry = { n: asked.length, side, method: req.method, path: req.url, ua: String(req.headers['user-agent'] ?? ''), range: req.headers.range ?? null, status: 0 };
    asked.push(entry);
    const fault = faults.find((f) => f.side === side && f.times > 0 && new RegExp(f.match).test(req.url) && /^kiln/i.test(entry.ua));
    if (fault) fault.times -= 1;
    if (fault && fault.kind !== 'cut' && fault.kind !== 'forge') {
      const status = Number(fault.kind);
      entry.status = status;
      res.writeHead(status, { 'content-type': status === 302 ? 'text/html' : 'application/json',
        ...(status === 429 && { 'retry-after': String(fault.retryAfter ?? 60) }), ...(status === 302 && { location: '/signin?return=%2F' }) });
      res.end(status === 302 ? '<a href="/signin">Sign in</a>' : JSON.stringify({ error: status === 429 ? 'rate-limited' : 'refused', message: 'No.' }));
      return;
    }
    // as the web server in front of the site does: kiln.nexus/api/... is the service's one API path
    const to = side === 'api' && req.url.startsWith('/api/') ? `/kiln/crucible${req.url}` : req.url;
    const headers = side === 'api' ? { 'x-real-ip': player, ...req.headers } : { ...req.headers };
    // (all of it, as it is stored: "not changed since" can't be forged)
    if (fault?.kind === 'forge') { delete headers['if-none-match']; delete headers['accept-encoding']; }
    const up = http.request({ host: '127.0.0.1', port: targetPort(), method: req.method, path: to, headers }, (answer) => {
      entry.status = answer.statusCode;
      if (fault?.kind === 'forge') {
        // somebody on the way changes what was signed and leaves the signature as it is
        const got = [];
        answer.on('data', (c) => got.push(c));
        answer.on('end', () => {
          const envelope = JSON.parse(Buffer.concat(got).toString('utf8'));
          const signed = Buffer.from(envelope.payload, 'base64').toString('utf8');
          entry.forged = signed.includes(fault.from);
          envelope.payload = Buffer.from(signed.replaceAll(fault.from, fault.to)).toString('base64');
          res.writeHead(200, { 'content-type': 'application/json', etag: '"forged"' });
          res.end(JSON.stringify(envelope));
        });
        return;
      }
      res.writeHead(answer.statusCode, answer.headers);
      if (fault?.kind !== 'cut') { answer.pipe(res); return; }
      // the server dies in the middle: the head and some bytes go out, then the connection is gone
      let left = fault.after ?? 1000;
      entry.cut = true;
      answer.on('data', (c) => {
        if (left <= 0) return;
        const part = c.subarray(0, left);
        left -= part.length;
        res.write(part, () => { if (left <= 0) { res.socket?.destroy(); up.destroy(); } });
      });
      answer.on('end', () => res.end());
    });
    up.on('error', () => { entry.status = 502; if (!res.headersSent) res.writeHead(502); res.end(); });
    req.pipe(up);
  });
  return new Promise((resolve) => server.listen(0, '127.0.0.1', () => resolve(server)));
}

// ---- MinIO, the relay, the keys, the service -------------------------------------------------------------------------
const m = await minio();
say('MinIO', m.endpoint);
const minioPort = Number(new URL(m.endpoint).port);
let servicePort = 20000 + crypto.randomInt(20000);
const cdnProxy = await proxy('cdn', () => minioPort);
const apiProxy = await proxy('api', () => servicePort);
const cdnPort = cdnProxy.address().port;
const apiPort = apiProxy.address().port;
const s3At = `http://127.0.0.1:${cdnPort}`;
async function bucketFor(name, publicRead) {
  for (let i = 0; ; i++) {
    try { await s3Client({ endpoint: m.endpoint, region: m.region, bucket: name, accessKeyId: m.accessKeyId, secretAccessKey: m.secretAccessKey }).ensureBucket({ publicRead }); return; }
    catch (e) { if (e.status !== 503 || i > 150) throw e; await sleep(200); }
  }
}
const projects = new Map(); // slug -> { id, author, token }, on the site that is up
const secrets = { relay: secret(), admin: secret(), worker: secret(), review: secret(), pepper: secret() };
const relay = fakeRelay({ secret: secrets.relay });
const relayUrl = await relay.listen();
const main = (p) => JSON.parse(execFileSync(process.execPath, [path.join(svc, 'src/main.mjs'), ...p], { encoding: 'utf8' }));
const packKeyFile = path.join(dir, 'pack-key.pem');
const modsKeyFile = path.join(dir, 'mods-key.pem');
const packKey = main(['--gen-key', packKeyFile]);
// (both printed by the service's own command as it makes them)
const catalogKey = main(['--gen-key', modsKeyFile]).publicKey;
const apiOrigin = `http://127.0.0.1:${apiPort}`;
const modOrigin = `http://localhost:${apiPort}`;
const hosts = { packs: `127.0.0.1:${apiPort}`, mods: `localhost:${apiPort}` };
const BASE = {
  HOST: '127.0.0.1',
  CRUCIBLE_PUBLIC_ORIGIN: apiOrigin,
  S3_ENDPOINT: s3At, S3_REGION: m.region, S3_ACCESS_KEY_ID: m.accessKeyId, S3_SECRET_ACCESS_KEY: m.secretAccessKey,
  RELAY_INTERNAL_URL: relayUrl,
  CRUCIBLE_RELAY_SECRET: secrets.relay, CRUCIBLE_ADMIN_SECRET: secrets.admin, CRUCIBLE_WORKER_SECRET: secrets.worker,
  CRUCIBLE_REVIEW_SECRET: secrets.review, CRUCIBLE_TOKEN_PEPPER: secrets.pepper,
  CRUCIBLE_SIGNING_KEY_FILE: packKeyFile, CRUCIBLE_MODS_SIGNING_KEY_FILE: modsKeyFile,
  CRUCIBLE_ENGINE: 'on', CRUCIBLE_UPLOAD_ALLOW: 'community', CRUCIBLE_PACK_LINKS: 'on', CRUCIBLE_FEED_DEBOUNCE_MS: '0',
};

// One scenario, one site: its own database and buckets, so nothing an earlier one published or took down is in it.
let here = null; // { name, cdn, settings }
// The newest Kiln the checker has: the site checks older versions again once it has seen a newer one, and refuses a
// report from an older Kiln than that.
let checker = null;
async function freshSite(name) {
  if (here?.name === name) return; // (the two runs of a scenario share one)
  const bucket = `site-e2e-${name}`;
  await bucketFor(bucket, true);
  await bucketFor(`${bucket}-hold`, false);
  here = { name, cdn: `${s3At}/${bucket}`, settings: { CRUCIBLE_DB: path.join(dir, `crucible-${name}.db`), CRUCIBLE_CDN_ORIGIN: `${s3At}/${bucket}`, S3_BUCKET: bucket } };
  projects.clear();
  checker = null;
  await start();
}

// The stand-ins rest while the service restarts: its close waits for every connection, and theirs would never idle.
let resting = false;
let round = null;
/** (Re)starts the service: `settings` over the usual ones, `gate` 'open' or 'closed'. */
async function start({ settings = {}, gate = 'open' } = {}) {
  resting = true;
  await round;
  if (service && service.exitCode === null) {
    const old = service;
    const gone = new Promise((r) => old.once('exit', r));
    old.kill('SIGTERM');
    const stubborn = setTimeout(() => { say('the service did not stop by itself'); old.kill('SIGKILL'); }, 5_000);
    await gone;
    clearTimeout(stubborn);
  }
  const site = { origin: modOrigin, publicBase: '', cookie: '__Host-kiln', indexing: 'noindex', signIn: '/signin', gate, mods: true };
  const env = { ...BASE, ...here.settings, PORT: String(servicePort), CRUCIBLE_SITES: JSON.stringify([site]), ...settings };
  const envFile = path.join(dir, 'crucible.env');
  writeFileSync(envFile, Object.entries(env).map(([k, v]) => `${k}=${v}`).join('\n'), { mode: 0o600 });
  service = spawn(process.execPath, [path.join(svc, 'src/main.mjs')], { env: { PATH: process.env.PATH, CRUCIBLE_ENV_FILE: envFile }, stdio: ['ignore', 'pipe', 'pipe'] });
  const keep = (d) => { serviceLog.push(...String(d).split('\n').filter(Boolean)); serviceLog = serviceLog.slice(-60); };
  service.stdout.on('data', keep);
  service.stderr.on('data', keep);
  for (let i = 0; i < 150; i++) {
    try { if ((await request('GET', servicePort, '/kiln/crucible/api/v1/health', { headers: { host: hosts.packs } })).json?.ok) { resting = false; return; } } catch { /* starting */ }
    if (service.exitCode !== null) break;
    await sleep(100);
  }
  throw new Error(`the service did not start:\n${serviceLog.join('\n')}`);
}
await freshSite('none');
say('service up', servicePort);

// ---- the checks' stand-ins: the worker's jobs and the model reviewer -------------------------------------------------
/** sha256 of an uploaded file -> what the mod check says of it. */
const specs = new Map();
const real = await loadJobs();
const stand = {
  modcheck: (job) => jobAnswer(job, (f) => ({ ...(checker && { api: checker, kiln: checker }), ...specs.get(f.sha256) })),
  scan: () => ({ report: scanReport() }),
  'pack-check': () => ({ report: { kind: 'kiln.pack-check', format: 1, complete: true, findings: [], mods: [], conflicts: [], credits: [] } }),
  analyze: (job) => {
    const parts = job.files.map((f, i) => {
      const name = f.name ?? `file${i}`;
      // Both uploads from build(), including the bare DLL, are ZIPs. The analyzer reports
      // whether it opened an archive. An omitted result now correctly holds it as unreadable.
      const spec = specs.get(f.sha256);
      if (spec?.type !== 'zip' || !spec.files.length) throw new Error(`no fixture inventory for ${name}`);
      const rec = dataFile(`f${i + 1}`, name, { type: 'zip', size: f.size, archive: { opened: true, entries: spec.files.length } });
      rec.sha256 = f.sha256;
      return rec;
    });
    return { report: analyzeReport(parts, { version: job.version, job: job.id,
      files: job.files.map((f, i) => ({ sha256: f.sha256, size: f.size, path: parts[i].path })) }) };
  },
};
let lastJob = 'none';
const registry = jobRegistry(real.types().filter((t) => stand[t]).map((t) => ({ ...real.get(t), ready: () => true,
  run: async (job) => { lastJob = `${t} ${job.id ?? ''} ${job.version ?? ''}${job.recheck ? ' re-check' : ''}`; return stand[t](job); } })));
const openRouter = await fakeOpenRouter();
const { config: review } = reviewerConfig({ CRUCIBLE_REVIEW_SECRET: secrets.review, CRUCIBLE_REVIEW_OPENROUTER_KEY: 'sk-or-e2e-0000000000000000',
  CRUCIBLE_REVIEW_OPENROUTER_URL: openRouter.url, CRUCIBLE_REVIEW_URL: `http://127.0.0.1:${servicePort}`, CRUCIBLE_REVIEW_KNOWN: 'off' });
const reviewState = {};
const troubles = [];
const trouble = (what, e) => { const line = `${what}: ${String(e?.message ?? e).slice(0, 300)}`; if (!troubles.includes(line)) { troubles.push(line); say(line); } };
(async () => {
  const worker = { url: `http://127.0.0.1:${servicePort}`, secret: secrets.worker, name: 'e2e' };
  const log = (what, d) => { if (/refused|failed|dropped/.test(what)) trouble(what, JSON.stringify(d)); };
  const once = async () => {
    let busy = false;
    try { busy = (await workOnce(worker, { reg: registry, log })) !== 'idle'; } catch (e) { if (service.exitCode === null) trouble(`worker, last job ${lastJob}`, e); }
    try { busy = (await reviewOnce(review, { state: reviewState, log, sleep: async () => {} })).result !== 'idle' || busy; } catch (e) { if (service.exitCode === null) trouble('reviewer', e); }
    return busy;
  };
  while (!stopping) {
    if (resting) { await sleep(50); continue; }
    round = once();
    if (!(await round)) await sleep(100);
  }
})();

// ---- authors and publishing, over the API -----------------------------------------------------------------------------
let accounts = 0;
async function account(name) {
  accounts += 1;
  const id = newAccountId(Date.parse('2017-03-01T00:00:00Z') + accounts * 1000);
  const session = relay.signIn({ id, name, username: name.toLowerCase().replace(/[^a-z0-9]/g, '') });
  return { id, name, session };
}
const ok = (r, what) => {
  if (r.status >= 200 && r.status < 300) return r.json;
  throw new Error(`${what}: ${r.status} ${r.body.toString('utf8').slice(0, 900)}`);
};
/** The mod site's API (kiln.nexus). */
const api = async (method, p, { token, cookie, body } = {}) => request(method, servicePort, `/kiln/crucible/api/v1${p}`, {
  headers: { host: hosts.mods, 'x-real-ip': elsewhere(), ...(token && { authorization: `Bearer ${token}` }), ...(cookie && { cookie: `__Host-kiln=${cookie}`, origin: modOrigin }), ...(body && { 'content-type': 'application/json' }) },
  body: body ? JSON.stringify(body) : null,
});
/** HQ's own door (local, the admin secret). */
const staff = async (p, body) => ok(await request('POST', servicePort, `/admin/staff${p}`, {
  headers: { host: '127.0.0.1', 'x-crucible-admin': secrets.admin, 'content-type': 'application/json' }, body: JSON.stringify({ by: 'e2e', reason: 'End-to-end test.', ...body }),
}), p);

async function projectOf(slug, title) {
  const known = projects.get(slug);
  if (known) return known;
  const author = await account(`Author ${slug}`);
  const token = ok(await api('POST', '/me/tokens', { cookie: author.session, body: { name: 'e2e', scopes: ['projects:read', 'projects:write', 'versions:write', 'versions:publish'] } }), 'token').token;
  const tokenText = typeof token === 'string' ? token : token.secret;
  const made = ok(await api('POST', '/projects', { token: tokenText, body: { title: title ?? slug, slug, summary: `${title ?? slug}, for the end-to-end test.` } }), 'project');
  const project = { id: made.project?.id ?? made.id, slug, author, token: tokenText, listed: false };
  projects.set(slug, project);
  return project;
}

/** The signed list as the launcher gets it (the API's index, then the list, then its shards when it is split), decoded. */
async function list() {
  const index = ok(await api('GET', '/'), 'index');
  const read = async (u) => {
    const at = new URL(u);
    const r = await request('GET', Number(at.port), `${at.pathname.replace(/^\/api\//, '/kiln/crucible/api/')}${at.search}`, { headers: { host: at.host, 'x-real-ip': elsewhere() } });
    if (r.status !== 200 || !r.json?.payload) return null;
    return Buffer.from(r.json.payload, 'base64').toString('utf8');
  };
  const head = await read(index.feed);
  if (head == null) return '';
  const shards = JSON.parse(head).shards ?? [];
  return [head, ...(await Promise.all(shards.map((shard) => read(index.shard.replace('{shard}', shard.n)))))].join('\n');
}
async function until(what, check, ms = 20000) {
  const end = Date.now() + ms;
  let last;
  while (Date.now() < end) {
    last = await check();
    if (last) return last;
    await sleep(120);
  }
  throw new Error(`timed out waiting for ${what}\n${troubles.join('\n')}\n${serviceLog.slice(-20).join('\n')}`);
}

/**
 * The file of one version. spec.mods: [{ id, kind?, folder?, deps?: {id: range}, extra?: {path: text}, big?: bytes }];
 * spec.raw: { name, path } uploads that file as it is (a bare DLL). -> { name, bytes, check } (check: what the mod
 * check's tool says of it: the files, the mods, their content hashes). spec.range: the mod API it asks for as a range, when
 * no newer Kiln is meant. spec.side: 'server' for a mod the server alone runs.
 */
function build(spec) {
  const version = spec.version;
  const side = spec.side ?? 'both';
  const api = spec.range ?? spec.api ?? '0.2';
  // (as the checker reports it: the manifest's own words)
  const range = api;
  // the manifest names the project's own people, or the site holds the version as someone else's mod
  const authors = [`Author ${spec.slug}`, `Heir ${spec.slug}`];
  if (spec.raw) {
    // the site takes no loose DLL: it comes packed, with no manifest and so no id of its own
    const dll = readFileSync(spec.raw.path);
    // the id a player's PC takes from the file's name, as the real checker reports it
    const id = spec.raw.name.replace(/\.dll$/i, '').toLowerCase();
    const bytes = makeZip([{ name: spec.raw.name, data: dll }]);
    const name = `${spec.slug}-${version}.zip`;
    const files = [{ path: spec.raw.name, size: dll.length, sha256: sha256(dll), type: 'pe', code: true }];
    return { name, bytes, check: { type: 'zip', name, files, id, version: '', side: 'both', modKind: 'native', kind: 'bare-dll',
      mods: [{ kind: 'bare-dll', modKind: 'native', id, version: '', name: id, path: '', runs: true, side: 'both', manifest: null }], apiRange: '>=0.2.0',
      code: { managed: [], native: [spec.raw.name], scripts: [], touches: [], evidence: [] }, over: { manifest: null } } };
  }
  const several = spec.mods.length > 1;
  const entries = [];
  const mods = [];
  const deps = [];
  for (const mod of spec.mods) {
    const folder = several || mod.folder ? (mod.folder ?? mod.id) : '';
    const manifest = { id: mod.id, name: mod.id, version, apiVersion: api, side, authors, ...(mod.deps && { dependencies: mod.deps }) };
    const own = [{ name: 'kiln.mod.json', data: Buffer.from(JSON.stringify(manifest)) },
      { name: 'content/data.json', data: Buffer.from(JSON.stringify({ format: 1, note: `${mod.id} ${version} ${spec.note ?? ''}` })) }];
    if (mod.big) own.push({ name: 'assets/noise.bin', data: crypto.createHash('shake256', { outputLength: mod.big }).update(`${mod.id} ${version}`).digest() });
    for (const f of own) entries.push({ name: folder ? `${folder}/${f.name}` : f.name, data: f.data });
    mods.push({ kind: 'kiln', modKind: 'kiln', id: mod.id, version, name: mod.id, path: folder, runs: true, side,
      manifest: { id: mod.id, name: mod.id, version, authors, api: range }, apiRange: { range, satisfied: true }, hash: kdh1(own) });
    for (const [id, want] of Object.entries(mod.deps ?? {})) {
      const known = [...projects.values()].find((p) => p.mods?.includes(id));
      // (as the real checker: the Kiln a mod asks for is one of its needs, "bundled", and the record names it so. A file
      // whose need the checker missed, `unsaid`, is none of the real one's)
      if (id === 'kiln' && spec.unsaid) continue;
      const resolution = id === 'kiln' ? 'bundled' : known ? 'catalog' : 'missing';
      deps.push({ ...dep({ id, range: want, resolution, ...(known && { project: known.id }) }), mod: mod.id });
    }
  }
  const bytes = makeZip(entries);
  const files = entries.map((e) => ({ path: e.name, size: e.data.length, sha256: sha256(e.data), type: 'text', code: false }));
  return { name: `${spec.slug}-${version}.zip`, bytes, check: { type: 'zip', name: `${spec.slug}-${version}.zip`, files, mods, deps,
    id: mods[0].id, version, side, modKind: 'kiln', kind: several ? 'bundle' : 'kiln', apiRange: range, hash: mods[0].hash,
    // the Kiln the site checked it with: a version for a newer Kiln was checked with that newer one
    ...(!spec.range && api !== '0.2' && { api: `${api}.0`, kiln: `${api}.0` }),
    code: { managed: [], native: [], scripts: [], touches: [], evidence: [] } } };
}

/** One optional file of a version: x: { name, title?, about?, version?, mods? }, its mods in the form of the main file's; without
 *  mods it is a download by hand. -> as build() */
function beside(spec, x) {
  if (x.mods?.length) {
    const made = build({ slug: spec.slug, version: x.version ?? spec.version, note: x.name, mods: x.mods });
    // the real checker knows neither the main mod of a project's first version nor the other optional files, and fails
    // the file for it: the site itself finds them
    const missing = made.check.deps.filter((d) => d.resolution === 'missing');
    return { ...made, name: x.name, check: { ...made.check, name: x.name, ...(missing.length && { answer: 'fail',
      checks: [{ code: 'read', state: 'pass', ok: true, reason: 'Kiln read the file.' }, ...missing.map((d) => ({ code: 'dep', state: 'fail', ok: false, reason: d.reason }))] }) } };
  }
  const text = Buffer.from(`${x.name} of ${spec.slug} ${spec.version}: for reading.`);
  return { name: x.name, bytes: makeZip([{ name: 'read-me.txt', data: text }]),
    check: { type: 'zip', name: x.name, files: [{ path: 'read-me.txt', size: text.length, sha256: sha256(text), type: 'text', code: false }], mods: [], answer: 'unknown' } };
}

/**
 * spec: { slug, title?, version, channel?, changelog?, note?, api?, mods | raw, optional? }. Publishes it and waits until
 * the signed list names it. -> { project, slug, version (mv_), sha256, size, optional: [sha256 of each optional file] }
 */
async function publish(spec) {
  const project = await projectOf(spec.slug, spec.title);
  const file = build(spec);
  const sha = sha256(file.bytes);
  specs.set(sha, file.check);
  const extras = (spec.optional ?? []).map((x) => ({ ...beside(spec, x), title: x.title, about: x.about }));
  for (const x of extras) specs.set(x.sha = sha256(x.bytes), x.check);
  if (file.check.kiln) checker = file.check.kiln;
  // a file with several mods needs its author to name the main one
  const main = spec.mods?.length > 1 ? { main: { kind: 'kiln', mod: spec.mods[0].id } } : {};
  const made = ok(await api('POST', `/projects/${project.id}/versions`, { token: project.token, body: {
    ...main,
    files: [{ name: file.name, size: file.bytes.length, role: 'primary', sha256: sha },
      ...extras.map((x) => ({ name: x.name, size: x.bytes.length, role: 'optional', sha256: x.sha, title: x.title, about: x.about }))], version: spec.version, channel: spec.channel ?? 'release',
    changelog: spec.changelog ?? `Version ${spec.version}.`, publish: 'auto', side: spec.side ?? 'both',
  } }), `version ${spec.slug} ${spec.version}`);
  const id = made.version.id;
  for (const u of made.uploads ?? []) {
    const at = new URL(u.url);
    const put = await request('PUT', Number(at.port), `${at.pathname}${at.search}`, { headers: { host: at.host, ...u.headers },
      body: extras.find((x) => x.sha === u.sha256)?.bytes ?? file.bytes });
    if (put.status !== 200) throw new Error(`upload: ${put.status} ${put.body.toString('utf8').slice(0, 400)}`);
  }
  ok(await api('POST', `/mod-versions/${id}/finish`, { token: project.token, body: {} }), 'finish');
  let seen = '';
  let approved = false;
  await until(`${spec.slug} ${spec.version} to be published`, async () => {
    const v = (await api('GET', `/mod-versions/${id}`, { token: project.token })).json;
    const state = v?.version?.state ?? v?.state;
    seen = `${state} ${v?.version?.stateReason ?? v?.stateReason ?? ''}`;
    if (v?.version?.waitingForSpace || v?.waitingForSpace) {
      seen = 'checking (waiting for disk space)';
      return false;
    }
    // a native mod waits for a person: here staff publishes the packed DLL, as they would
    if (state === 'held' && spec.raw && !approved) {
      approved = true;
      await staff(`/mod-versions/${id}/publish`, {});
      return false;
    }
    if (['rejected', 'held', 'quarantined'].includes(state)) {
      throw new Error(`${spec.slug} ${spec.version} ended ${seen}: ${JSON.stringify(v).slice(0, 3500)}`);
    }
    return state === 'published';
  }).catch((e) => { throw new Error(`${e.message}\nlast state: ${seen}`); });
  if (!project.listed) {
    ok(await api('PATCH', `/projects/${project.id}`, { token: project.token, body: { visibility: 'public' } }), `make ${spec.slug} public`);
    project.listed = true;
  }
  project.mods = [...new Set([...(project.mods ?? []), ...(spec.mods ?? []).map((x) => x.id)])];
  // offered by it: a published version of a project that is not public yet stands under `revoked`
  await until(`${spec.slug} ${spec.version} offered by the signed list`, async () => {
    const all = (await list()).split('\n').filter(Boolean).map((part) => JSON.parse(part));
    return all.some((part) => (part.projects ?? []).some((p) => p.release?.mv === id || p.beta?.mv === id))
      && !all.some((part) => (part.revoked ?? []).some((r) => r.mv === id));
  });
  // the same bytes, for a test that brings them from elsewhere
  const copy = path.join(dir, `${sha}-${file.name}`);
  writeFileSync(copy, file.bytes);
  return { project: project.id, slug: spec.slug, version: id, sha256: sha, size: file.bytes.length, file: copy, optional: extras.map((x) => x.sha) };
}

// ---- what the tests ask for -------------------------------------------------------------------------------------------
const actions = {
  publish,
  withdraw: async ({ slug, version }) => {
    ok(await api('POST', `/mod-versions/${version}/withdraw`, { token: projects.get(slug).token, body: {} }), 'withdraw');
    // a withdrawn version moves to the list's `revoked`
    let text = '';
    await until('the list naming it as withdrawn', async () => (text = await list()).split('\n').filter(Boolean)
      .some((part) => (JSON.parse(part).revoked ?? []).some((r) => r.mv === version && r.why === 'withdrawn')))
      .catch((e) => { throw new Error(`${e.message}\nthe list: ${text.slice(0, 1500)}`); });
    return {};
  },
  quarantine: async ({ version, sha256: file }) => {
    await staff(`/mod-versions/${version}/quarantine`, {});
    await until('the list naming it as pulled', async () => { const l = await list(); return l.includes(version) && l.includes(file); }, 8000)
      .catch(async () => { await staff(`/mod-versions/${version}/keep`, {}); await until('the list naming its file', async () => (await list()).includes(file)); });
    return {};
  },
  transfer: async ({ slug }) => {
    const project = projects.get(slug);
    const to = await account(`Heir ${slug}`);
    ok(await api('GET', '/me/tokens', { cookie: to.session }), 'the new owner signs in');
    const before = await list();
    await staff(`/projects/${project.id}/transfer`, { to: { user: to.id } });
    // the site writes a change of owner into the list with its next sweep: every 10 minutes, and when it starts
    await start();
    project.token = ok(await api('POST', '/me/tokens', { cookie: to.session, body: { name: 'e2e', scopes: ['projects:read', 'projects:write', 'versions:write', 'versions:publish'] } }), "the new owner's token").token;
    await until('the list with its new owner', async () => (await list()).replace(/"(seq|generated)":\d+/g, '') !== before.replace(/"(seq|generated)":\d+/g, ''));
    return {};
  },
  // the author's title and line about optional files that are out already: the record is signed again with the next `rev`
  describe: async ({ slug, version, files }) => {
    const entry = async () => (await list()).split('\n').filter(Boolean).flatMap((part) => JSON.parse(part).projects ?? []).map((p) => p.release).find((r) => r?.mv === version);
    const before = (await entry())?.rev ?? 0;
    ok(await api('PATCH', `/mod-versions/${version}`, { token: projects.get(slug).token, body: { files } }), 'describe');
    await until('the list naming the changed record', async () => ((await entry())?.rev ?? 0) > before);
    return { rev: (await entry()).rev };
  },
  bundling: async ({ slug, packs }) => {
    const project = projects.get(slug);
    ok(await api('PUT', `/projects/${project.id}/bundling`, { token: project.token, body: { packs } }), 'bundling');
    await until('the list with the word', async () => (await list()).includes('"packs":"none"') === (packs === 'none'));
    return {};
  },
  restart: async (body) => { await start(body); return {}; },
  // the kinds of mods and the game's builds, by the service's own command: a new database has none
  seeds: async () => {
    execFileSync(process.execPath, [path.join(svc, 'src/backfill.mjs'), '--seeds'], { env: { PATH: process.env.PATH, CRUCIBLE_ENV_FILE: path.join(dir, 'crucible.env') } });
    return {};
  },
  fault: async (f) => { faults.push({ times: 1, ...f }); return {}; },
  faults: async () => ({ left: faults.reduce((n, f) => n + f.times, 0) }),
  clear: async () => { faults = []; return {}; },
  requests: async ({ since = 0 }) => ({ next: asked.length, requests: asked.slice(since).filter((r) => /^kiln/i.test(r.ua)) }),
  session: async ({ name }) => ({ session: (await account(name)).session }),
  list: async () => ({ text: await list() }),
  // the launcher's pages in a browser; the test that asks answers their commands at `at`
  page: async ({ at }) => {
    const r = await run('bun', ['x', 'playwright', 'test', 'tests/site-browse-real.spec.ts'], { cwd: path.join(repo, 'launcher'), env: { ...process.env, KILN_BROWSE_REAL: at }, limitMs: 240_000 });
    return { code: r.code, out: r.out.slice(-9000) };
  },
};
const control = http.createServer((req, res) => {
  const chunks = [];
  req.on('data', (c) => chunks.push(c));
  req.on('end', async () => {
    let out, status = 200;
    try {
      const name = req.url.slice(1);
      if (!actions[name]) throw new Error(`no action ${name}`);
      out = await actions[name](JSON.parse(Buffer.concat(chunks).toString('utf8') || '{}'));
    } catch (e) { status = 500; out = { error: String(e?.message ?? e) }; }
    res.writeHead(status, { 'content-type': 'application/json' });
    res.end(JSON.stringify(out));
  });
});
await new Promise((r) => control.listen(0, '127.0.0.1', r));

// ---- the tests ---------------------------------------------------------------------------------------------------------
const run = (command, args, options) => new Promise((resolve) => {
  // spawn, never spawnSync: the relay, the proxy and the control server answer from this process's event loop
  const c = spawn(command, args, options);
  let out = '';
  let stdout = '';
  const limit = options.limitMs && setTimeout(() => { out += `\nkilled: still running after ${options.limitMs / 1000} s\n`; c.kill('SIGKILL'); }, options.limitMs);
  c.stdout?.on('data', (d) => { out += d; stdout += d; });
  c.stderr?.on('data', (d) => { out += d; });
  c.on('close', (code) => { clearTimeout(limit); resolve({ code: code ?? 1, out, stdout }); });
  c.on('error', (e) => resolve({ code: 1, out: String(e), stdout }));
});
say('building the launcher\'s tests');
const built = await run('cargo', ['test', '--locked', '--no-fail-fast', '-p', 'kiln-launcher-update', '--features', 'kiln-launcher-lib/sfi', '--lib', '--no-run', '--message-format=json'], { cwd: repo, env: process.env });
let binary = null;
const errors = [];
for (const line of built.stdout.split('\n')) {
  if (!line.startsWith('{')) continue;
  const msg = JSON.parse(line);
  // (the library's crate type is rlib, so its kind is not "lib": found by its name)
  if (msg.reason === 'compiler-artifact' && msg.executable && msg.profile?.test && msg.target.name === 'kiln_launcher_update') binary = msg.executable;
  if (msg.reason === 'compiler-message' && msg.message.level === 'error') errors.push(msg.message.rendered);
}
if (built.code !== 0 || !binary) {
  console.error(errors.slice(0, 12).join('\n') || built.out.split('\n').filter((l) => !l.startsWith('{')).slice(-40).join('\n'));
  process.exit(1);
}
say('built');
const listed = await run(binary, ['--list', '--ignored'], { cwd: path.join(repo, 'launcher', 'src-tauri') });
const tests = [...listed.out.matchAll(/^(site::e2e::(?:[a-z_]+::)?(s\d\d)[a-z0-9_]*): test$/gm)].map((x) => ({ name: x[1], scenario: x[2] }))
  .filter((t) => (!only.length || only.includes(t.scenario)) && (pages || t.scenario !== 's18')).sort((a, b) => a.scenario.localeCompare(b.scenario) || a.name.localeCompare(b.name));
if (!tests.length) { console.error('no end-to-end test found'); process.exit(1); }
if (!pages) say('left out: s18, the pages in a browser (--page)');
const results = [];
for (const test of tests) {
  const data = path.join(dir, `data-${test.scenario}`);
  const home = path.join(dir, `home-${test.scenario}`);
  mkdirSync(data, { recursive: true });
  mkdirSync(home, { recursive: true });
  faults = [];
  player = `198.51.100.${results.length + 1}`;
  await freshSite(test.scenario);
  const spec = `api=${apiOrigin}/kiln/crucible/api/v1 cdn=${here.cdn} key=${packKey.publicKey} catalog=${catalogKey} catalog-api=${modOrigin}/api/v1`;
  const env = { ...process.env, HOME: home, USERPROFILE: home, XDG_CONFIG_HOME: path.join(home, 'config'), XDG_DATA_HOME: path.join(home, 'data'),
    KILN_DATA_DIR: data, KILN_CRUCIBLE_DEV: spec, KILN_E2E_CONTROL: `127.0.0.1:${control.address().port}`, KILN_NO_KEYRING: '1',
    HTTP_PROXY: 'http://127.0.0.1:9', HTTPS_PROXY: 'http://127.0.0.1:9', ALL_PROXY: 'http://127.0.0.1:9', NO_PROXY: '127.0.0.1,localhost' };
  const at = Date.now();
  const from = asked.length;
  say(`run  ${test.name.split('::').pop()}`);
  const r = await run(binary, ['--exact', test.name, '--ignored', '--nocapture', '--test-threads=1'], { cwd: path.join(repo, 'launcher', 'src-tauri'), env, limitMs: test.scenario === 's18' ? 330_000 : 90_000 });
  const passed = r.code === 0 && /test result: ok\. 1 passed/.test(r.out);
  results.push({ name: test.name.split('::').pop(), passed, s: ((Date.now() - at) / 1000).toFixed(1) });
  say(`${passed ? 'ok  ' : 'FAIL'} ${test.name.split('::').pop()} (${results.at(-1).s}s)`);
  const lines = r.out.split('\n');
  // (the first note of a test stands on the line cargo starts with the test's name)
  const notes = lines.flatMap((l) => /\bnote (?!:).*$/.exec(l)?.[0].slice(0, 1200) ?? []);
  if (notes.length) console.log(notes.join('\n'));
  if (!passed) {
    const died = lines.findIndex((l) => l.includes('panicked at'));
    if (died >= 0) console.log(lines.slice(died, died + 3).map((l) => l.slice(0, 600)).join('\n'));
    console.log(lines.filter((l) => !/^running |^\s*$|^test |^failures|^FAILED|RUST_BACKTRACE/.test(l)).slice(-12).map((l) => l.slice(0, 1500)).join('\n'));
    console.log(`what the launcher asked (last ${Math.min(30, asked.length - from)}):`);
    console.log(asked.slice(from).filter((q) => /^kiln/i.test(q.ua)).slice(-30).map((q) => `  ${q.side} ${q.method} ${q.status}${q.cut ? ' cut' : ''} ${q.path.slice(0, 110)}`).join('\n'));
  }
}
const failed = results.filter((r) => !r.passed);
console.log(`\nscenarios against the local site: ${results.length - failed.length} of ${results.length} tests passed`);
if (troubles.length) console.log(`what the stand-ins had trouble with:\n${troubles.slice(0, 12).join('\n')}`);
if (failed.length) console.log(`service's last lines:\n${serviceLog.slice(-15).join('\n')}`);
stopping = true;
control.close();
apiProxy.closeAllConnections(); apiProxy.close();
cdnProxy.closeAllConnections(); cdnProxy.close();
await relay.close();
await openRouter.close();
cleanup();
process.exit(failed.length ? 1 : 0);
