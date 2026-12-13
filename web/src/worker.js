import { spawn } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import readline from 'node:readline';
import { engineArgs, publishArgs } from './options.js';

// Two queues, each running one engine process at a time, oldest job first.
// Transcription is slow, so it has its own lane and never holds up a polish.
// Both run at low CPU priority: the other sites on the machine come first.
export const LANES = ['fast', 'slow'];

export class Worker {
  constructor(config, store) {
    this.config = config;
    this.store = store;
    this.stopped = false;
    this.lanes = {
      fast: { current: null, timeoutMs: config.jobTimeoutMs, nice: 10 },
      slow: { current: null, timeoutMs: config.transcribeTimeoutMs, nice: 19 },
    };
    this.scratch = path.join(config.dataDir, 'scratch');
    fs.rmSync(this.scratch, { recursive: true, force: true });
    for (const lane of LANES) fs.mkdirSync(path.join(this.scratch, lane), { recursive: true });
  }

  kick() {
    for (const name of LANES) this.#kickLane(name);
  }

  #kickLane(name) {
    const lane = this.lanes[name];
    if (lane.current || this.stopped) return;
    const job = this.store.nextQueued(name);
    if (!job) return;
    this.store.setRunning(job.id);
    const current = { id: job.id, stage: 'analyze', percent: null, child: null, cancelled: false, scratchBytes: 0 };
    lane.current = current;
    this.#run(job, name, current)
      .then((summary) => this.store.setDone(job.id, summary, this.config.retentionMs))
      .catch((error) => {
        if (current.cancelled) return;
        console.error(`job ${job.id}: ${error.message}`);
        this.store.setFailed(job.id, error.friendly ?? 'Something went wrong while processing this file.');
      })
      .finally(() => {
        // Deleted mid-run: the engine may have written files after the delete.
        if (current.cancelled) this.store.deleteJob(job.id);
        lane.current = null;
        this.#kickLane(name);
      });
  }

  #find(id) {
    return LANES.map((name) => this.lanes[name].current).find((c) => c?.id === id) ?? null;
  }
  progressOf(id) {
    const current = this.#find(id);
    return current ? { stage: current.stage, percent: current.percent } : null;
  }
  cancel(id) {
    const current = this.#find(id);
    if (!current) return;
    current.cancelled = true;
    current.child?.kill('SIGKILL');
  }
  // Shutdown: leaves jobs marked running, so recover() queues them again.
  stop() {
    this.stopped = true;
    for (const name of LANES) {
      const { current } = this.lanes[name];
      current?.child?.removeAllListeners();
      current?.child?.kill('SIGKILL');
    }
  }

  // Disk for temporary audio, shared with whatever the other lane holds.
  #scratchFor(current) {
    const disk = fs.statfsSync(this.config.dataDir);
    const held = LANES.reduce((sum, name) => sum + (this.lanes[name].current?.scratchBytes ?? 0), 0);
    const spare = disk.bavail * disk.bsize - this.config.minFreeBytes - held;
    const bytes = Math.min(this.config.scratchBytes, spare);
    if (bytes < 64 * 1024 ** 2) throw fail('The server is short of disk space. Try again later.');
    current.scratchBytes = bytes;
    return Math.floor(bytes / 1024 ** 2);
  }

  async #run(job, laneName, current) {
    const dir = this.store.jobDir(job.id);
    const out = path.join(dir, 'out');
    fs.rmSync(out, { recursive: true, force: true });
    fs.mkdirSync(out);
    // Files carried over from the job this one was made from.
    const seed = path.join(dir, 'seed');
    if (fs.existsSync(seed)) {
      for (const name of fs.readdirSync(seed)) fs.copyFileSync(path.join(seed, name), path.join(out, name));
    }
    const options = JSON.parse(job.options);
    const env = {};
    let args;
    if (job.task === 'publish') {
      current.stage = 'publish';
      const pub = path.join(dir, 'pub');
      fs.rmSync(pub, { recursive: true, force: true });
      const files = {
        cover: ['cover.jpg', 'cover.png'].map((n) => path.join(dir, n)).find((f) => fs.existsSync(f)),
        chapters: fs.existsSync(path.join(dir, 'chapters.txt')) ? path.join(dir, 'chapters.txt') : undefined,
      };
      args = publishArgs(path.join(out, 'source.polished.wav'), pub, options.publish, files);
      await this.#engine(args, env, laneName, current);
      fs.renameSync(path.join(pub, 'source.polished.mp3'), path.join(out, 'source.polished.mp3'));
      fs.rmSync(pub, { recursive: true, force: true });
    } else {
      const hasWords = fs.existsSync(path.join(out, 'source.transcript.json'));
      const words = hasWords ? 'reuse' : options.transcribe ? 'transcribe' : null;
      if (words === 'transcribe') {
        if (!this.config.whisperModel) throw fail('Transcription is not available on this server.');
        env.AUDIO_TOOL_WHISPER_MODEL = this.config.whisperModel;
      }
      args = engineArgs(path.join(dir, `source.${job.ext}`), out, options, this.config, job.name,
        { words, edits: options.edits, threads: this.config.asrThreads });
      await this.#engine(args, env, laneName, current);
      // The cut but unpolished copy is never offered; it only takes disk.
      fs.rmSync(path.join(out, 'source.edited.wav'), { force: true });
    }
    return summarize(JSON.parse(fs.readFileSync(path.join(out, 'source.report.json'), 'utf8')), out);
  }

  async #engine(args, extraEnv, laneName, current) {
    const lane = this.lanes[laneName];
    const scratchMb = this.#scratchFor(current);
    const child = spawn(this.config.enginePath, args, {
      stdio: ['ignore', 'pipe', 'pipe'],
      // The engine parses untrusted files; it gets no secrets in its environment.
      env: {
        PATH: process.env.PATH,
        LANG: 'C.UTF-8',
        ...(process.platform === 'win32' ? { SystemRoot: process.env.SystemRoot } : {}),
        AUDIO_TOOL_SCRATCH_DIR: path.join(this.scratch, laneName),
        AUDIO_TOOL_SCRATCH_MAX_MB: String(scratchMb),
        ...extraEnv,
      },
    });
    current.child = child;
    try {
      if (child.pid) os.setPriority(child.pid, lane.nice);
    } catch { /* not allowed here: run at normal priority */ }
    const log = [];
    const onLine = (line) => {
      if (line.startsWith('@stage ')) {
        current.stage = line.slice(7).trim();
        current.percent = null;
        return;
      }
      const progress = line.match(/: transcribing (\d+)%$/);
      if (progress) current.percent = Number(progress[1]);
      if (log.push(line) > 40) log.shift();
    };
    readline.createInterface({ input: child.stdout }).on('line', onLine);
    readline.createInterface({ input: child.stderr }).on('line', onLine);

    let timedOut = false;
    const timer = setTimeout(() => {
      timedOut = true;
      child.kill('SIGKILL');
    }, lane.timeoutMs);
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
      if (/cover|image/i.test(text) && args[0] === 'publish') throw fail('The cover image could not be used. Try a JPEG or PNG.', detail);
      if (signal || /bad_alloc/.test(text)) throw fail('This file needs more room than the server has. Try a shorter one, or a lower sample rate.', detail);
      throw new Error(detail);
    }
  }
}

const round3 = (x) => Math.round(x * 1000) / 1000;

function fail(friendly, detail = friendly) {
  return Object.assign(new Error(detail), { friendly });
}

export function summarize(report, out) {
  const p = report.polish;
  const loudness = (l) => ({ lufs: l.integrated_lufs, peak: l.true_peak_dbtp, range: l.loudness_range_lu });
  const cuts = p.cuts ?? { regions: 0, removed_sec: 0, removed: [] };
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
    cuts: { regions: cuts.regions, removedSec: cuts.removed_sec, removed: (cuts.removed ?? []).map(([a, b]) => [round3(a), round3(b)]) },
    words: report.transcript ? report.transcript.word_count : null,
    captions: Boolean(out && fs.existsSync(path.join(out, 'source.polished.srt'))),
  };
}
