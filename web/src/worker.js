import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import readline from 'node:readline';
import { engineArgs } from './options.js';

// Runs one engine process at a time, oldest job first.
export class Worker {
  constructor(config, store) {
    this.config = config;
    this.store = store;
    this.current = null; // { id, stage, child, cancelled }
    this.stopped = false;
    this.scratch = path.join(config.dataDir, 'scratch');
    fs.rmSync(this.scratch, { recursive: true, force: true });
    fs.mkdirSync(this.scratch, { recursive: true });
  }

  kick() {
    if (this.current || this.stopped) return;
    const job = this.store.nextQueued();
    if (!job) return;
    this.store.setRunning(job.id);
    this.current = { id: job.id, stage: 'analyze', child: null, cancelled: false };
    this.#run(job)
      .then((summary) => this.store.setDone(job.id, summary, this.config.retentionMs))
      .catch((error) => {
        if (this.current.cancelled) return;
        console.error(`job ${job.id}: ${error.message}`);
        this.store.setFailed(job.id, error.friendly ?? 'Something went wrong while processing this file.');
      })
      .finally(() => {
        // Deleted mid-run: the engine may have written files after the delete.
        if (this.current.cancelled) this.store.deleteJob(job.id);
        this.current = null;
        this.kick();
      });
  }

  stageOf(id) {
    return this.current?.id === id ? this.current.stage : null;
  }
  cancel(id) {
    if (this.current?.id !== id) return;
    this.current.cancelled = true;
    this.current.child?.kill('SIGKILL');
  }
  // Shutdown: leaves the job marked running, so recover() queues it again.
  stop() {
    this.stopped = true;
    if (this.current) {
      this.current.child?.removeAllListeners();
      this.current.child?.kill('SIGKILL');
    }
  }

  async #run(job) {
    const dir = this.store.jobDir(job.id);
    const out = path.join(dir, 'out');
    fs.rmSync(out, { recursive: true, force: true });
    fs.mkdirSync(out);

    const disk = fs.statfsSync(this.config.dataDir);
    const spare = disk.bavail * disk.bsize - this.config.minFreeBytes;
    const scratchMb = Math.floor(Math.min(this.config.scratchBytes, spare) / 1024 ** 2);
    if (scratchMb < 64) throw fail('The server is short of disk space. Try again later.');

    const args = engineArgs(path.join(dir, `source.${job.ext}`), out, JSON.parse(job.options), this.config, job.name);
    const child = spawn(this.config.enginePath, args, {
      stdio: ['ignore', 'pipe', 'pipe'],
      // The engine parses untrusted files; it gets no secrets in its environment.
      env: {
        PATH: process.env.PATH,
        LANG: 'C.UTF-8',
        ...(process.platform === 'win32' ? { SystemRoot: process.env.SystemRoot } : {}),
        AUDIO_TOOL_SCRATCH_DIR: this.scratch,
        AUDIO_TOOL_SCRATCH_MAX_MB: String(scratchMb),
      },
    });
    const current = this.current;
    current.child = child;
    const log = [];
    const onLine = (line) => {
      if (line.startsWith('@stage ')) current.stage = line.slice(7).trim();
      else if (log.push(line) > 40) log.shift();
    };
    readline.createInterface({ input: child.stdout }).on('line', onLine);
    readline.createInterface({ input: child.stderr }).on('line', onLine);

    let timedOut = false;
    const timer = setTimeout(() => {
      timedOut = true;
      child.kill('SIGKILL');
    }, this.config.jobTimeoutMs);
    const { code, signal } = await new Promise((resolve, reject) => {
      child.on('error', reject);
      child.on('close', (code, signal) => resolve({ code, signal }));
    }).finally(() => clearTimeout(timer));

    if (code !== 0) {
      const text = log.join('\n');
      const detail = `engine exit ${code ?? signal}\n${text}`;
      const long = text.match(/Recording is longer than the limit of \d+ minutes/);
      if (timedOut) throw fail('This took too long and was stopped. Try a shorter file.', detail);
      if (long) throw fail(`${long[0]}.`, detail);
      if (/Failed to (open|read) audio/.test(text)) throw fail('This file could not be read as audio. It may be damaged or in another format.', detail);
      if (signal || /bad_alloc/.test(text)) throw fail('This file needs more room than the server has. Try a shorter one, or a lower sample rate.', detail);
      throw new Error(detail);
    }
    return summarize(JSON.parse(fs.readFileSync(path.join(out, 'source.report.json'), 'utf8')));
  }
}

function fail(friendly, detail = friendly) {
  return Object.assign(new Error(detail), { friendly });
}

export function summarize(report) {
  const p = report.polish;
  const loudness = (l) => ({ lufs: l.integrated_lufs, peak: l.true_peak_dbtp, range: l.loudness_range_lu });
  return {
    durationSec: report.duration_sec,
    sampleRate: report.sample_rate,
    channels: p.channels,
    counts: report.counts,
    before: loudness(p.loudness_before),
    after: loudness(p.loudness_after),
    stages: p.stages_run,
    clipsRepaired: p.clipping.repaired,
    humHz: p.hum.detected ? p.hum.fundamental_hz : null,
    plosives: p.plosives_suppressed,
    clicksRepaired: p.clicks.repaired,
    noiseFloor: p.noise_floor_dbfs,
    breathsFilled: p.breaths_filled_with_room_tone,
  };
}
