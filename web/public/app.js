import { Player } from './player.js';
import { Publish } from './publish.js';
import { Review } from './review.js';
import { Transcript } from './transcript.js';
import { $, SignedOut, api, clock, el, megabytes, plural, show } from './util.js';

const form = $('form');
let me = null;
let file = null;
let reuse = null; // a finished job whose upload is polished again
let request = null; // the upload in progress
let pollTimer = 0;
const cards = new Map(); // job id -> { status, node, meta, player, tools }

const STAGES = {
  analyze: 'Finding pauses, clicks and breaths',
  transcribe: 'Transcribing',
  cuts: 'Making the cuts',
  publish: 'Writing the podcast MP3',
  preview: 'Preparing the comparison',
  measure: 'Measuring loudness',
  declip: 'Rebuilding clipped peaks',
  dehum: 'Removing hum',
  highpass: 'Cutting rumble and plosives',
  repair_clicks: 'Repairing clicks',
  denoise: 'Reducing noise',
  deess: 'Softening S sounds',
  breaths: 'Treating breaths',
  level: 'Evening out levels',
  normalize: 'Setting loudness',
  save: 'Saving files',
};
const SIGNIN = {
  denied: 'That Google account is not on the invite list. Ask the owner to add it, or use another account.',
  expired: 'That sign-in took too long or was started in another window. Try again.',
  cancelled: 'Sign-in was cancelled.',
  google: 'Google could not confirm that sign-in. Try again.',
};

// ---- New polish

function settings() {
  const data = new FormData(form);
  const on = (name) => data.get(name) === 'on';
  return {
    declip: on('declip'), dehum: on('dehum'), highpass: on('highpass'), repairClicks: on('repairClicks'),
    deess: on('deess'), level: on('level'), mono: on('mono'),
    denoiseDb: Number(data.get('denoiseDb')), breaths: data.get('breaths'),
    lufs: data.get('lufs') ? Number(data.get('lufs')) : null, bitrate: Number(data.get('bitrate')),
    title: data.get('title'), artist: data.get('artist'), transcribe: on('transcribe'),
  };
}

function setFile(chosen) {
  file = chosen;
  $('file-name').textContent = chosen ? chosen.name : 'Choose a recording';
  $('file-hint').textContent = chosen
    ? megabytes(chosen.size)
    : `or drop one here. Up to ${me.limits.minutes} minutes and ${megabytes(me.limits.uploadBytes)}.`;
  if (!chosen) $('file').value = '';
}

function pick(chosen) {
  show($('form-error'));
  if (!chosen) return;
  const ext = chosen.name.split('.').pop().toLowerCase();
  if (!me.limits.extensions.includes(ext)) {
    show($('form-error'), 'That file type is not supported. Use WAV, MP3, FLAC, OGG, Opus, AIFF, CAF or W64.');
  } else if (chosen.size > me.limits.uploadBytes) {
    show($('form-error'), `That file is ${megabytes(chosen.size)} and the limit is ${megabytes(me.limits.uploadBytes)}. A FLAC copy is about half the size.`);
  } else {
    setFile(chosen);
  }
}

function setReuse(job) {
  reuse = job;
  $('drop').hidden = Boolean(job);
  $('reuse').hidden = !job;
  $('form-title').textContent = job ? 'Polish again' : 'New polish';
  show($('form-error'));
  if (!job) return;
  $('reuse-text').textContent = `Using ${job.name}, already uploaded.`;
  for (const [name, value] of Object.entries(job.options)) {
    const field = form.elements[name];
    if (!field || field instanceof RadioNodeList) continue; // edits and podcast details are not form fields
    if (field.type === 'checkbox') field.checked = value;
    else field.value = value ?? '';
  }
  form.scrollIntoView({ block: 'start' });
  $('submit').focus({ preventScroll: true });
}

// XMLHttpRequest, because fetch reports no upload progress. Resolves to false
// when the person cancels.
function uploadFile(options) {
  return new Promise((resolve, reject) => {
    request = new XMLHttpRequest();
    request.open('POST', `/api/jobs?${new URLSearchParams({ name: file.name, options: JSON.stringify(options) })}`);
    request.upload.onprogress = (e) => {
      $('bar').value = e.loaded / e.total;
      $('progress-text').textContent = `Uploading, ${Math.floor((e.loaded / e.total) * 100)}%`;
    };
    request.onload = () => {
      if (request.status === 201) return resolve(true);
      if (request.status === 401) dispatchEvent(new Event('signed-out'));
      let message = `The server answered ${request.status}.`;
      try {
        message = JSON.parse(request.responseText).error ?? message;
      } catch { /* not JSON: keep the status */ }
      reject(new Error(message));
    };
    request.onerror = () => reject(new Error('The upload was interrupted. Check your connection and try again.'));
    request.onabort = () => resolve(false);
    request.send(file);
  });
}

form.addEventListener('submit', async (event) => {
  event.preventDefault();
  show($('form-error'));
  if (!reuse && !file) return show($('form-error'), 'Choose a recording first.');
  const options = settings();
  $('submit').disabled = true;
  try {
    if (reuse) {
      await api(`/api/jobs/${reuse.id}/rerun`, {
        method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ options }),
      });
      setReuse(null);
    } else {
      $('bar').value = 0;
      $('progress-text').textContent = 'Uploading';
      $('progress').hidden = false;
      $('submit').hidden = true;
      if (!(await uploadFile(options))) return;
      setFile(null);
    }
    form.elements.title.value = '';
    await refresh();
  } catch (error) {
    show($('form-error'), error.message);
  } finally {
    request = null;
    $('submit').disabled = $('submit').hidden = false;
    $('progress').hidden = true;
  }
});

$('abort').addEventListener('click', () => request?.abort());
$('reuse-cancel').addEventListener('click', () => setReuse(null));
$('file').addEventListener('change', (e) => pick(e.target.files[0]));
for (const type of ['dragenter', 'dragover']) {
  $('drop').addEventListener(type, (e) => {
    e.preventDefault();
    $('drop').classList.add('over');
  });
}
$('drop').addEventListener('dragleave', () => $('drop').classList.remove('over'));
$('drop').addEventListener('drop', (e) => {
  e.preventDefault();
  $('drop').classList.remove('over');
  pick(e.dataTransfer.files[0]);
});
addEventListener('beforeunload', (e) => {
  if (request) e.preventDefault();
});

// ---- Results

function repairs(s) {
  const done = [];
  if (s.clipsRepaired) done.push(`${plural(s.clipsRepaired, 'clipped peak')} rebuilt`);
  if (s.humHz && s.stages.includes('dehum')) done.push(`${Math.round(s.humHz)} Hz hum removed`);
  if (s.plosives) done.push(`${plural(s.plosives, 'plosive')} softened`);
  if (s.clicksRepaired) done.push(`${plural(s.clicksRepaired, 'click')} repaired`);
  if (s.breathsFilled) done.push(`${plural(s.breathsFilled, 'breath')} replaced`);
  if (!done.length) return null;
  const text = done.join(', ');
  return el('p', { className: 'repairs' }, `${text[0].toUpperCase()}${text.slice(1)}.`);
}

function readings(s) {
  const value = (v, unit) => el('td', {}, `${v.toFixed(1).replace('-', '−')} ${unit}`);
  const row = (name, before, after, unit) =>
    el('tr', {}, el('th', { scope: 'row' }, name), value(before, unit), value(after, unit));
  const rows = [
    row('Loudness', s.before.lufs, s.after.lufs, 'LUFS'),
    row('True peak', s.before.peak, s.after.peak, 'dBTP'),
    row('Loudness range', s.before.range, s.after.range, 'LU'),
  ];
  if (s.stages.includes('denoise')) rows.push(row('Background noise', s.noiseFloor.before, s.noiseFloor.after, 'dB'));
  return el('table', { className: 'readings' },
    el('thead', {}, el('tr', {}, el('th', { scope: 'col' }, 'Reading'), el('th', { scope: 'col' }, 'Before'), el('th', { scope: 'col' }, 'After'))),
    el('tbody', {}, ...rows));
}

function statusLine(job) {
  if (job.status === 'queued') {
    const line = job.lane === 'slow' ? 'transcription' : 'file';
    return job.ahead ? `Waiting, ${plural(job.ahead, line)} ahead` : 'Starting';
  }
  if (job.status === 'running') {
    const percent = job.percent != null ? ` ${job.percent}%` : '';
    return `${STAGES[job.stage] ?? 'Working'}${percent}, ${clock((Date.now() - job.startedAt) / 1000)} so far`;
  }
  if (job.status === 'failed') return 'Not finished';
  const s = job.summary;
  const until = new Date(job.expiresAt).toLocaleString([], { weekday: 'long', hour: 'numeric', minute: '2-digit' });
  const length = s.cuts?.removedSec
    ? `${clock(s.durationSec - s.cuts.removedSec)} after cuts (was ${clock(s.durationSec)})`
    : clock(s.durationSec);
  return `${length}, ${s.channels === 2 ? 'stereo' : 'mono'}. Kept until ${until}.`;
}

// What sets this file apart from the upload, shown beside its name.
function tags(job) {
  const out = [];
  if (job.task === 'publish') out.push('Podcast MP3');
  if (job.options.edits) out.push('Edited');
  if (job.summary?.words) out.push('Transcribed');
  else if (job.options.transcribe && job.status !== 'done') out.push('Transcribing');
  return out.length ? el('span', { className: 'tags' }, ...out.map((t) => el('span', { className: 'tag' }, t))) : null;
}

// Opens one tool under the player at a time; the button shows which.
function tools(job, card) {
  const open = { name: null, tool: null, button: null };
  const message = el('p', { className: 'done', role: 'status', hidden: true });
  const area = el('div', { className: 'tool-area' });
  const finished = (text) => {
    close();
    show(message, text);
    refresh();
    $('results-title').scrollIntoView({ behavior: 'smooth', block: 'start' });
  };
  const make = {
    review: () => new Review(job, card.player, { onApplied: finished }),
    transcript: () => new Transcript(job, card.player),
    publish: () => new Publish(job, card.player, { coverBytes: me.limits.coverBytes, onDone: finished }),
  };
  function close() {
    open.tool?.close?.();
    open.button?.setAttribute('aria-expanded', 'false');
    area.replaceChildren();
    Object.assign(open, { name: null, tool: null, button: null });
  }
  const button = (name, label) => {
    const b = el('button', { className: 'btn', type: 'button', 'aria-expanded': 'false' }, label);
    b.onclick = () => {
      const again = open.name === name;
      close();
      show(message);
      if (again) return;
      Object.assign(open, { name, tool: make[name](), button: b });
      b.setAttribute('aria-expanded', 'true');
      area.replaceChildren(open.tool.node);
    };
    return b;
  };
  const row = el('div', { className: 'actions tools' }, button('review', 'Review edits'));
  if (job.summary.captions) row.append(button('transcript', 'Transcript'));
  row.append(button('publish', 'Publish'));
  card.closeTool = close;
  return [row, message, area];
}

// The first press asks, the second deletes.
function deleteButton(job) {
  const button = el('button', { className: 'btn quiet', type: 'button', 'aria-label': `Delete ${job.name}` }, 'Delete');
  let timer = 0;
  const reset = () => {
    clearTimeout(timer);
    timer = 0;
    button.textContent = 'Delete';
    button.setAttribute('aria-label', `Delete ${job.name}`);
  };
  button.onclick = async () => {
    if (!timer) {
      button.textContent = 'Press again to delete';
      button.setAttribute('aria-label', `Press again to delete ${job.name}`);
      timer = setTimeout(reset, 4000);
      return;
    }
    reset();
    try {
      await api(`/api/jobs/${job.id}`, { method: 'DELETE' });
      await refresh();
    } catch (error) {
      show($('list-error'), error.message);
    }
  };
  return button;
}

function buildCard(job) {
  const meta = el('p', { className: 'meta' });
  const card = { status: job.status, meta, player: null };
  card.node = el('article', { className: 'panel job' },
    el('header', {}, el('div', {}, el('h3', {}, job.name, tags(job)), meta), deleteButton(job)));
  const again = el('button', { className: 'btn quiet', type: 'button' }, 'Polish again with other settings');
  again.onclick = () => setReuse(job);

  if (job.status === 'failed') {
    card.node.append(el('p', { className: 'notice' }, job.error), el('div', { className: 'actions' }, again));
  } else if (job.status === 'done') {
    card.player = new Player(job);
    const link = (kind, label, style) =>
      el('a', { className: `btn ${style}`, href: `/api/jobs/${job.id}/files/${kind}?download`, download: '' }, label);
    card.node.append(...[
      card.player.node, readings(job.summary), repairs(job.summary),
      el('div', { className: 'actions' }, link('wav', 'Download WAV', 'primary'),
        link('mp3', job.task === 'publish' ? 'Download podcast MP3' : 'Download MP3', ''), again),
      ...tools(job, card),
    ].filter(Boolean));
  }
  return card;
}

// Keeps existing cards in place, so a playing file is not interrupted.
function render(jobs) {
  $('empty').hidden = jobs.length > 0;
  const ids = new Set(jobs.map((job) => job.id));
  for (const [id, card] of cards) {
    if (ids.has(id)) continue;
    card.closeTool?.();
    card.player?.stop();
    card.node.remove();
    cards.delete(id);
    if (reuse?.id === id) setReuse(null);
  }
  jobs.forEach((job, index) => {
    let card = cards.get(job.id);
    if (card?.status !== job.status) {
      card?.closeTool?.();
      card?.player?.stop();
      card?.node.remove();
      card = buildCard(job);
      cards.set(job.id, card);
    }
    card.meta.textContent = statusLine(job);
    card.meta.classList.toggle('working', job.status === 'running');
    const there = $('jobs').children[index];
    if (there !== card.node) $('jobs').insertBefore(card.node, there ?? null);
  });
}

async function refresh() {
  clearTimeout(pollTimer);
  let wait = 0;
  try {
    const jobs = await api('/api/jobs');
    show($('list-error'));
    render(jobs);
    if (jobs.some((job) => ['queued', 'running'].includes(job.status))) wait = 2000;
  } catch (error) {
    if (error instanceof SignedOut) return;
    show($('list-error'), error.message);
    wait = 10_000;
  }
  if (wait) pollTimer = setTimeout(refresh, wait);
}

// ---- People (owners only)

function renderPeople({ owners, invited }) {
  const items = owners.map((email) => el('li', {}, el('span', {}, email), el('span', { className: 'tag' }, 'Owner')));
  for (const { email } of invited) {
    const remove = el('button', { className: 'btn quiet', type: 'button', 'aria-label': `Remove ${email}` }, 'Remove');
    let timer = 0;
    remove.onclick = async () => {
      if (!timer) {
        remove.textContent = 'Press again to remove';
        timer = setTimeout(() => {
          timer = 0;
          remove.textContent = 'Remove';
        }, 4000);
        return;
      }
      clearTimeout(timer);
      await changePeople(() => api(`/api/invites/${encodeURIComponent(email)}`, { method: 'DELETE' }),
        `${email} can no longer sign in.`);
    };
    items.push(el('li', {}, el('span', {}, email), remove));
  }
  $('people-list').replaceChildren(...items);
}

async function changePeople(work, done) {
  show($('people-error'));
  show($('people-done'));
  try {
    renderPeople(await work());
    show($('people-done'), done);
    return true;
  } catch (error) {
    show($('people-error'), error.message);
    return false;
  }
}

$('invite').addEventListener('submit', async (event) => {
  event.preventDefault();
  const email = $('invite-email').value.trim();
  if (!email) return show($('people-error'), 'Type the email of their Google account.');
  const ok = await changePeople(
    () => api('/api/invites', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ email }) }),
    `Invited ${email.toLowerCase()}. Send them the sign-in link.`);
  if (ok) $('invite-email').value = '';
});

// ---- Session

addEventListener('signed-out', () => {
  clearTimeout(pollTimer);
  for (const card of cards.values()) card.player?.pause();
  if (me) show($('signin-message'), 'You have been signed out. Sign in again.');
  me = null;
  $('studio').hidden = $('who').hidden = true;
  $('signin').hidden = false;
});

$('logout').addEventListener('click', async () => {
  await fetch('/auth/logout', { method: 'POST' }).catch(() => {});
  location.assign('/app/');
});

const reason = new URLSearchParams(location.search).get('signin');
if (reason) history.replaceState(null, '', '/app/');
try {
  me = await api('/api/me');
  $('email').textContent = me.email;
  $('file').accept = me.limits.extensions.map((ext) => `.${ext}`).join(',');
  $('words').hidden = !me.limits.transcribe;
  setFile(null);
  $('who').hidden = $('studio').hidden = false;
  if (me.admin) {
    $('people').hidden = false;
    const people = await api('/api/invites');
    $('signin-url').textContent = people.signInUrl;
    renderPeople(people);
  }
  await refresh();
} catch (error) {
  $('signin').hidden = false;
  show($('signin-message'), error instanceof SignedOut ? SIGNIN[reason] : error.message);
}
