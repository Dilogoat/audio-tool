import { once } from 'node:events';
import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { pipeline } from 'node:stream/promises';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { Allowlist, AuthError, beginLogin, finishLogin } from './auth.js';
import { loadConfig } from './config.js';
import { EXTENSIONS, InputError, applyEdits, chaptersText, parseEdits, parseOptions, parsePublish } from './options.js';
import { Store } from './store.js';
import { Worker } from './worker.js';

const PUBLIC_DIR = fileURLToPath(new URL('../public/', import.meta.url));
const TYPES = {
  '.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8', '.css': 'text/css; charset=utf-8',
  '.svg': 'image/svg+xml', '.woff2': 'font/woff2', '.json': 'application/json',
};
// What the browser may fetch from a finished job: [file, type, download suffix].
const RESULTS = {
  wav: ['source.polished.wav', 'audio/wav', '.polished.wav'],
  mp3: ['source.polished.mp3', 'audio/mpeg', '.polished.mp3'],
  before: ['source.before.mp3', 'audio/mpeg', null],
  peaks: ['source.peaks.json', 'application/json', null],
  report: ['source.report.json', 'application/json', '.report.json'],
  session: ['source.audiotool.json', 'application/json', null],
  // Captions and text that match the finished audio, after any cuts.
  srt: ['source.polished.srt', 'application/x-subrip; charset=utf-8', '.srt'],
  vtt: ['source.polished.vtt', 'text/vtt; charset=utf-8', '.vtt'],
  txt: ['source.polished.txt', 'text/plain; charset=utf-8', '.txt'],
};
// Words from a transcription, carried into every job made from that one.
const WORD_FILES = ['source.transcript.json', 'source.srt', 'source.vtt', 'source.transcript.txt'];
const COVER_BYTES = 2 * 1024 ** 2;
const SECURITY_HEADERS = {
  'Content-Security-Policy': "default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self' data:; font-src 'self'; media-src 'self'; connect-src 'self'; form-action 'self'; base-uri 'none'; frame-ancestors 'none'",
  'X-Content-Type-Options': 'nosniff',
  'X-Frame-Options': 'DENY',
  'Referrer-Policy': 'same-origin',
  'Cross-Origin-Opener-Policy': 'same-origin',
  'Cross-Origin-Resource-Policy': 'same-origin',
  'Permissions-Policy': 'camera=(), microphone=(), geolocation=(), payment=(), usb=()',
};

class HttpError extends Error {
  constructor(status, message) {
    super(message);
    this.status = status;
  }
}

export function createApp(config) {
  const store = new Store(config.dataDir);
  store.recover();
  const allowlist = new Allowlist(config.allowlistPath);
  const worker = new Worker(config, store);
  const uploading = new Set(); // addresses with an upload in progress

  const SESSION = config.secure ? '__Host-roomtone' : 'roomtone';
  const FLOW = config.secure ? '__Host-roomtone-login' : 'roomtone-login';
  const cookie = (name, value, maxAge) =>
    `${name}=${value}; Path=/; HttpOnly; SameSite=Lax; Max-Age=${maxAge}${config.secure ? '; Secure' : ''}`;

  const isAdmin = (email) => config.adminEmails.has(email);
  const allowed = (email) => isAdmin(email) || store.isInvited(email) || allowlist.has(email);
  function currentUser(req) {
    const token = cookies(req)[SESSION];
    const session = token && store.getSession(token);
    return session && allowed(session.email) ? session : null;
  }

  function jobView(job) {
    const view = {
      id: job.id, name: job.name, status: job.status, bytes: job.bytes, options: JSON.parse(job.options),
      task: job.task, parent: job.parent, lane: job.lane,
      createdAt: job.created_at, startedAt: job.started_at, finishedAt: job.finished_at, error: job.error,
      expiresAt: ['done', 'failed'].includes(job.status) ? job.expires_at : null,
      summary: job.summary ? JSON.parse(job.summary) : null,
    };
    if (job.status === 'queued') view.ahead = store.aheadOf(job);
    if (job.status === 'running') Object.assign(view, worker.progressOf(job.id) ?? { stage: null });
    return view;
  }

  function invitesView() {
    return {
      owners: [...config.adminEmails].sort(),
      invited: store.listInvites(),
      signInUrl: `${config.origin}/app/`,
    };
  }

  function checkRoom(email, bytes) {
    if (store.countJobs(email, ['queued', 'running', 'uploading']) >= config.maxWaitingPerUser) {
      throw new HttpError(429, `You already have ${config.maxWaitingPerUser} files waiting. Let one finish first.`);
    }
    if (store.countJobs(email, ['uploading', 'queued', 'running', 'done', 'failed']) >= config.maxJobsPerUser) {
      throw new HttpError(429, `You can keep ${config.maxJobsPerUser} results at a time. Delete one first.`);
    }
    const disk = fs.statfsSync(config.dataDir);
    // Leave room for this upload, its results and the temporary audio of a run.
    if (disk.bavail * disk.bsize - bytes * 2 < config.minFreeBytes + config.scratchBytes) {
      throw new HttpError(507, 'The server is short of disk space. Delete old results or try again later.');
    }
  }

  async function upload(req, user, url) {
    const name = cleanName(url.searchParams.get('name'));
    const ext = path.extname(name).slice(1).toLowerCase();
    if (!EXTENSIONS.has(ext)) {
      throw new HttpError(415, 'That file type is not supported. Use WAV, MP3, FLAC, OGG, Opus, AIFF, CAF or W64.');
    }
    const options = parseOptions(url.searchParams.get('options'));
    if (options.transcribe && !config.whisperModel) throw new HttpError(400, 'Transcription is not available on this server.');
    const bytes = Number(req.headers['content-length']);
    if (!Number.isInteger(bytes) || bytes <= 0) throw new HttpError(411, 'The file is empty.');
    if (bytes > config.maxUploadBytes) {
      throw new HttpError(413, `That file is over the ${Math.round(config.maxUploadBytes / 1024 ** 2)} MB limit.`);
    }
    if (uploading.has(user.email)) throw new HttpError(429, 'Another upload is still running.');
    checkRoom(user.email, bytes);

    uploading.add(user.email);
    const id = store.createJob({
      email: user.email, name: path.basename(name, path.extname(name)), ext, status: 'uploading', options, bytes,
      retentionMs: config.retentionMs, lane: options.transcribe ? 'slow' : 'fast',
    });
    try {
      // Node enforces content-length, so no more than `bytes` can arrive.
      await pipeline(req, fs.createWriteStream(path.join(store.jobDir(id), `source.${ext}`), { mode: 0o600 }));
      store.setQueued(id, bytes);
    } catch (error) {
      store.deleteJob(id);
      throw error;
    } finally {
      uploading.delete(user.email);
    }
    worker.kick();
    return id;
  }

  // A new job from a finished one: the same upload, new settings, and the
  // reviewer's edits. Files it needs are hard-linked into its seed folder now,
  // so deleting the first job later does not matter.
  function derive(job, user, { options, task = 'polish', seed = () => {} }) {
    checkRoom(user.email, 0);
    const id = store.createJob({
      email: user.email, name: job.name, ext: job.ext, status: 'uploading', options, bytes: job.bytes,
      retentionMs: config.retentionMs, task, parent: job.id, lane: 'fast',
    });
    try {
      const dir = store.jobDir(id);
      // A hard link: the same audio without using the disk twice.
      fs.linkSync(path.join(store.jobDir(job.id), `source.${job.ext}`), path.join(dir, `source.${job.ext}`));
      fs.mkdirSync(path.join(dir, 'seed'));
      const lane = seed(dir, path.join(dir, 'seed')) ?? 'fast';
      store.setLane(id, lane);
      store.setQueued(id, job.bytes);
    } catch (error) {
      store.deleteJob(id);
      throw error;
    }
    worker.kick();
    return id;
  }

  function rerun(job, user, body) {
    const options = parseOptions(JSON.stringify(body?.options ?? null));
    const from = path.join(store.jobDir(job.id), 'out');
    const sessionFile = path.join(from, 'source.audiotool.json');
    const before = JSON.parse(job.options);
    let session = null;
    if (body.edits !== undefined) {
      if (job.status !== 'done' || !fs.existsSync(sessionFile)) throw new HttpError(409, 'This file has nothing to review yet.');
      session = JSON.parse(fs.readFileSync(sessionFile, 'utf8'));
      options.edits = parseEdits(body.edits, session.markers.length);
      applyEdits(session, options.edits);
    } else if (before.edits && job.status === 'done') {
      options.edits = before.edits; // the decisions travel in the session file
    }
    const hasWords = job.status === 'done' && fs.existsSync(path.join(from, WORD_FILES[0]));
    if (hasWords) options.transcribe = true;
    if (options.transcribe && !hasWords && !config.whisperModel) throw new HttpError(400, 'Transcription is not available on this server.');
    return derive(job, user, {
      options,
      seed: (dir, seed) => {
        if (session) fs.writeFileSync(path.join(seed, 'source.audiotool.json'), JSON.stringify(session));
        else if (options.edits) fs.linkSync(sessionFile, path.join(seed, 'source.audiotool.json'));
        if (hasWords) {
          for (const name of WORD_FILES) {
            if (fs.existsSync(path.join(from, name))) fs.linkSync(path.join(from, name), path.join(seed, name));
          }
          return 'fast';
        }
        return options.transcribe ? 'slow' : 'fast';
      },
    });
  }

  function publish(job, user, body) {
    if (job.status !== 'done') throw new HttpError(409, 'This file is still being worked on');
    const summary = JSON.parse(job.summary);
    const details = parsePublish(body?.details ?? null, summary.durationSec - (summary.cuts?.removedSec ?? 0));
    const options = { ...JSON.parse(job.options), publish: details };
    if (!details.title) details.title = options.title || job.name;
    let cover = null;
    if (body.cover != null) {
      if (typeof body.cover !== 'string' || body.cover.length > Math.ceil(COVER_BYTES / 3) * 4) {
        throw new HttpError(413, 'The cover image must be 2 MB or less.');
      }
      cover = Buffer.from(body.cover, 'base64');
      const jpeg = cover[0] === 0xff && cover[1] === 0xd8 && cover[2] === 0xff;
      const png = cover.subarray(0, 8).equals(Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]));
      if (!jpeg && !png) throw new HttpError(415, 'The cover must be a JPEG or PNG image.');
      cover = { bytes: cover, name: jpeg ? 'cover.jpg' : 'cover.png' };
    }
    const from = path.join(store.jobDir(job.id), 'out');
    return derive(job, user, {
      options, task: 'publish',
      seed: (dir, seed) => {
        // Everything the finished job made, except the MP3 this one replaces.
        for (const name of fs.readdirSync(from)) {
          if (name !== 'source.polished.mp3') fs.linkSync(path.join(from, name), path.join(seed, name));
        }
        if (cover) fs.writeFileSync(path.join(dir, cover.name), cover.bytes, { mode: 0o600 });
        if (details.chapters.length) fs.writeFileSync(path.join(dir, 'chapters.txt'), chaptersText(details.chapters));
      },
    });
  }

  async function handle(req, res) {
    const url = new URL(req.url, config.origin);
    const route = `${req.method === 'HEAD' ? 'GET' : req.method} ${url.pathname}`;

    if (route === 'GET /api/health') return json(res, 200, { ok: true });
    if (route === 'GET /') return redirect(res, '/app/');
    if (route === 'GET /app') return redirect(res, '/app/');
    if (req.method !== 'GET' && req.method !== 'HEAD' && req.headers.origin !== config.origin) {
      throw new HttpError(403, 'Request came from another site');
    }

    if (route === 'GET /auth/google/login') {
      if (config.devLoginEmail) {
        const token = store.createSession(config.devLoginEmail, config.devLoginEmail, 1);
        return redirect(res, '/app/', [cookie(SESSION, token, 86400)]);
      }
      const { url: target, cookie: flow } = beginLogin(config);
      return redirect(res, target, [cookie(FLOW, flow, 600)]);
    }
    if (route === 'GET /auth/google/callback') {
      const clear = cookie(FLOW, '', 0);
      try {
        const who = await finishLogin(config, url.searchParams, cookies(req)[FLOW]);
        if (!allowed(who.email)) throw new AuthError('denied');
        const token = store.createSession(who.email, who.name, config.sessionDays);
        return redirect(res, '/app/', [clear, cookie(SESSION, token, config.sessionDays * 86400)]);
      } catch (error) {
        if (!(error instanceof AuthError)) console.error('sign-in:', error);
        const reason = error instanceof AuthError ? error.message : 'google';
        return redirect(res, `/app/?signin=${reason}`, [clear]);
      }
    }
    if (route === 'POST /auth/logout') {
      const token = cookies(req)[SESSION];
      if (token) store.deleteSession(token);
      res.writeHead(204, { 'Set-Cookie': cookie(SESSION, '', 0) }).end();
      return;
    }

    if (url.pathname.startsWith('/api/')) {
      const user = currentUser(req);
      if (!user) throw new HttpError(401, 'Sign in first');
      if (route === 'GET /api/me') {
        return json(res, 200, {
          email: user.email, name: user.name, admin: isAdmin(user.email),
          limits: {
            uploadBytes: config.maxUploadBytes, minutes: config.maxMinutes,
            retentionHours: config.retentionMs / 3600_000, extensions: [...EXTENSIONS],
            transcribe: Boolean(config.whisperModel), coverBytes: COVER_BYTES,
          },
        });
      }
      if (url.pathname === '/api/invites' || url.pathname.startsWith('/api/invites/')) {
        if (!isAdmin(user.email)) throw new HttpError(403, 'Only the owners can invite people');
        if (route === 'GET /api/invites') return json(res, 200, invitesView());
        if (route === 'POST /api/invites') {
          const email = cleanEmail((await readJson(req)).email);
          if (isAdmin(email)) throw new HttpError(409, 'That address is an owner and can already sign in.');
          if (!store.addInvite(email, user.email)) throw new HttpError(409, 'That address is already invited.');
          return json(res, 201, invitesView());
        }
        const target = req.method === 'DELETE' && decodeURIComponent(url.pathname.slice('/api/invites/'.length));
        if (target) {
          if (!store.removeInvite(target.toLowerCase())) throw new HttpError(404, 'That address is not invited.');
          return json(res, 200, invitesView());
        }
        throw new HttpError(404, 'Not found');
      }
      if (route === 'GET /api/jobs') return json(res, 200, store.listJobs(user.email).map(jobView));
      if (route === 'POST /api/jobs') return json(res, 201, { id: await upload(req, user, url) });

      const match = url.pathname.match(/^\/api\/jobs\/([0-9a-f]{24})(?:\/(rerun|publish|files\/([a-z0-9]+)))?$/);
      const job = match && store.getJob(match[1], user.email);
      if (!job) throw new HttpError(404, 'Not found');
      const action = match[2];
      if (!action && req.method === 'GET') return json(res, 200, jobView(job));
      if (!action && req.method === 'DELETE') {
        worker.cancel(job.id);
        store.deleteJob(job.id);
        res.writeHead(204).end();
        return;
      }
      if (action === 'rerun' && req.method === 'POST') {
        if (!['done', 'failed'].includes(job.status)) throw new HttpError(409, 'This file is still being worked on');
        return json(res, 201, { id: rerun(job, user, await readJson(req, 1024 ** 2)) });
      }
      if (action === 'publish' && req.method === 'POST') {
        return json(res, 201, { id: publish(job, user, await readJson(req, 3 * 1024 ** 2)) });
      }
      const result = Object.hasOwn(RESULTS, match[3] ?? '') ? RESULTS[match[3]] : null;
      if (result && job.status === 'done' && ['GET', 'HEAD'].includes(req.method)) {
        const [file, type, suffix] = result;
        const headers = { 'Content-Type': type, 'Cache-Control': 'private, no-store' };
        if (suffix && url.searchParams.has('download')) headers['Content-Disposition'] = attachment(job.name + suffix);
        return sendFile(req, res, path.join(store.jobDir(job.id), 'out', file), headers);
      }
      throw new HttpError(404, 'Not found');
    }

    if (req.method === 'GET' || req.method === 'HEAD') {
      const name = url.pathname === '/app/' ? 'index.html' : url.pathname.replace(/^\/app\//, '');
      // Only plain names one or two levels deep; no dots means no traversal.
      if (url.pathname.startsWith('/app/') && /^(fonts\/)?[\w-]+\.[a-z0-9]+$/i.test(name)) {
        const cache = name.startsWith('fonts/') ? 'public, max-age=31536000, immutable' : 'no-cache';
        const type = TYPES[path.extname(name)] ?? 'application/octet-stream';
        return sendFile(req, res, path.join(PUBLIC_DIR, name), { 'Content-Type': type, 'Cache-Control': cache });
      }
    }
    throw new HttpError(404, 'Not found');
  }

  const server = http.createServer((req, res) => {
    for (const [name, value] of Object.entries(SECURITY_HEADERS)) res.setHeader(name, value);
    handle(req, res).catch((error) => {
      const known = error instanceof HttpError || error instanceof InputError;
      if (!known && error.code !== 'ERR_STREAM_PREMATURE_CLOSE' && error.code !== 'ECONNRESET') console.error(error);
      if (res.headersSent || res.destroyed) return res.destroy();
      // Refusing an upload without reading it: close, or the client keeps sending.
      if (!req.complete) res.setHeader('Connection', 'close');
      json(res, error.status ?? (known ? 400 : 500), { error: known ? error.message : 'Something went wrong on the server.' });
    });
  });
  server.requestTimeout = 2 * 3600_000; // slow uplinks need time for a big WAV
  server.headersTimeout = 30_000;

  const sweep = () => {
    store.deleteExpired();
    store.pruneSessions();
  };
  sweep();
  const timer = setInterval(sweep, 10 * 60_000);
  timer.unref();
  worker.kick();

  return {
    server, store, worker,
    async listen() {
      server.listen(config.port, config.host);
      await once(server, 'listening');
      return server.address().port;
    },
    close() {
      clearInterval(timer);
      worker.stop();
      server.closeAllConnections();
      server.close();
      store.close();
    },
  };
}

function cookies(req) {
  const out = {};
  for (const part of (req.headers.cookie ?? '').split(';')) {
    const at = part.indexOf('=');
    if (at > 0) out[part.slice(0, at).trim()] = part.slice(at + 1).trim();
  }
  return out;
}

// JSON bodies (invites, edits, publish details); uploads stream separately.
async function readJson(req, max = 4096) {
  if (!/^application\/json\b/.test(req.headers['content-type'] ?? '')) throw new HttpError(415, 'Expected JSON');
  const chunks = [];
  let size = 0;
  for await (const chunk of req) {
    size += chunk.length;
    if (size > max) throw new HttpError(413, 'Too much data');
    chunks.push(chunk);
  }
  let body;
  try {
    body = JSON.parse(Buffer.concat(chunks).toString('utf8'));
  } catch {
    throw new HttpError(400, 'Expected JSON');
  }
  if (body === null || typeof body !== 'object' || Array.isArray(body)) throw new HttpError(400, 'Expected a JSON object');
  return body;
}

function cleanEmail(raw) {
  const email = typeof raw === 'string' ? raw.trim().toLowerCase() : '';
  if (email.length > 254 || !/^[^\s@,;<>"]+@[^\s@,;<>"]+\.[a-z]{2,}$/.test(email)) {
    throw new HttpError(400, 'That does not look like an email address.');
  }
  return email;
}

function cleanName(raw) {
  const name = (raw ?? '').replace(/[\u0000-\u001f\u007f]/g, '').split(/[\\/]/).pop().trim();
  if (!name || name.length > 200) throw new HttpError(400, 'The file needs a name under 200 characters');
  return name;
}

function attachment(name) {
  const ascii = name.replace(/[^\x20-\x7e]|["\\%]/g, '_');
  const utf8 = encodeURIComponent(name).replace(/['()*]/g, (c) => `%${c.charCodeAt(0).toString(16).toUpperCase()}`);
  return `attachment; filename="${ascii}"; filename*=UTF-8''${utf8}`;
}

function json(res, status, body) {
  res.writeHead(status, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store' }).end(JSON.stringify(body));
}

function redirect(res, location, setCookies = []) {
  res.writeHead(302, { Location: location, 'Cache-Control': 'no-store', ...(setCookies.length ? { 'Set-Cookie': setCookies } : {}) }).end();
}

// Byte ranges let the browser's audio player seek without fetching everything.
async function sendFile(req, res, file, headers) {
  let handle;
  try {
    handle = await fs.promises.open(file);
  } catch {
    throw new HttpError(404, 'Not found');
  }
  const { size } = await handle.stat();
  let start = 0;
  let end = size - 1;
  let status = 200;
  const range = req.headers.range?.match(/^bytes=(\d*)-(\d*)$/);
  if (range && (range[1] || range[2])) {
    if (range[1]) {
      start = Number(range[1]);
      if (range[2]) end = Math.min(end, Number(range[2]));
    } else {
      start = Math.max(0, size - Number(range[2]));
    }
    if (start > end) {
      await handle.close();
      res.writeHead(416, { 'Content-Range': `bytes */${size}` }).end();
      return;
    }
    status = 206;
    headers = { ...headers, 'Content-Range': `bytes ${start}-${end}/${size}` };
  }
  res.writeHead(status, { ...headers, 'Accept-Ranges': 'bytes', 'Content-Length': Math.max(0, end - start + 1) });
  if (req.method === 'HEAD' || size === 0) {
    await handle.close();
    res.end();
    return;
  }
  await pipeline(handle.createReadStream({ start, end }), res);
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const config = loadConfig();
  const app = createApp(config);
  const port = await app.listen();
  console.log(`roomtone web app on ${config.origin} (port ${port})`);
  for (const signal of ['SIGTERM', 'SIGINT']) {
    process.on(signal, () => {
      app.close();
      process.exit(0);
    });
  }
}
