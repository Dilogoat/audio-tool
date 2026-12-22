import { api, clock, el, megabytes, show } from './util.js';

// Tags, chapters and cover art for the MP3 that goes to a podcast host.
export class Publish {
  constructor(job, player, { coverBytes, onDone }) {
    this.job = job;
    this.player = player;
    this.coverBytes = coverBytes;
    this.onDone = onDone;
    const last = job.options.publish ?? {};
    const id = (name) => `pub-${job.id}-${name}`;
    const field = (name, label, value, extra = {}) => el('label', { htmlFor: id(name) }, label,
      el('input', { type: 'text', id: id(name), name, maxLength: 200, value: value ?? '', ...extra }));
    this.form = el('form', { className: 'tool publish', noValidate: true, 'aria-label': 'Publish' });
    this.chapters = el('textarea', { id: id('chapters'), name: 'chapters', rows: 5, spellcheck: false,
      placeholder: '0:00 Welcome\n4:30 The interview' });
    this.chapters.value = (last.chapters ?? []).map((c) => `${clock(c.at)} ${c.title}`).join('\n');
    const mark = el('button', { className: 'btn quiet', type: 'button' }, 'Add a chapter at the playhead');
    mark.onclick = () => {
      const text = this.chapters.value.replace(/\s+$/, '');
      this.chapters.value = `${text}${text ? '\n' : ''}${clock(this.player.afterTime())} `;
      this.chapters.focus();
      this.chapters.setSelectionRange(this.chapters.value.length, this.chapters.value.length);
    };
    this.cover = el('input', { type: 'file', id: id('cover'), accept: 'image/jpeg,image/png' });
    this.coverNote = el('span', { className: 'hint' }, `JPEG or PNG, up to ${megabytes(coverBytes)}. Podcast apps want a square of 1400 to 3000 pixels.`);
    this.error = el('p', { className: 'notice', role: 'alert', hidden: true });
    this.submit = el('button', { className: 'btn primary', type: 'submit' }, 'Make the podcast MP3');
    const bitrate = el('select', { id: id('bitrate'), name: 'bitrate' },
      ...[64, 96, 128, 160, 192].map((b) => el('option', { value: b, selected: b === (last.bitrate ?? job.options.bitrate ?? 128) }, `${b} kbps`)));

    this.form.append(
      el('h4', {}, 'Publish'),
      el('p', { className: 'hint' }, 'Makes a new MP3 with these details built in, ready to upload to your podcast host.'),
      el('div', { className: 'fields' },
        field('title', 'Episode title', last.title ?? (job.options.title || job.name)),
        field('album', 'Show', last.album ?? job.options.artist),
        field('artist', 'Host', last.artist),
        field('year', 'Year', last.year ?? String(new Date().getFullYear()), { inputMode: 'numeric', maxLength: 4 }),
        el('label', { htmlFor: id('bitrate') }, 'MP3 quality', bitrate)),
      el('label', { className: 'wide', htmlFor: id('chapters') }, 'Chapters, one a line', this.chapters),
      mark,
      el('label', { className: 'wide', htmlFor: id('cover') }, 'Cover art', this.cover, this.coverNote),
      this.error,
      el('div', { className: 'actions' }, this.submit));
    this.node = this.form;
    this.form.onsubmit = (e) => {
      e.preventDefault();
      this.send();
    };
  }

  async readCover() {
    const file = this.cover.files[0];
    if (!file) return null;
    if (file.size > this.coverBytes) throw new Error(`That image is ${megabytes(file.size)}. The limit is ${megabytes(this.coverBytes)}.`);
    const url = await new Promise((resolve, reject) => {
      const reader = new FileReader();
      reader.onload = () => resolve(reader.result);
      reader.onerror = () => reject(new Error('That image could not be read.'));
      reader.readAsDataURL(file);
    });
    return url.slice(url.indexOf(',') + 1);
  }

  async send() {
    show(this.error);
    this.submit.disabled = true;
    try {
      const data = new FormData(this.form);
      const details = {
        title: data.get('title'), album: data.get('album'), artist: data.get('artist'), year: data.get('year'),
        bitrate: Number(data.get('bitrate')), chapters: data.get('chapters'),
      };
      await api(`/api/jobs/${this.job.id}/publish`, {
        method: 'POST', headers: { 'content-type': 'application/json' },
        body: JSON.stringify({ details, cover: await this.readCover() }),
      });
      this.onDone('Making the podcast MP3. It appears at the top of the list.');
    } catch (error) {
      show(this.error, error.message);
    } finally {
      this.submit.disabled = false;
    }
  }
}
