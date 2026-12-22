import { api, clock, el, show } from './util.js';

const players = new Set();

// Before/after comparison. Both versions play together with one muted, so
// switching is instant and stays in time. When the polish cut things out the
// two have different lengths: each side keeps its own timeline, and the muted
// one follows the audible one through the list of cuts.
export class Player {
  constructor(job) {
    const base = `/api/jobs/${job.id}/files`;
    const cuts = job.summary.cuts ?? { removed: [], removedSec: 0 };
    this.removed = cuts.removed;
    this.length = {
      before: job.summary.durationSec,
      after: Math.max(0.1, job.summary.durationSec - cuts.removedSec),
    };
    this.side = 'after';
    this.markers = null; // [{ start, end, cut }] in before time, drawn on the before view
    this.focus = null; // the marker being listened to
    this.stopAt = null; // end of a range being listened to, before time
    this.listeners = new Set();
    this.audio = { before: new Audio(), after: new Audio() };
    for (const a of Object.values(this.audio)) a.preload = 'none';
    this.audio.before.src = `${base}/before`;
    this.audio.after.src = `${base}/mp3`;

    // Louder sounds better, so turn the louder version down to match.
    const gap = job.summary.after.lufs - job.summary.before.lufs;
    this.trim = { before: Math.min(1, 10 ** (gap / 20)), after: Math.min(1, 10 ** (-gap / 20)) };

    this.canvas = el('canvas', { className: 'wave', 'aria-hidden': 'true' });
    this.seek = el('input', { type: 'range', className: 'seek', min: 0, max: this.length.after, step: 0.1, value: 0, 'aria-label': 'Position' });
    this.playButton = el('button', { className: 'btn play', type: 'button' }, 'Play');
    this.time = el('time', {}, `0:00 / ${clock(this.length.after)}`);
    this.match = el('input', { type: 'checkbox', checked: true });
    this.beforeButton = el('button', { className: 'before', type: 'button' }, 'Before');
    this.afterButton = el('button', { type: 'button' }, 'After');
    this.error = el('p', { className: 'notice', role: 'alert', hidden: true });
    this.node = el('div', { className: 'job' }, this.canvas, this.seek,
      el('div', { className: 'transport' }, this.playButton,
        el('span', { className: 'ab', role: 'group', 'aria-label': 'Version' }, this.beforeButton, this.afterButton),
        this.time, el('label', { className: 'check' }, this.match, 'Match loudness')),
      this.error);

    this.playButton.onclick = () => {
      this.stopAt = null;
      return this.master.paused ? this.play() : this.pause();
    };
    this.beforeButton.onclick = () => this.choose('before');
    this.afterButton.onclick = () => this.choose('after');
    this.match.onchange = () => this.mix();
    this.seek.oninput = () => this.goTo(Number(this.seek.value));
    this.canvas.onclick = (e) => this.goTo((e.offsetX / this.canvas.clientWidth) * this.length[this.side]);
    for (const a of Object.values(this.audio)) {
      a.ontimeupdate = () => a === this.master && this.tick(a.currentTime);
      a.onended = () => a === this.master && this.pause();
    }
    this.resize = new ResizeObserver(() => this.draw());
    this.resize.observe(this.canvas);
    players.add(this);
    this.choose('after');
    api(`${base}/peaks`).then((peaks) => {
      this.peaks = peaks;
      this.draw();
    }, () => {}); // without peaks the player still works
  }

  get master() {
    return this.audio[this.side];
  }
  get follower() {
    return this.audio[this.side === 'before' ? 'after' : 'before'];
  }

  // After time to before time: add back every cut that starts before it.
  toBefore(t) {
    for (const [start, end] of this.removed) {
      if (start <= t) t += end - start;
      else break;
    }
    return t;
  }
  // Before time to after time; inside a cut, the join it became.
  toAfter(t) {
    let gone = 0;
    for (const [start, end] of this.removed) {
      if (t >= end) gone += end - start;
      else if (t > start) return start - gone;
      else break;
    }
    return t - gone;
  }
  #other(t, side = this.side) {
    return side === 'after' ? this.toBefore(t) : this.toAfter(t);
  }
  get position() {
    return Number(this.seek.value);
  }
  afterTime() {
    return this.side === 'after' ? this.position : this.toAfter(this.position);
  }
  onTime(listener) {
    this.listeners.add(listener);
  }

  async play() {
    for (const other of players) if (other !== this) other.pause();
    show(this.error);
    this.mix();
    const at = this.position;
    try {
      if (Math.abs(this.master.currentTime - at) > 0.2) this.master.currentTime = at;
      this.align(true);
      await Promise.all([this.audio.before.play(), this.audio.after.play()]);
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

  // Keeps the muted version where the audible one is.
  align(force = false) {
    const want = this.#other(this.master.currentTime);
    if (force || Math.abs(this.follower.currentTime - want) > 0.15) this.follower.currentTime = want;
  }

  goTo(seconds) {
    const at = Math.min(Math.max(0, seconds), Math.max(0, this.length[this.side] - 0.1));
    this.master.currentTime = at;
    this.follower.currentTime = this.#other(at);
    this.tick(at);
  }
  // Seek by a time in the finished audio (captions and chapters use it).
  goToAfter(seconds) {
    this.goTo(this.side === 'after' ? seconds : this.toBefore(seconds));
  }

  // Plays part of the original recording, for listening to one marker.
  playRange(start, end, focus = null) {
    this.focus = focus;
    if (this.side !== 'before') this.choose('before');
    this.goTo(start);
    this.stopAt = end;
    return this.play();
  }

  choose(side) {
    if (side !== this.side) {
      const at = this.#other(this.position);
      this.side = side;
      this.seek.max = this.length[side];
      this.seek.value = at;
      this.master.currentTime = at;
    }
    this.beforeButton.setAttribute('aria-pressed', side === 'before');
    this.afterButton.setAttribute('aria-pressed', side === 'after');
    this.align(true);
    this.mix();
    this.tick(this.position);
  }

  mix() {
    for (const [side, audio] of Object.entries(this.audio)) {
      audio.muted = side !== this.side;
      audio.volume = this.match.checked ? this.trim[side] : 1;
    }
  }

  tick(at) {
    if (this.stopAt !== null && this.side === 'before' && at >= this.stopAt && !this.master.paused) {
      this.stopAt = null;
      this.pause();
    }
    if (!this.master.paused) this.align();
    this.seek.value = at;
    this.seek.setAttribute('aria-valuetext', clock(at));
    this.time.textContent = `${clock(at)} / ${clock(this.length[this.side])}`;
    const after = this.side === 'after' ? at : this.toAfter(at);
    for (const listener of this.listeners) listener(after);
    this.draw();
  }

  setMarkers(markers) {
    this.markers = markers;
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
    const length = this.length[this.side];
    const x = (t) => (t / length) * w;
    if (this.side === 'before' && this.markers) {
      // What a review would cut, under the waveform.
      for (const m of this.markers) {
        g.fillStyle = m.cut ? 'rgba(255, 122, 92, 0.28)' : 'rgba(167, 179, 185, 0.12)';
        g.fillRect(x(m.start), 0, Math.max(ratio, x(m.end) - x(m.start)), h);
      }
      if (this.focus) {
        g.strokeStyle = '#E9EEF0';
        g.lineWidth = ratio;
        g.strokeRect(x(this.focus.start), ratio / 2, Math.max(ratio, x(this.focus.end) - x(this.focus.start)), h - ratio);
      }
    }
    const values = this.peaks[this.side];
    const step = 3 * ratio;
    const played = x(this.position);
    g.fillStyle = this.side === 'before' ? '#FF7A5C' : '#4FD1E0';
    for (let px = 0; px < w; px += step) {
      const from = Math.floor((px / w) * values.length);
      const to = Math.max(from + 1, Math.floor(((px + step) / w) * values.length));
      const size = Math.max(ratio, Math.max(...values.slice(from, to)) * (h - 8 * ratio));
      g.globalAlpha = px < played ? 1 : 0.5;
      g.fillRect(px, (h - size) / 2, 2 * ratio, size);
    }
    g.globalAlpha = 1;
    if (this.side === 'after' && this.removed.length) {
      // Where the cuts were joined.
      g.fillStyle = 'rgba(255, 156, 132, 0.7)';
      for (const [start] of this.removed) g.fillRect(x(this.toAfter(start)), h - 6 * ratio, ratio, 6 * ratio);
    }
    g.fillStyle = '#E9EEF0';
    g.fillRect(Math.min(played, w - ratio), 0, ratio, h);
  }

  stop() {
    players.delete(this);
    this.listeners.clear();
    this.resize.disconnect();
    for (const a of Object.values(this.audio)) {
      a.ontimeupdate = a.onended = null;
      a.pause();
      a.removeAttribute('src');
      a.load();
    }
  }
}
