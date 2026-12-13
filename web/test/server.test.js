// End-to-end over HTTP, with a stand-in for Google and a stand-in engine.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import { after, before, test } from 'node:test';
import { checkClaims, seal, unseal } from '../src/auth.js';
import { loadConfig } from '../src/config.js';
import { InputError, engineArgs, parseOptions } from '../src/options.js';
import { createApp } from '../src/server.js';

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'roomtone-web-'));
const allowlist = path.join(dir, 'allowed.txt');
const OPTIONS = { level: true, lufs: -16 };
let app;
let base;
let google;
let claims; // what "Google" says next

// Posix only: a Node script as the engine. Behaviour depends on the upload.
const engine = path.join(dir, 'engine');
fs.writeFileSync(engine, `#!${process.execPath}
const fs = require('fs'), path = require('path');
const [, , , input, , out] = process.argv;
const body = fs.readFileSync(input, 'utf8');
if (body.startsWith('bad')) { console.error('Failed to open audio file: nope'); process.exit(1); }
if (body.startsWith('slow')) { setInterval(() => {}, 1000); return; }
console.log('@stage denoise');
const l = { integrated_lufs: -20, true_peak_dbtp: -3, loudness_range_lu: 5 };
fs.writeFileSync(path.join(out, 'source.report.json'), JSON.stringify({ duration_sec: 60, sample_rate: 44100, counts: {},
  env: Object.keys(process.env), polish: { channels: 2, loudness_before: l, loudness_after: l, stages_run: [], clipping: { repaired: 0 },
  hum: { detected: false }, plosives_suppressed: 0, clicks: { repaired: 0 }, noise_floor_dbfs: { before: -60, after: -70 }, breaths_filled_with_room_tone: 0 } }));
fs.writeFileSync(path.join(out, 'source.polished.mp3'), '0123456789');
`, { mode: 0o755 });

before(async () => {
  google = http.createServer((req, res) => {
    const body = Buffer.from(JSON.stringify(claims)).toString('base64url');
    res.end(JSON.stringify({ id_token: `x.${body}.x` }));
  }).listen(0);
  fs.writeFileSync(allowlist, '# friends\nAda@Example.com\nbob@example.com\n');
  const config = loadConfig({
    PUBLIC_URL: 'http://localhost:1', GOOGLE_CLIENT_ID: 'client', GOOGLE_CLIENT_SECRET: 'secret',
    DATA_DIR: path.join(dir, 'data'), ALLOWED_EMAILS_FILE: allowlist, ENGINE_PATH: engine,
    ADMIN_EMAILS: 'Owner@Example.com', MAX_UPLOAD_MB: '1', MIN_FREE_GB: '0.001', SCRATCH_GB: '0.1',
  });
  config.port = 0;
  config.host = '127.0.0.1';
  config.google.tokenUrl = `http://127.0.0.1:${google.address().port}/token`;
  app = createApp(config);
  base = `http://127.0.0.1:${await app.listen()}`;
});
after(() => {
  app.close();
  google.close();
  fs.rmSync(dir, { recursive: true, force: true });
});

const call = (url, { cookie, ...init } = {}) =>
  fetch(base + url, { redirect: 'manual', ...init, headers: { origin: 'http://localhost:1', ...(cookie && { cookie }), ...init.headers } });

async function signIn(email, change = {}) {
  const start = await call('/auth/google/login');
  const flow = start.headers.get('set-cookie').split(';')[0];
  const query = new URL(start.headers.get('location')).searchParams;
  claims = {
    iss: 'https://accounts.google.com', aud: 'client', nonce: query.get('nonce'), exp: Date.now() / 1000 + 600,
    email, email_verified: true, name: 'Someone', ...change,
  };
  const end = await call(`/auth/google/callback?code=c&state=${query.get('state')}`, { cookie: flow });
  const session = end.headers.getSetCookie().map((c) => c.split(';')[0]).find((c) => /^roomtone=./.test(c));
  return { session, location: end.headers.get('location') };
}
const submit = (cookie, body = 'ok', name = 'ep 1.wav', options = OPTIONS) =>
  call(`/api/jobs?${new URLSearchParams({ name, options: JSON.stringify(options) })}`, { method: 'POST', cookie, body });
async function settled(cookie, id) {
  for (let i = 0; i < 100; i++) {
    const job = await (await call(`/api/jobs/${id}`, { cookie })).json();
    if (['done', 'failed'].includes(job.status)) return job;
    await new Promise((r) => setTimeout(r, 50));
  }
  throw new Error('job never finished');
}

test('everything under /api needs a session', async () => {
  for (const url of ['/api/me', '/api/jobs', '/api/jobs/000000000000000000000000/files/wav']) {
    assert.equal((await call(url)).status, 401);
  }
  assert.equal((await submit('roomtone=forged')).status, 401);
  assert.equal((await call('/api/health')).status, 200);
});

test('listed addresses get in, whatever the case; others do not', async () => {
  assert.ok((await signIn('ada@example.com')).session);
  const stranger = await signIn('eve@example.com');
  assert.equal(stranger.session, undefined);
  assert.equal(stranger.location, '/app/?signin=denied');
});

test('tokens that are not ours are refused', async () => {
  for (const change of [{ aud: 'other' }, { nonce: 'other' }, { exp: 1 }, { iss: 'https://evil.example' }, { email_verified: false }]) {
    assert.equal((await signIn('ada@example.com', change)).session, undefined, JSON.stringify(change));
  }
  assert.throws(() => checkClaims({}, 'client', undefined));
});

test('a callback without the cookie that started it is refused', async () => {
  const response = await call('/auth/google/callback?code=c&state=x');
  assert.equal(response.headers.get('location'), '/app/?signin=expired');
  const sealed = seal({ exp: Date.now() + 1000 });
  assert.ok(unseal(sealed));
  assert.equal(unseal(`x${sealed}`), null);
  assert.equal(unseal(seal({ exp: 1 })), null);
});

test('owners invite and remove people; nobody else can', async () => {
  const owner = (await signIn('owner@example.com')).session;
  const ada = (await signIn('ada@example.com')).session;
  assert.equal((await (await call('/api/me', { cookie: owner })).json()).admin, true);
  assert.equal((await (await call('/api/me', { cookie: ada })).json()).admin, false);
  const invite = (cookie, email) => call('/api/invites', { method: 'POST', cookie, body: JSON.stringify({ email }) });

  assert.equal((await invite(ada, 'carol@example.com')).status, 403);
  assert.equal((await call('/api/invites', { cookie: ada })).status, 403);
  assert.equal((await signIn('carol@example.com')).session, undefined);

  assert.equal((await invite(owner, ' Carol@Example.com ')).status, 201);
  assert.equal((await invite(owner, 'carol@example.com')).status, 409);
  assert.equal((await invite(owner, 'owner@example.com')).status, 409);
  for (const bad of ['', 'carol', 'a@b', 'a b@c.com', 'x'.repeat(250) + '@e.com']) assert.equal((await invite(owner, bad)).status, 400, bad);
  assert.equal((await call('/api/invites', { method: 'POST', cookie: owner, body: '{' })).status, 400);
  assert.equal((await call('/api/invites', { method: 'POST', cookie: owner, body: JSON.stringify({ email: 'z@e.com' }), headers: { origin: 'https://evil.example' } })).status, 403);

  const list = await (await call('/api/invites', { cookie: owner })).json();
  assert.deepEqual(list.owners, ['owner@example.com']);
  assert.deepEqual(list.invited.map((i) => i.email), ['carol@example.com']);

  const carol = (await signIn('carol@example.com')).session;
  assert.equal((await call('/api/me', { cookie: carol })).status, 200);
  assert.equal((await call('/api/invites/carol%40example.com', { method: 'DELETE', cookie: ada })).status, 403);
  assert.equal((await call('/api/invites/carol%40example.com', { method: 'DELETE', cookie: owner })).status, 200);
  assert.equal((await call('/api/me', { cookie: carol })).status, 401);
  assert.equal((await signIn('carol@example.com')).session, undefined);
  assert.equal((await call('/api/invites/carol%40example.com', { method: 'DELETE', cookie: owner })).status, 404);
});

test('removing an address ends its session', async () => {
  const { session } = await signIn('bob@example.com');
  assert.equal((await call('/api/me', { cookie: session })).status, 200);
  const text = fs.readFileSync(allowlist, 'utf8');
  fs.writeFileSync(allowlist, 'ada@example.com\n');
  assert.equal((await call('/api/me', { cookie: session })).status, 401);
  fs.writeFileSync(allowlist, text);
});

test('signing out ends the session on the server', async () => {
  const { session } = await signIn('ada@example.com');
  await call('/auth/logout', { method: 'POST', cookie: session });
  assert.equal((await call('/api/me', { cookie: session })).status, 401);
});

test('a file goes through, and only its owner can reach it', async () => {
  const ada = (await signIn('ada@example.com')).session;
  const bob = (await signIn('bob@example.com')).session;
  const response = await submit(ada);
  assert.equal(response.status, 201);
  const { id } = await response.json();
  const job = await settled(ada, id);
  assert.equal(job.status, 'done');
  assert.equal(job.name, 'ep 1');

  const report = await (await call(`/api/jobs/${id}/files/report`, { cookie: ada })).json();
  assert.ok(report.env.includes('AUDIO_TOOL_SCRATCH_DIR'));
  assert.ok(!report.env.some((name) => name.startsWith('GOOGLE')), 'the engine must not see secrets');

  const part = await call(`/api/jobs/${id}/files/mp3?download`, { cookie: ada, headers: { range: 'bytes=2-4' } });
  assert.equal(part.status, 206);
  assert.equal(part.headers.get('content-range'), 'bytes 2-4/10');
  assert.match(part.headers.get('content-disposition'), /filename="ep 1\.polished\.mp3"/);
  assert.equal(await part.text(), '234');
  assert.equal((await call(`/api/jobs/${id}/files/mp3`, { cookie: ada, headers: { range: 'bytes=50-' } })).status, 416);
  assert.equal((await call(`/api/jobs/${id}/files/constructor`, { cookie: ada })).status, 404);

  for (const [url, method] of [['', 'GET'], ['', 'DELETE'], ['/files/mp3', 'GET'], ['/rerun', 'POST']]) {
    assert.equal((await call(`/api/jobs/${id}${url}`, { method, cookie: bob })).status, 404, `${method} ${url}`);
  }
  assert.deepEqual(await (await call('/api/jobs', { cookie: bob })).json(), []);

  // Run the same upload again, then delete the original: the copy survives.
  const again = await call(`/api/jobs/${id}/rerun?options=${encodeURIComponent(JSON.stringify(OPTIONS))}`, { method: 'POST', cookie: ada });
  const second = (await again.json()).id;
  assert.equal((await settled(ada, second)).status, 'done');
  assert.equal((await call(`/api/jobs/${id}`, { method: 'DELETE', cookie: ada })).status, 204);
  assert.ok(!fs.existsSync(app.store.jobDir(id)));
  assert.ok(fs.existsSync(path.join(app.store.jobDir(second), 'source.wav')));
  await call(`/api/jobs/${second}`, { method: 'DELETE', cookie: ada });
});

test('bad uploads are refused with a reason', async () => {
  const { session } = await signIn('ada@example.com');
  assert.equal((await submit(session, 'x', 'run.exe')).status, 415);
  assert.equal((await submit(session, '')).status, 411);
  assert.equal((await submit(session, 'x', 'a.wav', {})).status, 400);
  assert.equal((await submit(session, Buffer.alloc(1024 ** 2 + 1)).catch(() => ({ status: 413 }))).status, 413);
  const { id } = await (await submit(session, 'bad')).json();
  const job = await settled(session, id);
  assert.equal(job.status, 'failed');
  assert.match(job.error, /could not be read/);
  await call(`/api/jobs/${id}`, { method: 'DELETE', cookie: session });
});

test('one file runs at a time, the rest wait in line', async () => {
  const ada = (await signIn('ada@example.com')).session;
  const bob = (await signIn('bob@example.com')).session;
  const ids = [];
  for (const cookie of [ada, ada, bob]) ids.push((await (await submit(cookie, 'slow')).json()).id);
  const look = async (cookie, id) => (await call(`/api/jobs/${id}`, { cookie })).json();
  assert.equal((await look(ada, ids[0])).status, 'running');
  assert.equal((await look(ada, ids[1])).ahead, 1);
  assert.equal((await look(bob, ids[2])).ahead, 2);
  assert.equal((await submit(ada, 'slow')).status, 201);
  assert.equal((await submit(ada, 'slow')).status, 429);
  // Deleting the running one stops it and lets the next start.
  await call(`/api/jobs/${ids[0]}`, { method: 'DELETE', cookie: ada });
  for (let i = 0; i < 100 && (await look(ada, ids[1])).status !== 'running'; i++) await new Promise((r) => setTimeout(r, 20));
  assert.equal((await look(ada, ids[1])).status, 'running');
  for (const cookie of [ada, bob]) {
    for (const job of await (await call('/api/jobs', { cookie })).json()) {
      await call(`/api/jobs/${job.id}`, { method: 'DELETE', cookie });
    }
  }
});

test('writes from other sites are refused', async () => {
  const { session } = await signIn('ada@example.com');
  for (const origin of ['https://evil.example', 'null']) {
    assert.equal((await call('/api/jobs', { method: 'POST', cookie: session, headers: { origin } })).status, 403);
  }
});

test('pages cannot be used to read other files', async () => {
  for (const url of ['/app/..%2fsrc%2fserver.js', '/app/fonts/..%2f..%2fpackage.json', '/app/.env', '/src/server.js']) {
    assert.equal((await call(url)).status, 404, url);
  }
  const page = await call('/app/');
  assert.equal(page.status, 200);
  assert.match(page.headers.get('content-security-policy'), /script-src 'self'/);
});

test('old results are swept, waiting ones are not', () => {
  const make = (status) => {
    const id = app.store.createJob({ email: 'z', name: 'n', ext: 'wav', status: 'uploading', options: {}, bytes: 1, retentionMs: 1, now: 1 });
    if (status === 'failed') app.store.setFailed(id, 'x', 1);
    return id;
  };
  const old = make('failed');
  const waiting = make('uploading');
  assert.equal(app.store.deleteExpired(), 1);
  assert.ok(!fs.existsSync(app.store.jobDir(old)));
  assert.ok(fs.existsSync(app.store.jobDir(waiting)));
  app.store.deleteJob(waiting);
});

test('a restart requeues a job once, then gives up on it', () => {
  const id = app.store.createJob({ email: 'z', name: 'n', ext: 'wav', status: 'uploading', options: {}, bytes: 1, retentionMs: 1e9 });
  app.store.setRunning(id);
  app.store.recover();
  assert.equal(app.store.getJob(id, 'z').status, 'queued');
  app.store.setRunning(id);
  app.store.recover();
  assert.equal(app.store.getJob(id, 'z').status, 'failed');
  app.store.deleteJob(id);
});

test('settings only become known flags', () => {
  const config = { maxMinutes: 60 };
  const args = engineArgs('in.wav', 'out', parseOptions('{"lufs":-16,"denoiseDb":12,"title":"--out-dir\\n/etc"}'), config, 'ep');
  assert.equal(args[args.indexOf('--title') + 1], '--out-dir /etc');
  for (const bad of ['nope', '[]', 'null', '{"lufs":"-16; rm"}', '{"level":true,"bitrate":1}', '{"denoiseDb":99}', '{}']) {
    assert.throws(() => parseOptions(bad), InputError, bad);
  }
});

test('unsafe configuration does not start', () => {
  const google = { GOOGLE_CLIENT_ID: 'a', GOOGLE_CLIENT_SECRET: 'b' };
  assert.throws(() => loadConfig({}), /GOOGLE_CLIENT_ID/);
  assert.throws(() => loadConfig({ ...google, PUBLIC_URL: 'http://audio-tool.sytes.net' }), /https/);
  assert.throws(() => loadConfig({ DEV_LOGIN_EMAIL: 'a@b.c', PUBLIC_URL: 'https://audio-tool.sytes.net' }), /localhost/);
  assert.throws(() => loadConfig({ DEV_LOGIN_EMAIL: 'a@b.c', NODE_ENV: 'production' }), /localhost/);
});
