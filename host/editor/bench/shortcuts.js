/* Keyboard shortcuts: pressed on the keyboard or typed as words. */
import { CYAN, hot } from './catalogue.js';

const NAMED = {
  Enter: 'enter',
  Tab: 'tab',
  Escape: 'esc',
  Backspace: 'backspace',
  Delete: 'delete',
  Home: 'home',
  End: 'end',
  PageUp: 'pageup',
  PageDown: 'pagedown',
  ArrowLeft: 'left',
  ArrowRight: 'right',
  ArrowUp: 'up',
  ArrowDown: 'down',
  Insert: 'insert',
  PrintScreen: 'printscreen',
  ContextMenu: 'apps',
  CapsLock: 'capslock',
  AudioVolumeMute: 'volumemute',
  AudioVolumeDown: 'volumedown',
  AudioVolumeUp: 'volumeup',
  MediaPlayPause: 'playpause',
  MediaTrackNext: 'medianext',
  MediaTrackPrevious: 'mediaprev',
  MediaStop: 'mediastop',
};
const CODES = {
  Space: 'space',
  Comma: 'comma',
  Period: 'period',
  Slash: 'slash',
  Backquote: 'grave',
  BracketLeft: 'lbracket',
  BracketRight: 'rbracket',
  Minus: 'minus',
  Equal: 'equals',
  Semicolon: 'semicolon',
  Quote: 'quote',
  Backslash: 'backslash',
  NumpadEnter: 'enter',
};
const TYPED = {
  control: 'ctrl',
  windows: 'win',
  meta: 'win',
  escape: 'esc',
  return: 'enter',
  del: 'delete',
  '.': 'period',
  ',': 'comma',
  '/': 'slash',
  '-': 'minus',
  '=': 'equals',
  ';': 'semicolon',
};
const MODIFIERS = ['ctrl', 'shift', 'alt', 'win'];
const PLAIN = new Set([...Object.values(NAMED), ...Object.values(CODES)]);
const isKey = (name) => PLAIN.has(name) || /^([a-z0-9]|numpad\d|f([1-9]|1\d|2[0-4]))$/.test(name);

/* These have the same name in Windows wherever a keyboard has them. */
const ON_ANY_KEYBOARD = { ',': 'comma', '.': 'period', '-': 'minus', '+': 'equals' };

/* The letter on the key counts: a German keyboard has Z where an English one has Y. For the rest its place counts, not
   what it makes: Shift+1 is "shift+1", not "!". The place also stands in for letters like the Greek ones. */
function keyOf(event) {
  if (/^[a-z]$/i.test(event.key)) return event.key.toLowerCase();
  if (ON_ANY_KEYBOARD[event.key] && !event.code?.startsWith('Numpad')) return ON_ANY_KEYBOARD[event.key];
  const code = event.code || '',
    plain = /^(?:Key([A-Z])|Digit(\d)|Numpad(\d)|(F\d+))$/.exec(code);
  if (plain) return (plain[1] || plain[2] || (plain[3] && `numpad${plain[3]}`) || plain[4]).toLowerCase();
  return CODES[code] || NAMED[event.key] || (event.key || '').toLowerCase();
}

/* The shortcut a key press makes, such as "ctrl+shift+m". */
export function pressedShortcut(event) {
  const key = keyOf(event);
  if (!isKey(key)) return null; // only Ctrl, Shift… so far, or a key the panel cannot press
  const held = [event.ctrlKey, event.shiftKey, event.altKey, event.metaKey];
  return [...MODIFIERS.filter((_, i) => held[i]), key].join('+');
}

export function typedShortcut(text) {
  const parts = text
      .toLowerCase()
      .split('+')
      .map((part) => TYPED[part.trim()] || part.trim()),
    key = parts.pop();
  if (!isKey(key) || !parts.every((part) => MODIFIERS.includes(part)) || (!parts.length && !/^f\d+$/.test(key)))
    return null;
  return [...MODIFIERS.filter((name) => parts.includes(name)), key].join('+');
}

export const shortcutKey = (keys) =>
  hot(
    keys
      .split('+')
      .map((part) => part[0].toUpperCase() + part.slice(1))
      .join('+'),
    'lc:e284',
    CYAN,
    keys,
  );
