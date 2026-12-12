import { api, clock, el, show } from './util.js';

const players = new Set();

// Before/after comparison. Both versions play together with one muted, so
// switching is instant and stays in time.
export class Player {
  constructor(job) {
    const base = `/api/jobs/${job.id}/files`;
    this.duration = job.summary.durationSec;
    this.side = 'after';
    this.audio = { before: new Audio(), after: new Audio() };
    for (const a of Object.values(this.audio)) a.preload = 'none';
    this.audio.before.src = `${base}/before`;
    this.audio.after.src = `${base}/mp3`;

    // Louder sounds better, so turn the louder version down to match.
    const gap = job.summary.after.lufs - job.summary.before.lufs;
    this.trim = { before: Math.min(1, 10 ** (gap / 20)), after: Math.min(1, 10 ** (-gap / 20)) };

    this.canvas = el('canvas', { className: 'wave', 'aria-hidden': 'true' });
    this.seek = el('input', { type: 'range', className: 'seek', min: 0, max: this.duration, step: 0.1, value: 0, 'aria-label': 'Position' });
    this.playButton = el('button', { className: 'btn play', type: 'button' }, 'Play');
    this.time = el('time', {}, `0:00 / ${clock(this.duration)}`);
    this.match = el('input', { type: 'checkbox', checked: true });
    this.beforeButton = el('button', { className: 'before', type: 'button' }, 'Before');
    this.afterButton = el('button', { type: 'button' }, 'After');
    this.error = el('p', { className: 'notice', role: 'alert', hidden: true });
    this.node = el('div', { className: 'job' }, this.canvas, this.seek,
      el('div', { className: 'transport' }, this.playButton,
        el('span', { className: 'ab', role: 'group', 'aria-label': 'Version' }, this.beforeButton, this.afterButton),
        this.time, el('label', { className: 'check' }, this.match, 'Match loudness')),
      this.error);

    this.playButton.onclick = () => (this.audio.after.paused ? this.play() : this.pause());
    this.beforeButton.onclick = () => this.choose('before');
    this.afterButton.onclick = () => this.choose('after');
    this.match.onchange = () => this.mix();
    this.seek.oninput = () => this.goTo(Number(this.seek.value));
    this.canvas.onclick = (e) => this.goTo((e.offsetX / this.canvas.clientWidth) * this.duration);
    this.audio.after.ontimeupdate = () => this.tick(this.audio.after.currentTime);
    this.audio.after.onended = () => this.pause();
    this.resize = new ResizeObserver(() => this.draw());
    this.resize.observe(this.canvas);
    players.add(this);
    this.choose('after');
    api(`${base}/peaks`).then((peaks) => {
      this.peaks = peaks;
      this.draw();
    }, () => {}); // without peaks the player still works
  }

  async play() {
    for (const other of players) if (other !== this) other.pause();
    show(this.error);
    this.mix();
    const at = Number(this.seek.value);
    try {
      for (const a of Object.values(this.audio)) {
        if (Math.abs(a.currentTime - at) > 0.2) a.currentTime = at;
      }
      await Promise.all([this.audio.before.play(), this.audio.after.play()]);
      this.align();
      this.playButton.textContent = 'Pause';
    } catch (error) {
      if (error.name === 'AbortError') return; // paused before it started
      this.pause();
      show(this.error, 'This file could not be played. It may have expired.');
    }
  }

  pause() {
    this.audio.before.pause();
    this.audio.after.pause();
    this.playButton.textContent = 'Play';
  }

  align() {
    const { before, after } = this.audio;
    if (Math.abs(before.currentTime - after.currentTime) > 0.03) before.currentTime = after.currentTime;
  }

  goTo(seconds) {
    const at = Math.min(Math.max(0, seconds), Math.max(0, this.duration - 0.1));
    this.audio.after.currentTime = this.audio.before.currentTime = at;
    this.tick(at);
  }

  choose(side) {
    this.side = side;
    this.beforeButton.setAttribute('aria-pressed', side === 'before');
    this.afterButton.setAttribute('aria-pressed', side === 'after');
    this.align();
    this.mix();
    this.draw();
  }

  mix() {
    for (const [side, audio] of Object.entries(this.audio)) {
      audio.muted = side !== this.side;
      audio.volume = this.match.checked ? this.trim[side] : 1;
    }
  }

  tick(at) {
    this.seek.value = at;
    this.seek.setAttribute('aria-valuetext', clock(at));
    this.time.textContent = `${clock(at)} / ${clock(this.duration)}`;
    this.draw();
  }

  draw() {
    const ratio = devicePixelRatio || 1;
    const w = Math.round(this.canvas.clientWidth * ratio);
    const h = Math.round(this.canvas.clientHeight * ratio);
    if (!w || !this.peaks) return;
    this.canvas.width = w;
    this.canvas.height = h;
    const g = this.canvas.getContext('2d');
    const values = this.peaks[this.side];
    const step = 3 * ratio;
    const played = (Number(this.seek.value) / this.duration) * w;
    g.fillStyle = this.side === 'before' ? '#FF7A5C' : '#4FD1E0';
    for (let x = 0; x < w; x += step) {
      const from = Math.floor((x / w) * values.length);
      const to = Math.max(from + 1, Math.floor(((x + step) / w) * values.length));
      const size = Math.max(ratio, Math.max(...values.slice(from, to)) * (h - 8 * ratio));
      g.globalAlpha = x < played ? 1 : 0.5;
      g.fillRect(x, (h - size) / 2, 2 * ratio, size);
    }
    g.globalAlpha = 1;
    g.fillStyle = '#E9EEF0';
    g.fillRect(Math.min(played, w - ratio), 0, ratio, h);
  }

  stop() {
    players.delete(this);
    this.resize.disconnect();
    for (const a of Object.values(this.audio)) {
      a.ontimeupdate = a.onended = null;
      a.pause();
      a.removeAttribute('src');
      a.load();
    }
  }
}
