/* What lies on the workbench: every part in the tray, and every key on the panel, as something that can be drawn.
   A part holds a real key (see GrabModel), or a program whose key is only asked for when it is used. */
const KIND = {
  open: { name: 'Opens a program', c: '#2a5bd0', ink: '#fff' },
  sound: { name: 'Sound', c: '#dc3f27', ink: '#fff' },
  music: { name: 'Music', c: '#f2b21f', ink: '#2a1a0a' },
  pc: { name: 'Does it on this PC', c: '#efe9dc', ink: '#26222e' },
  time: { name: 'Time', c: '#f39cab', ink: '#3a1020' },
  show: { name: 'Shows on the key', c: '#52307c', ink: '#fff' },
};
const ACT = {}; // id -> {id, kind, name, desc, icon, key, program}
const TRAY = [
  ['open', 5],
  ['sound', 2],
  ['music', 2],
  ['pc', 3],
  ['time', 2],
  ['show', 3],
]; // compartments, and how many parts wide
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
const TIMES = [
  ['25 minute timer', '25 min'],
  ['5 minute timer', '5 min'],
  ['10 minute timer', '10 min'],
  ['1 hour timer', '1 hour'],
];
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

/* A picture from the icon pack as one line drawing. */
function linesOf(svg) {
  const root = new DOMParser().parseFromString(svg || '', 'image/svg+xml').documentElement;
  return [...root.querySelectorAll('path,circle,ellipse,rect,line,polyline,polygon')]
    .map((e) => {
      const n = (a) => +e.getAttribute(a) || 0;
      if (e.tagName === 'path') return 'M0 0' + e.getAttribute('d'); // so path starts on its own, not where the last one ended
      if (e.tagName === 'line') return `M${n('x1')} ${n('y1')}L${n('x2')} ${n('y2')}`;
      if (e.tagName === 'circle' || e.tagName === 'ellipse') {
        const rx = n('rx') || n('r'),
          ry = n('ry') || n('r');
        return `M${n('cx') - rx} ${n('cy')}a${rx} ${ry} 0 1 0 ${2 * rx} 0a${rx} ${ry} 0 1 0 ${-2 * rx} 0`;
      }
      if (e.tagName === 'rect') {
        const x = n('x'),
          y = n('y'),
          w = n('width'),
          h = n('height'),
          r = n('rx') || n('ry');
        return `M${x + r} ${y}h${w - 2 * r}a${r} ${r} 0 0 1 ${r} ${r}v${h - 2 * r}a${r} ${r} 0 0 1 ${-r} ${r}h${2 * r - w}a${r} ${r} 0 0 1 ${-r} ${-r}v${2 * r - h}a${r} ${r} 0 0 1 ${r} ${-r}`;
      }
      return 'M' + e.getAttribute('points').trim().replace(/\s+/g, ' ') + (e.tagName === 'polygon' ? 'z' : '');
    })
    .join('');
}
function kindOf(key) {
  const first = key.actions?.[0],
    keys = first?.keys || '';
  if (first?.type === 'timer') return 'time';
  if (!first || key.live || key.gauge || /^(screen|page|home|folder|back)$/.test(first.type))
    return key.live || key.gauge || first ? 'show' : 'pc';
  if (first.type === 'audio') return 'sound';
  if (first.type === 'media' || /^(playpause|media)/.test(keys)) return 'music';
  return first.type === 'open' ? 'open' : 'pc';
}
/* The screens down the side of the panel, with the names GrabModel uses. */
const SCREENS = [
  ['keys', 'Keys', 'M4 4h7v7H4zM13.500 4h7v7h-7zM4 13.500h7v7H4zM13.500 13.500h7v7h-7z'],
  ['t3', 'T3', 'M5 8h14v11H5zM12 8V4M9.500 12.500v2M14.500 12.500v2M2.500 12.500v3M21.500 12.500v3'],
  ['mixer', 'Mixer', 'M5 3v9M5 16v5M12 3v4M12 11v10M19 3v11M19 18v3M2.500 14h5M9.500 9h5M16.500 16h5'],
  ['spotify', 'Spotify', 'M9 18V5l11-2v13M6 15.500a2.500 2.500 0 1 0 .01 0M17 13.500a2.500 2.500 0 1 0 .01 0'],
  ['discord', 'Discord', 'M4 14v-2a8 8 0 0 1 16 0v2M4 14h3.500v6H4zM16.500 14H20v6h-3.500z'],
  ['todo', 'To-do', 'M4 6l1.500 1.500L8.500 4.500M4 13l1.500 1.500 3-3M4 20l1.500 1.500 3-3M12 6h8.500M12 13h8.500M12 20h8.500'],
  ['status', 'PC', 'M3 4.500h18v12H3zM8 20.500h8M12 16.500v4'],
].map(([id, name, icon]) => ({ id, name, icon }));
