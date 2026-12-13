import { clock, el, show } from './util.js';

// "00:01:02,345" to seconds.
const time = (text) => {
  const [h, m, s] = text.replace(',', '.').split(':').map(Number);
  return h * 3600 + m * 60 + s;
};

export function parseSrt(text) {
  const cues = [];
  for (const block of text.replace(/\r/g, '').split(/\n{2,}/)) {
    const lines = block.trim().split('\n');
    const at = lines.findIndex((l) => l.includes('-->'));
    if (at < 0) continue;
    const [from, to] = lines[at].split('-->').map((s) => time(s.trim()));
    const words = lines.slice(at + 1).join(' ').trim();
    if (words && Number.isFinite(from)) cues.push({ from, to, words });
  }
  return cues;
}

// The words of the finished audio. Click a line to hear it.
export class Transcript {
  constructor(job, player) {
    this.player = player;
    this.error = el('p', { className: 'notice', role: 'alert', hidden: true });
    this.list = el('ol', { className: 'lines' });
    const base = `/api/jobs/${job.id}/files`;
    const link = (kind, label) => el('a', { className: 'btn', href: `${base}/${kind}?download`, download: '' }, label);
    this.node = el('section', { className: 'tool transcript', 'aria-label': 'Transcript' },
      el('h4', {}, 'Transcript'),
      el('p', { className: 'hint' }, 'Times match the finished audio, after any cuts. Select a line to jump to it.'),
      this.error, this.list,
      el('div', { className: 'actions' }, link('srt', 'Captions (SRT)'), link('vtt', 'Captions (VTT)'), link('txt', 'Text')));
    this.current = -1;
    this.load(`${base}/srt`);
  }

  async load(url) {
    try {
      const response = await fetch(url);
      if (!response.ok) throw new Error('The transcript could not be loaded. It may have expired.');
      this.cues = parseSrt(await response.text());
      this.items = this.cues.map((cue) => {
        const button = el('button', { type: 'button' }, el('span', { className: 'at' }, clock(cue.from)), el('span', {}, cue.words));
        button.onclick = () => this.player.goToAfter(cue.from);
        return el('li', {}, button);
      });
      this.list.replaceChildren(...this.items);
      if (!this.cues.length) this.list.replaceChildren(el('li', { className: 'hint' }, 'No speech was found.'));
      this.player.onTime((t) => this.follow(t));
    } catch (error) {
      show(this.error, error.message);
    }
  }

  // Marks the line being heard.
  follow(t) {
    if (!this.cues || this.node.hidden) return;
    let now = -1;
    for (let i = 0; i < this.cues.length && this.cues[i].from <= t; i++) now = i;
    if (now === this.current) return;
    this.items[this.current]?.classList.remove('now');
    this.current = now;
    this.items[now]?.classList.add('now');
  }
}
