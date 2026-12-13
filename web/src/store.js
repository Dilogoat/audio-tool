import { createHash, randomBytes } from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import { DatabaseSync } from 'node:sqlite';

const hash = (token) => createHash('sha256').update(token).digest('hex');

export class Store {
  constructor(dataDir) {
    fs.mkdirSync(dataDir, { recursive: true });
    this.jobsDir = path.join(dataDir, 'jobs');
    fs.mkdirSync(this.jobsDir, { recursive: true });
    this.db = new DatabaseSync(path.join(dataDir, 'roomtone.db'));
    this.db.exec(`
      PRAGMA journal_mode = WAL;
      PRAGMA busy_timeout = 5000;
      CREATE TABLE IF NOT EXISTS sessions (
        token_hash TEXT PRIMARY KEY, email TEXT NOT NULL, name TEXT NOT NULL, expires_at INTEGER NOT NULL);
      CREATE TABLE IF NOT EXISTS jobs (
        id TEXT PRIMARY KEY, seq INTEGER NOT NULL, email TEXT NOT NULL, name TEXT NOT NULL, ext TEXT NOT NULL,
        status TEXT NOT NULL, options TEXT NOT NULL, bytes INTEGER NOT NULL, error TEXT, summary TEXT,
        attempts INTEGER NOT NULL DEFAULT 0, created_at INTEGER NOT NULL, started_at INTEGER, finished_at INTEGER,
        expires_at INTEGER NOT NULL);
      CREATE INDEX IF NOT EXISTS jobs_by_owner ON jobs(email, seq);
      CREATE INDEX IF NOT EXISTS jobs_by_status ON jobs(status, seq);
      CREATE TABLE IF NOT EXISTS invites (
        email TEXT PRIMARY KEY, invited_by TEXT NOT NULL, created_at INTEGER NOT NULL);
    `);
    // Columns added after the first release; the live database already exists.
    const columns = new Set(this.db.prepare('PRAGMA table_info(jobs)').all().map((c) => c.name));
    const added = {
      task: "TEXT NOT NULL DEFAULT 'polish'", // polish | publish
      parent: 'TEXT', // the job this one was made from
      lane: "TEXT NOT NULL DEFAULT 'fast'", // fast | slow (transcription)
    };
    for (const [name, type] of Object.entries(added)) {
      if (!columns.has(name)) this.db.exec(`ALTER TABLE jobs ADD COLUMN ${name} ${type}`);
    }
  }

  // Sessions: the cookie holds a random token, the database only its hash.
  createSession(email, name, days, now = Date.now()) {
    const token = randomBytes(32).toString('base64url');
    this.db.prepare('INSERT INTO sessions VALUES (?, ?, ?, ?)').run(hash(token), email, name, now + days * 86400_000);
    return token;
  }
  getSession(token, now = Date.now()) {
    return this.db.prepare('SELECT email, name FROM sessions WHERE token_hash = ? AND expires_at > ?').get(hash(token), now);
  }
  deleteSession(token) {
    this.db.prepare('DELETE FROM sessions WHERE token_hash = ?').run(hash(token));
  }
  pruneSessions(now = Date.now()) {
    this.db.prepare('DELETE FROM sessions WHERE expires_at <= ?').run(now);
  }

  isInvited(email) {
    return Boolean(this.db.prepare('SELECT 1 FROM invites WHERE email = ?').get(email));
  }
  listInvites() {
    return this.db.prepare('SELECT email, invited_by AS invitedBy, created_at AS createdAt FROM invites ORDER BY email').all();
  }
  // True when the address was not on the list yet.
  addInvite(email, by, now = Date.now()) {
    return this.db.prepare('INSERT OR IGNORE INTO invites VALUES (?, ?, ?)').run(email, by, now).changes === 1;
  }
  // Also ends that person's sessions.
  removeInvite(email) {
    this.db.prepare('DELETE FROM sessions WHERE email = ?').run(email);
    return this.db.prepare('DELETE FROM invites WHERE email = ?').run(email).changes === 1;
  }

  jobDir(id) {
    return path.join(this.jobsDir, id);
  }
  createJob({ email, name, ext, status, options, bytes, retentionMs, task = 'polish', parent = null, lane = 'fast', now = Date.now() }) {
    const id = randomBytes(12).toString('hex');
    fs.mkdirSync(this.jobDir(id));
    this.db.prepare(`INSERT INTO jobs (id, seq, email, name, ext, status, options, bytes, created_at, expires_at, task, parent, lane)
      VALUES (?, (SELECT COALESCE(MAX(seq), 0) + 1 FROM jobs), ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`)
      .run(id, email, name, ext, status, JSON.stringify(options), bytes, now, now + retentionMs, task, parent, lane);
    return id;
  }
  setLane(id, lane) {
    this.db.prepare('UPDATE jobs SET lane = ? WHERE id = ?').run(lane, id);
  }
  // Only the owner can look a job up; anyone else gets "not found".
  getJob(id, email) {
    return this.db.prepare('SELECT * FROM jobs WHERE id = ? AND email = ?').get(id, email);
  }
  listJobs(email) {
    return this.db.prepare("SELECT * FROM jobs WHERE email = ? AND status != 'uploading' ORDER BY seq DESC").all(email);
  }
  countJobs(email, statuses) {
    const marks = statuses.map(() => '?').join(',');
    return this.db.prepare(`SELECT COUNT(*) AS n FROM jobs WHERE email = ? AND status IN (${marks})`).get(email, ...statuses).n;
  }
  // Jobs in the same lane that run before this one, the running one included.
  aheadOf(job) {
    return this.db.prepare("SELECT COUNT(*) AS n FROM jobs WHERE lane = ? AND (status = 'running' OR (status = 'queued' AND seq < ?))")
      .get(job.lane, job.seq).n;
  }
  nextQueued(lane) {
    return this.db.prepare("SELECT * FROM jobs WHERE status = 'queued' AND lane = ? ORDER BY seq LIMIT 1").get(lane);
  }
  setQueued(id, bytes) {
    this.db.prepare("UPDATE jobs SET status = 'queued', bytes = ? WHERE id = ?").run(bytes, id);
  }
  setRunning(id, now = Date.now()) {
    this.db.prepare("UPDATE jobs SET status = 'running', started_at = ?, attempts = attempts + 1 WHERE id = ?").run(now, id);
  }
  // A job deleted while it ran has no row any more; these then do nothing.
  // Retention counts from the moment the result is ready.
  setDone(id, summary, retentionMs, now = Date.now()) {
    this.db.prepare("UPDATE jobs SET status = 'done', summary = ?, finished_at = ?, expires_at = ? WHERE id = ?")
      .run(JSON.stringify(summary), now, now + retentionMs, id);
  }
  setFailed(id, error, now = Date.now()) {
    this.db.prepare("UPDATE jobs SET status = 'failed', error = ?, finished_at = ? WHERE id = ?").run(error, now, id);
  }
  deleteJob(id) {
    this.db.prepare('DELETE FROM jobs WHERE id = ?').run(id);
    fs.rmSync(this.jobDir(id), { recursive: true, force: true });
  }

  // After a restart: interrupted uploads are gone, interrupted jobs get one
  // more try (a job that takes the server down with it must not loop).
  recover() {
    for (const { id } of this.db.prepare("SELECT id FROM jobs WHERE status = 'uploading'").all()) this.deleteJob(id);
    this.db.prepare("UPDATE jobs SET status = 'failed', error = 'The server restarted while this was running.' WHERE status = 'running' AND attempts > 1").run();
    this.db.prepare("UPDATE jobs SET status = 'queued' WHERE status = 'running'").run();
    const known = new Set(this.db.prepare('SELECT id FROM jobs').all().map((r) => r.id));
    for (const entry of fs.readdirSync(this.jobsDir)) {
      if (!known.has(entry)) fs.rmSync(path.join(this.jobsDir, entry), { recursive: true, force: true });
    }
  }
  deleteExpired(now = Date.now()) {
    const rows = this.db.prepare("SELECT id FROM jobs WHERE expires_at <= ? AND status IN ('done', 'failed')").all(now);
    for (const { id } of rows) this.deleteJob(id);
    return rows.length;
  }
  close() {
    this.db.close();
  }
}
