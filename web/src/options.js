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

function oneOf(value, choices, name) {
  if (!choices.includes(value)) throw new InputError(`${name} is not one of the choices`);
  return value;
}

function text(value, name) {
  if (value === undefined) return '';
  if (typeof value !== 'string' || value.length > 200) throw new InputError(`${name} is too long`);
  return value.replace(/[\u0000-\u001f\u007f]/g, ' ').trim();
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

  const anything = Object.keys(STAGES).some((n) => options[n]) || db > 0 || options.breaths !== 'keep' || options.lufs !== null;
  if (!anything) throw new InputError('Switch on at least one step');
  return options;
}

export function engineArgs(inputPath, outDir, options, config, displayName) {
  const args = ['analyze', inputPath, '--out-dir', outDir, '--force', '--progress', '--preview', '--mp3',
    '--max-minutes', String(config.maxMinutes), '--bitrate', String(options.bitrate),
    '--title', options.title || displayName];
  if (options.artist) args.push('--artist', options.artist);
  for (const [name, flag] of Object.entries(STAGES)) if (options[name]) args.push(flag);
  if (options.denoiseDb > 0) args.push('--denoise', String(options.denoiseDb));
  if (options.breaths !== 'keep') args.push('--breaths', options.breaths);
  if (options.lufs !== null) args.push('--normalize', String(options.lufs));
  if (options.mono) args.push('--mono');
  return args;
}
