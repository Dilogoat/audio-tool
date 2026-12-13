// Turns the browser's settings into engine arguments. Everything is checked
// against fixed choices; free text only ever becomes the value after a flag.

export const EXTENSIONS = new Set(['wav', 'mp3', 'flac', 'ogg', 'opus', 'aif', 'aiff', 'caf', 'w64']);

export class InputError extends Error {}

const STAGES = {
  declip: '--declip',
  dehum: '--dehum',
  highpass: '--highpass',
  repairClicks: '--repair-clicks',
  deess: '--deess',
  level: '--level',
};
const BREATHS = ['keep', 'attenuate', 'room_tone'];
const LUFS = [-14, -16, -18, -19, -23];
const BITRATES = [64, 96, 128, 160, 192];
// Marker types a reviewer can cut, and how long a shortened pause stays.
export const MARKER_TYPES = ['pause', 'breath', 'click', 'filler', 'repeat'];
const CUT_FLAG = { pause: 'pauses', breath: 'breaths', click: 'clicks', filler: 'fillers', repeat: 'repeats' };
const PAUSE_KEEP = [0.25, 0.5, 0.75, 1];
const MAX_CHAPTERS = 100;

function oneOf(value, choices, name) {
  if (!choices.includes(value)) throw new InputError(`${name} is not one of the choices`);
  return value;
}

function text(value, name, max = 200, lines = false) {
  if (value === undefined || value === null) return '';
  if (typeof value !== 'string' || value.length > max) throw new InputError(`${name} is too long`);
  const control = lines ? /[\u0000-\u0009\u000b-\u001f\u007f]/g : /[\u0000-\u001f\u007f]/g;
  return value.replace(/\r\n?/g, '\n').replace(control, ' ').trim();
}

export function parseOptions(raw) {
  let input;
  try {
    input = JSON.parse(raw ?? '{}');
  } catch {
    throw new InputError('Settings are not valid JSON');
  }
  if (input === null || typeof input !== 'object' || Array.isArray(input)) throw new InputError('Settings must be an object');

  const options = {};
  for (const name of Object.keys(STAGES)) options[name] = input[name] === true;
  const db = input.denoiseDb ?? 0;
  if (!Number.isInteger(db) || db < 0 || db > 24) throw new InputError('Noise reduction must be 0 to 24 dB');
  options.denoiseDb = db;
  options.breaths = oneOf(input.breaths ?? 'keep', BREATHS, 'Breaths');
  options.lufs = input.lufs == null ? null : oneOf(input.lufs, LUFS, 'Loudness');
  options.bitrate = oneOf(input.bitrate ?? 128, BITRATES, 'MP3 bitrate');
  options.mono = input.mono === true;
  options.title = text(input.title, 'Title');
  options.artist = text(input.artist, 'Show');
  options.transcribe = input.transcribe === true;

  const anything = Object.keys(STAGES).some((n) => options[n]) || db > 0 || options.breaths !== 'keep' || options.lufs !== null;
  if (!anything) throw new InputError('Switch on at least one step');
  return options;
}

// What to cut after a review. `rules` sets each marker type; `keep` and
// `cut` list markers (by their place in the session file) that differ.
export function parseEdits(input, markerCount) {
  if (input === null || typeof input !== 'object' || Array.isArray(input)) throw new InputError('Edits must be an object');
  const rules = {};
  for (const type of MARKER_TYPES) rules[type] = oneOf(input.rules?.[type] ?? 'keep', ['keep', 'cut'], `What to do with ${type}s`);
  const pauseKeep = oneOf(input.pauseKeep ?? 0.5, PAUSE_KEEP, 'Pause length');
  const list = (value, name) => {
    if (value === undefined) return [];
    if (!Array.isArray(value) || value.length > markerCount) throw new InputError(`${name} is not a list of markers`);
    for (const i of value) if (!Number.isInteger(i) || i < 0 || i >= markerCount) throw new InputError(`${name} names a marker that does not exist`);
    return [...new Set(value)].sort((a, b) => a - b);
  };
  const keep = list(input.keep, 'Keep');
  const cut = list(input.cut, 'Cut');
  if (keep.some((i) => cut.includes(i))) throw new InputError('A marker cannot be both kept and cut');
  return { rules, pauseKeep, keep, cut };
}

// Writes the reviewer's choices into a session file as decisions: a marker
// that is cut is accepted, one that stays is rejected, the rest are left.
export function applyEdits(session, edits) {
  const keep = new Set(edits.keep);
  const cut = new Set(edits.cut);
  session.markers.forEach((marker, i) => {
    const byRule = edits.rules[marker.type] === 'cut';
    if (cut.has(i)) marker.decision = 'accepted';
    else if (keep.has(i) && byRule) marker.decision = 'rejected';
    else marker.decision = 'pending';
  });
  return session;
}

function editArgs(edits) {
  const types = MARKER_TYPES.filter((t) => edits.rules[t] === 'cut').map((t) => CUT_FLAG[t]);
  const args = [];
  if (types.length) args.push('--cut', types.join(','));
  if (edits.cut.length) args.push('--cut-accepted');
  if (types.length || edits.cut.length) args.push('--pause-keep', String(edits.pauseKeep));
  return args;
}

// Podcast details for a published MP3. Chapters come as text, one per line:
// "12:30 Title" or "1:02:03 Title".
export function parsePublish(input, durationSec) {
  if (input === null || typeof input !== 'object' || Array.isArray(input)) throw new InputError('Details must be an object');
  const year = text(input.year, 'Year');
  if (year && !/^\d{4}$/.test(year)) throw new InputError('Year must be four digits');
  const chapters = [];
  const lines = text(input.chapters ?? '', 'Chapters', 20_000, true).split('\n');
  for (const [n, raw] of lines.entries()) {
    const line = raw.trim();
    if (!line) continue;
    const match = line.match(/^(?:(\d{1,2}):)?(\d{1,2}):(\d{2})(?:\.(\d{1,3}))?(?:\s+(.*))?$/);
    if (!match) throw new InputError(`Chapter line ${n + 1} should start with a time like 12:30`);
    const [, h = '0', m, sec, frac = '0', title = ''] = match;
    if (Number(m) > 59 && match[1] !== undefined) throw new InputError(`Chapter line ${n + 1} has more than 59 minutes`);
    if (Number(sec) > 59) throw new InputError(`Chapter line ${n + 1} has more than 59 seconds`);
    const at = Number(h) * 3600 + Number(m) * 60 + Number(sec) + Number(`0.${frac}`);
    if (at >= durationSec) throw new InputError(`Chapter line ${n + 1} starts after the episode ends`);
    // <...> would be read as a link by the engine.
    chapters.push({ at, title: title.replace(/[<>]/g, '').slice(0, 200).trim() });
  }
  if (chapters.length > MAX_CHAPTERS) throw new InputError(`Keep it to ${MAX_CHAPTERS} chapters`);
  chapters.sort((a, b) => a.at - b.at);
  return {
    title: text(input.title, 'Title'),
    artist: text(input.artist, 'Host'),
    album: text(input.album, 'Show'),
    year,
    bitrate: oneOf(input.bitrate ?? 128, BITRATES, 'MP3 bitrate'),
    chapters,
  };
}

export function chaptersText(chapters) {
  const two = (n) => String(n).padStart(2, '0');
  return chapters.map(({ at, title }) => {
    const ms = Math.round(at * 1000);
    const s = Math.floor(ms / 1000);
    const stamp = `${two(Math.floor(s / 3600))}:${two(Math.floor(s / 60) % 60)}:${two(s % 60)}.${String(ms % 1000).padStart(3, '0')}`;
    return `${stamp} ${title || 'Chapter'}\n`;
  }).join('');
}

export function publishArgs(wavPath, outDir, details, files) {
  const args = ['publish', wavPath, '--out-dir', outDir, '--progress', '--bitrate', String(details.bitrate),
    '--title', details.title];
  if (details.artist) args.push('--artist', details.artist);
  if (details.album) args.push('--album', details.album);
  if (details.year) args.push('--year', details.year);
  if (files.cover) args.push('--cover', files.cover);
  if (files.chapters) args.push('--chapters', files.chapters);
  return args;
}

// `words`: 'transcribe' runs whisper, 'reuse' reads a transcript already in
// the output folder, anything else leaves words out.
export function engineArgs(inputPath, outDir, options, config, displayName, { words, edits, threads } = {}) {
  const args = ['analyze', inputPath, '--out-dir', outDir, '--force', '--progress', '--preview', '--mp3',
    '--max-minutes', String(config.maxMinutes), '--bitrate', String(options.bitrate),
    '--title', options.title || displayName];
  if (options.artist) args.push('--artist', options.artist);
  for (const [name, flag] of Object.entries(STAGES)) if (options[name]) args.push(flag);
  if (options.denoiseDb > 0) args.push('--denoise', String(options.denoiseDb));
  if (options.breaths !== 'keep') args.push('--breaths', options.breaths);
  if (options.lufs !== null) args.push('--normalize', String(options.lufs));
  if (options.mono) args.push('--mono');
  if (words === 'transcribe') args.push('--transcribe', '--fillers', '--threads', String(threads ?? 1));
  if (words === 'reuse') args.push('--fillers');
  if (edits) args.push(...editArgs(edits));
  return args;
}
