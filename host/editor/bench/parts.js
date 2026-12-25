/* Parts: everything that can be drawn as a key. The tray holds parts, and every key on the panel is one too.
   A part is {name, kind, does, icon, span, key}. A program has a `program` instead of a key, until it is used. */
import { catalogue, timerKey } from './catalogue.js';
import { describe, describeShortly } from './describe.js';
import { outlineOf } from './icon-path.js';
import { bench } from './state.js';
import { stepsOf } from './steps.js';

export const KINDS = {
  open: { name: 'Opens a program', colour: '#2a5bd0', ink: '#fff' },
  sound: { name: 'Sound', colour: '#dc3f27', ink: '#fff' },
  music: { name: 'Music', colour: '#f2b21f', ink: '#2a1a0a' },
  pc: { name: 'Does it on this PC', colour: '#efe9dc', ink: '#26222e' },
  time: { name: 'Time', colour: '#f39cab', ink: '#3a1020' },
  show: { name: 'Shows on the key', colour: '#52307c', ink: '#fff' },
};
/* The tray's compartments from left to right, and how many parts fit side by side. */
const COMPARTMENTS = { open: 5, sound: 2, music: 2, pc: 3, time: 2, show: 3 };
const MOST_PROGRAMS = 10;
const NO_ICON = 'lc:e11d';

/* The parts that are in catalogue.js: the label there, and a shorter one for the tray. */
const PARTS = {
  sound: [
    ['Mute mic', 'Mute mic'],
    ['Volume up', 'Louder'],
    ['Mute sound', 'Mute'],
    ['Volume down', 'Quieter'],
  ],
  music: [
    ['Previous track', 'Previous'],
    ['Play or pause', 'Play'],
    ['Next track', 'Next'],
  ],
  pc: [
    ['Lock PC', 'Lock PC'],
    ['Screenshot', 'Screenshot'],
    ['Show desktop', 'Desktop'],
    ['Paste', 'Paste'],
    ['Sleep', 'Sleep'],
    ['Settings', 'Settings'],
  ],
  show: [
    ['Clock', 'Clock'],
    ['Date', 'Date'],
    ['Processor', 'Processor'],
    ['Memory', 'Memory'],
    ['Graphics card', 'Graphics'],
  ],
};
const TIMERS = [
  [1500, '25 min'],
  [300, '5 min'],
  [600, '10 min'],
  [3600, '1 hour'],
];
/* The programs that go in the tray first, when this PC has them. */
const FAVOURITES = [
  'Files',
  'File Explorer',
  'Chrome',
  'Google Chrome',
  'Edge',
  'Microsoft Edge',
  'Discord',
  'Spotify',
  'Steam',
  'VS Code',
  'Visual Studio Code',
  'Terminal',
  'Calculator',
  'Notepad',
  'WhatsApp',
  'Word',
];
/* An icon for a program in the tray; its key gets the real one. */
const PROGRAM_ICONS = [
  [/files|explorer/i, 'lc:e0d7'],
  [/chrome|edge|firefox/i, 'lc:e0e8'],
  [/discord/i, 'lc:e0f1'],
  [/spotify|music/i, 'lc:e2e0'],
  [/steam|games/i, 'lc:e0df'],
  [/code|studio/i, 'lc:e206'],
  [/terminal|powershell/i, 'lc:e20a'],
  [/calc/i, 'lc:e1bc'],
  [/notepad/i, 'lc:e596'],
  [/whatsapp/i, 'lc:e116'],
  [/word/i, 'lc:e0cc'],
];

export const parts = {}; // id -> part
/* An icon is an outline; one that is an image, such as a program's own, is {image, outline}, in case the image is gone. */
const iconOf = (id) => {
  const outline = outlineOf(bench.icons[id] || bench.icons[NO_ICON]);
  return id?.startsWith('im:') ? { image: id, outline } : outline;
};

function kindOf(key) {
  const first = stepsOf(key)?.[0];
  if (first?.type === 'timer') return 'time';
  if (key.live || key.gauge) return 'show';
  if (!first) return 'pc';
  if (/^(screen|page|home|folder|back)$/.test(first.type)) return 'show';
  if (first.type === 'audio') return 'sound';
  if (first.type === 'media' || /^(playpause|media)/.test(first.keys || '')) return 'music';
  return first.type === 'open' ? 'open' : 'pc';
}

/* The part for a key on the panel. Equal keys share one part. */
export function partOf({ id: _place, ...key }) {
  const id = 'key ' + JSON.stringify(key);
  parts[id] ??= {
    name: key.label || 'No name',
    kind: kindOf(key),
    does: describe(key),
    brief: describeShortly(key),
    icon: iconOf(key.icon),
    span: key.span || 1,
    key,
  };
  return id;
}

/* Makes the parts for the tray: [{kind, columns, parts: ids}]. */
export function trayParts() {
  const known = Object.fromEntries(catalogue().map(({ key }) => [key.label, key]));
  const add = (kind, name, key) => {
    const id = `tray ${kind} ${name}`;
    parts[id] = {
      name,
      kind,
      does: describe(key),
      brief: describeShortly(key),
      icon: iconOf(key.icon),
      span: 1,
      key,
    };
    return id;
  };
  const addProgram = ({ name, target }) => {
    const id = `tray program ${name}`,
      icon = PROGRAM_ICONS.find(([test]) => test.test(name))?.[1];
    parts[id] = {
      name,
      kind: 'open',
      does: `Opens ${name}`,
      brief: `Opens ${name}`,
      icon: iconOf(icon),
      span: 1,
      program: target,
    };
    return id;
  };
  const rank = ({ name }) => (FAVOURITES.includes(name) ? FAVOURITES.indexOf(name) : FAVOURITES.length);
  const ids = {
    open: bench.programs
      .toSorted((a, b) => rank(a) - rank(b))
      .slice(0, MOST_PROGRAMS)
      .map(addProgram),
    time: TIMERS.map(([seconds, name]) => add('time', name, timerKey(seconds))),
  };
  for (const kind in PARTS) ids[kind] = PARTS[kind].map(([label, name]) => add(kind, name, known[label]));
  return Object.entries(COMPARTMENTS).map(([kind, columns]) => ({ kind, columns, parts: ids[kind] }));
}
