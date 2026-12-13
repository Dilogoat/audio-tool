import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

const GB = 1024 ** 3;

function number(env, name, fallback) {
  const raw = env[name];
  if (raw === undefined || raw === '') return fallback;
  const value = Number(raw);
  if (!Number.isFinite(value) || value <= 0) throw new Error(`${name} must be a positive number, got "${raw}"`);
  return value;
}

export function loadConfig(env = process.env) {
  const publicUrl = new URL(env.PUBLIC_URL || 'http://localhost:8080');
  const isLocal = ['localhost', '127.0.0.1'].includes(publicUrl.hostname);
  if (!isLocal && publicUrl.protocol !== 'https:') throw new Error('PUBLIC_URL must use https');

  const devLoginEmail = (env.DEV_LOGIN_EMAIL || '').trim().toLowerCase();
  if (devLoginEmail && (!isLocal || env.NODE_ENV === 'production')) {
    throw new Error('DEV_LOGIN_EMAIL skips Google sign-in and only works on localhost outside production');
  }
  const clientId = env.GOOGLE_CLIENT_ID || '';
  const clientSecret = env.GOOGLE_CLIENT_SECRET || '';
  if (!devLoginEmail && (!clientId || !clientSecret)) {
    throw new Error('Set GOOGLE_CLIENT_ID and GOOGLE_CLIENT_SECRET');
  }

  // Owners can always sign in and can invite and remove other people.
  const adminEmails = new Set((env.ADMIN_EMAILS || '').split(',').map((e) => e.trim().toLowerCase()).filter(Boolean));
  if (devLoginEmail) adminEmails.add(devLoginEmail);

  const dataDir = path.resolve(env.DATA_DIR || 'data');
  // Transcription is offered only when the whisper model is there.
  const whisperModel = env.WHISPER_MODEL && fs.existsSync(env.WHISPER_MODEL) ? path.resolve(env.WHISPER_MODEL) : '';
  return {
    origin: publicUrl.origin,
    secure: publicUrl.protocol === 'https:',
    host: env.HOST || '0.0.0.0',
    port: number(env, 'PORT', 8080),
    dataDir,
    enginePath: env.ENGINE_PATH || 'audio_tool_cli',
    // Optional extra invite list: one address per line, re-read when it changes.
    allowlistPath: path.resolve(env.ALLOWED_EMAILS_FILE || path.join(dataDir, 'allowed-emails.txt')),
    devLoginEmail,
    adminEmails,
    google: {
      clientId,
      clientSecret,
      authUrl: 'https://accounts.google.com/o/oauth2/v2/auth',
      tokenUrl: 'https://oauth2.googleapis.com/token',
    },
    sessionDays: number(env, 'SESSION_DAYS', 30),
    maxUploadBytes: number(env, 'MAX_UPLOAD_MB', 1200) * 1024 ** 2,
    maxMinutes: number(env, 'MAX_MINUTES', 60),
    retentionMs: number(env, 'RETENTION_HOURS', 24) * 3600_000,
    jobTimeoutMs: number(env, 'JOB_TIMEOUT_MINUTES', 60) * 60_000,
    whisperModel,
    transcribeTimeoutMs: number(env, 'TRANSCRIBE_TIMEOUT_MINUTES', 240) * 60_000,
    asrThreads: Math.round(number(env, 'ASR_THREADS', Math.min(4, os.availableParallelism()))),
    maxWaitingPerUser: number(env, 'MAX_WAITING_PER_USER', 3),
    maxJobsPerUser: number(env, 'MAX_JOBS_PER_USER', 10),
    // Disk this app must always leave free for everything else on the machine,
    // and the most one job may use for temporary audio buffers.
    minFreeBytes: number(env, 'MIN_FREE_GB', 3) * GB,
    scratchBytes: number(env, 'SCRATCH_GB', 5) * GB,
  };
}
