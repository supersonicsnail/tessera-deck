/* What a key does, in plain words. */
import { stepsByState, stepsOf } from './steps.js';

const KEY_WORDS = {
  ctrl: 'Ctrl',
  win: 'Windows',
  esc: 'Esc',
  printscreen: 'Print Screen',
  pageup: 'Page Up',
  pagedown: 'Page Down',
  comma: ',',
  period: '.',
  slash: '/',
  minus: '-',
  equals: '=',
};
const MEDIA_KEYS = {
  volumeup: 'Turns the volume up',
  volumedown: 'Turns the volume down',
  volumemute: 'Mutes or unmutes the sound',
  playpause: 'Plays or pauses music',
  medianext: 'Goes to the next track',
  mediaprev: 'Goes to the previous track',
  mediastop: 'Stops music',
};
const WINDOW_WORDS = {
  minimize: 'Minimises',
  maximize: 'Maximises',
  restore: 'Restores',
  close: 'Closes',
  topmost: 'Keeps on top',
  next_monitor: 'Moves to the next monitor',
  focus: 'Brings forward',
};
const nameKeys = (keys) =>
  keys
    .split('+')
    .map((key) => KEY_WORDS[key] || key[0].toUpperCase() + key.slice(1))
    .join(' + ');
const short = (value) => {
  const text = String(value ?? '').replace(/\s+/g, ' ');
  return text.length > 40 ? text.slice(0, 39) + '…' : text;
};

const PROGRAM_NAMES = {
  'explorer.exe': 'Files',
  'wt.exe': 'Terminal',
  'code.exe': 'VS Code',
  'calc.exe': 'Calculator',
  'taskmgr.exe': 'Task Manager',
  'msedge.exe': 'Edge',
};
function targetName(target, label) {
  if (/^https?:/i.test(target)) return target.replace(/^https?:\/\/(www\.)?/i, '').replace(/\/$/, '');
  if (label) return label;
  if (/^ms-settings:/i.test(target)) return 'Windows Settings';
  const known = PROGRAM_NAMES[target.toLowerCase()];
  if (known) return known;
  const file = target.split(/[\\/]/).filter(Boolean).pop() || target,
    name = file.replace(/\.(exe|lnk)$/i, '');
  return name.charAt(0).toUpperCase() + name.slice(1);
}

function duration(seconds) {
  if (!seconds) return '';
  if (seconds % 3600 === 0) return `${seconds / 3600} hour `;
  return seconds % 60 ? `${seconds} second ` : `${seconds / 60} minute `;
}

function describeAudio(action) {
  const what =
    action.target === 'mic'
      ? 'the microphone'
      : action.target === 'speaker'
        ? 'the sound'
        : targetName(action.target.slice(4));
  return (
    {
      mute: `Mutes ${what}`,
      unmute: `Unmutes ${what}`,
      volume: `Sets ${what} to ${action.value}%`,
      up: `Turns ${what} up`,
      down: `Turns ${what} down`,
    }[action.op] || `Mutes or unmutes ${what}`
  );
}

const SENTENCES = {
  hotkey: (a) => MEDIA_KEYS[a.keys] || `Presses ${nameKeys(a.keys)}`,
  text: (a) => `Types “${short(a.text)}”`,
  open: (a, label) => `Opens ${short(targetName(a.target, label))}`,
  audio: describeAudio,
  window: (a) =>
    a.op === 'focus'
      ? `Brings ${targetName(a.process || '')} forward`
      : `${WINDOW_WORDS[a.op] || 'Changes'} the window`,
  timer: (a) => `Starts or pauses a ${duration(a.seconds)}timer`,
  counter: () => 'Changes a counter',
  clipboard: (a) => `${a.paste ? 'Pastes' : 'Copies'} “${short(a.text)}”`,
  page: (a) => `Goes to the page ${a.page}`,
  folder: (a) => `Opens the folder ${a.page}`,
  back: () => 'Goes back',
  home: () => 'Goes to the first page',
  profile: (a) => `Switches to ${a.profile}`,
  profile_lock: () => 'Keeps these keys while you switch programs',
  panel_lock: () => 'Locks the panel',
  delay: (a) => `Waits ${(a.ms ?? 100) / 1000} seconds`,
  script: (a) => `Runs ${targetName(a.path)}`,
  shell: (a) => (/SetSuspendState/i.test(a.command) ? 'Puts this PC to sleep' : 'Runs a command'),
  http: (a) => `Calls ${short(targetName(a.url))}`,
  media: (a) => (a.op === 'repeat' ? 'Turns repeat on or off' : 'Turns shuffle on or off'),
  mouse: () => 'Uses the mouse',
  screen: () => 'Changes what the panel shows',
  press: () => 'Presses another key',
  state: () => 'Changes how a key looks',
  plugin: () => 'Uses a plug-in',
  remote_media: () => 'Controls music on another device',
  set: () => 'Remembers a value',
  toggle: () => 'Turns something on or off',
  homeassistant: () => 'Controls your home',
};

function describeAction(action, label) {
  return SENTENCES[action.type]?.(action, label) || 'Does something this version does not know';
}

const THEN = ', then ';

function sentencesOf(steps, label) {
  return steps
    .map((step) => describeAction(step, steps.length === 1 ? label : ''))
    .map((text, i) => (i ? text[0].toLowerCase() + text.slice(1) : text));
}

export function describe(key) {
  const steps = stepsOf(key);
  if (!steps)
    return stepsByState(key)
      .map(({ label, steps }) => `${label}: ${sentencesOf(steps, '').join(THEN) || 'does nothing'}`)
      .join('. ');
  if (steps.length) return sentencesOf(steps, key.label).join(THEN);
  return key.live || key.gauge ? `Shows ${key.label || 'live information'}` : 'Does nothing yet';
}

/* For a small place. The last step always stays: it may be the one that puts the PC to sleep. */
export function describeShortly(key, longest = 95) {
  const whole = describe(key);
  if (whole.length <= longest) return whole;
  const steps = stepsOf(key);
  if (!steps) return 'Does something else each time';
  const sentences = sentencesOf(steps, key.label),
    last = sentences.pop();
  while (sentences.length) {
    const text = [...sentences, `…${THEN.slice(1)}${last}`].join(', ');
    if (text.length <= longest) return text;
    sentences.pop();
  }
  return `…${THEN.slice(1)}${last}`;
}
