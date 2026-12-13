import { api, clock, el, plural, show } from './util.js';

const TYPES = {
  pause: { one: 'pause', many: 'Pauses' },
  breath: { one: 'breath', many: 'Breaths' },
  click: { one: 'click', many: 'Clicks' },
  filler: { one: 'filler word', many: 'Filler words' },
  repeat: { one: 'repeated word', many: 'Repeated words' },
};
const PAUSE_KEEP = [0.25, 0.5, 0.75, 1];
const seconds = (s) => `${s < 10 ? s.toFixed(1) : Math.round(s)} s`;
const stamp = (t) => `${clock(t)}.${Math.floor((t % 1) * 10)}`;

// Pick what to cut from the original recording, marker by marker or a whole
// kind at once, then run the polish again with those edits.
export class Review {
  constructor(job, player, { onApplied }) {
    this.job = job;
    this.player = player;
    this.onApplied = onApplied;
    this.status = el('p', { className: 'hint', role: 'status' }, 'Loading what was found…');
    this.error = el('p', { className: 'notice', role: 'alert', hidden: true });
    this.node = el('section', { className: 'tool review', 'aria-label': 'Review edits' },
      el('h4', {}, 'Review edits'),
      el('p', { className: 'hint' }, 'Choose what to take out. Listen to any of them first. Edits always start from your original upload, so you can change your mind.'),
      this.status, this.error);
    this.load();
  }

  async load() {
    try {
      const session = await api(`/api/jobs/${this.job.id}/files/session`);
      this.markers = session.markers
        .map((m, index) => ({ index, type: m.type, start: m.start_sec, end: m.end_sec, label: m.label ?? '', decision: m.decision }))
        .filter((m) => TYPES[m.type]);
      this.build();
    } catch (error) {
      show(this.status);
      show(this.error, error.message);
    }
  }

  // Starts from the edits this file was made with.
  reset() {
    const edits = this.job.options.edits;
    this.rules = Object.fromEntries(Object.keys(TYPES).map((t) => [t, edits?.rules?.[t] ?? 'keep']));
    this.pauseKeep = edits?.pauseKeep ?? 0.5;
    this.overrides = new Map();
    for (const m of this.markers) {
      const rule = this.rules[m.type];
      if (m.decision === 'accepted' && rule === 'keep') this.overrides.set(m.index, 'cut');
      if (m.decision === 'rejected' && rule === 'cut') this.overrides.set(m.index, 'keep');
    }
  }

  cutting(m) {
    return (this.overrides.get(m.index) ?? this.rules[m.type]) === 'cut';
  }

  build() {
    show(this.status);
    if (!this.markers.length) {
      show(this.status, 'Nothing was found to cut in this recording.');
      return;
    }
    this.reset();
    const present = Object.keys(TYPES).filter((t) => this.markers.some((m) => m.type === t));
    this.type = present[0];

    this.ruleRows = el('div', { className: 'rules' });
    this.filter = el('select', { 'aria-label': 'Show' },
      ...present.map((t) => el('option', { value: t }, TYPES[t].many)));
    this.filter.onchange = () => {
      this.type = this.filter.value;
      this.renderList();
    };
    this.list = el('ol', { className: 'markers' });
    this.total = el('p', { className: 'total', role: 'status' });
    this.apply = el('button', { className: 'btn primary', type: 'button' }, 'Apply edits');
    const undo = el('button', { className: 'btn quiet', type: 'button' }, 'Undo changes');
    this.apply.onclick = () => this.submit();
    undo.onclick = () => {
      this.reset();
      this.render();
    };
    if (!this.job.summary.words) {
      this.node.append(el('p', { className: 'hint' }, 'Filler words and repeats are found from a transcript. Tick “Transcribe” when you polish to get them.'));
    }
    this.node.append(this.ruleRows,
      el('div', { className: 'list-head' }, el('label', {}, 'Show ', this.filter)),
      this.list, this.total, el('div', { className: 'actions' }, this.apply, undo));
    this.render();
  }

  render() {
    this.renderRules();
    this.renderList();
    this.renderTotal();
  }

  renderRules() {
    const rows = Object.keys(TYPES).filter((t) => this.markers.some((m) => m.type === t)).map((type) => {
      const all = this.markers.filter((m) => m.type === type);
      const name = `rule-${this.job.id}-${type}`;
      const choice = (value, label) => {
        const input = el('input', { type: 'radio', name, value, checked: this.rules[type] === value });
        input.onchange = () => {
          this.rules[type] = value;
          for (const m of all) this.overrides.delete(m.index);
          this.render();
        };
        return el('label', {}, input, el('span', {}, label));
      };
      const row = el('fieldset', { className: 'rule' },
        el('legend', {}, `${TYPES[type].many} `, el('span', { className: 'count' }, String(all.length))),
        el('div', { className: 'seg' }, choice('keep', 'Keep'), choice('cut', type === 'pause' ? 'Shorten' : 'Cut')));
      if (type === 'pause') {
        const keep = el('select', { 'aria-label': 'Shorten pauses to' },
          ...PAUSE_KEEP.map((s) => el('option', { value: s, selected: s === this.pauseKeep }, `to ${s} s`)));
        keep.onchange = () => {
          this.pauseKeep = Number(keep.value);
          this.renderTotal();
        };
        row.append(keep);
      } else {
        row.append(el('span', { className: 'slot' }));
      }
      return row;
    });
    this.ruleRows.replaceChildren(...rows);
  }

  renderList() {
    this.filter.value = this.type;
    const shown = this.markers.filter((m) => m.type === this.type);
    this.list.replaceChildren(...shown.map((m) => {
      const what = m.label ? `“${m.label}”` : TYPES[m.type].one;
      const listen = el('button', { className: 'btn quiet listen', type: 'button', 'aria-label': `Listen to the ${TYPES[m.type].one} at ${clock(m.start)}` }, 'Listen');
      listen.onclick = () => this.listen(m);
      const box = el('input', { type: 'checkbox', checked: this.cutting(m) });
      box.onchange = () => {
        const want = box.checked ? 'cut' : 'keep';
        if (want === this.rules[m.type]) this.overrides.delete(m.index);
        else this.overrides.set(m.index, want);
        item.classList.toggle('cut', box.checked);
        this.renderTotal();
      };
      const item = el('li', { className: this.cutting(m) ? 'cut' : '' },
        listen,
        el('span', { className: 'at' }, stamp(m.start)),
        el('span', { className: 'what' }, what),
        el('span', { className: 'len' }, seconds(m.end - m.start)),
        el('label', { className: 'check' }, box, m.type === 'pause' ? 'Shorten' : 'Cut'));
      return item;
    }));
  }

  // A second either side, so you hear it in context.
  listen(m) {
    this.player.playRange(Math.max(0, m.start - 1), m.end + 1, m);
  }

  edits() {
    const keep = [];
    const cut = [];
    for (const [index, value] of this.overrides) (value === 'cut' ? cut : keep).push(index);
    return { rules: this.rules, pauseKeep: this.pauseKeep, keep, cut };
  }

  renderTotal() {
    const chosen = this.markers.filter((m) => this.cutting(m));
    // Overlaps are counted once, like the editor does.
    const spans = chosen.map((m) => (m.type === 'pause'
      ? [m.start + this.pauseKeep / 2, m.end - this.pauseKeep / 2]
      : [m.start, m.end])).filter(([a, b]) => b > a).sort((a, b) => a[0] - b[0]);
    let gone = 0;
    let reach = -Infinity;
    for (const [a, b] of spans) {
      if (b > reach) gone += b - Math.max(a, reach);
      reach = Math.max(reach, b);
    }
    this.total.textContent = chosen.length
      ? `${plural(chosen.length, 'edit')}, about ${clock(gone)} shorter (${clock(this.job.summary.durationSec - gone)} in all).`
      : 'Nothing will be cut.';
    this.player.setMarkers(this.markers.map((m) => ({ start: m.start, end: m.end, cut: this.cutting(m) })));
  }

  async submit() {
    show(this.error);
    this.apply.disabled = true;
    try {
      const options = { ...this.job.options };
      delete options.edits;
      delete options.publish;
      await api(`/api/jobs/${this.job.id}/rerun`, {
        method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ options, edits: this.edits() }),
      });
      this.onApplied('Applying your edits. The edited file appears at the top of the list.');
    } catch (error) {
      show(this.error, error.message);
    } finally {
      this.apply.disabled = false;
    }
  }

  close() {
    this.player.setMarkers(null);
    this.player.focus = null;
  }
}
