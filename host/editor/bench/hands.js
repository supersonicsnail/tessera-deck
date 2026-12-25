/* The bench is a picture, so everything on it also has a real, invisible button: for the keyboard and screen readers.
   A label next to the focused button says which keys do what. */
import { parts } from './parts.js';
import { bench, redraw } from './state.js';
import { GROUPS, allThings, placeId } from './things.js';
import { tileAt } from './tiles.js';
import { view } from './view.js';

const label = document.getElementById('tag'),
  buttons = {}, // thing id -> button
  things = {}, // thing id -> thing, as it is now
  lastFocused = {}; // group -> thing id: Tab comes back there
let focusedId = null;

const groups = Object.fromEntries(
  Object.entries(GROUPS).map(([group, name]) => {
    const element = document.createElement('div');
    element.role = 'group';
    element.ariaLabel = name;
    document.getElementById('hands').append(element);
    return [group, element];
  }),
);

export const focusedThing = () => things[focusedId] || null;
export const thingOf = (button) => things[button.dataset.id] || null;

export function focusOn(id) {
  drawHands();
  buttons[id]?.focus();
}

function newButton({ id, group }) {
  const button = document.createElement('button');
  button.type = 'button';
  button.dataset.id = id;
  button.addEventListener('focus', () => {
    focusedId = lastFocused[group] = id;
    redraw();
  });
  button.addEventListener('blur', () => {
    focusedId = null;
    redraw();
  });
  groups[group].append(button);
  return button;
}

function removeButton(id) {
  const { group } = things[id],
    hadFocus = document.activeElement === buttons[id];
  const button = buttons[id];
  delete buttons[id];
  delete things[id];
  if (lastFocused[group] === id) delete lastFocused[group];
  button.remove();
  if (hadFocus && bench.byKeyboard) setTimeout(() => document.activeElement === document.body && focusOn(placeId(0)));
}

/* Brings the buttons and the label up to date with the bench. */
export function drawHands() {
  const { scale, left, top } = view,
    now = allThings(),
    ids = new Set(now.map(({ id }) => id)),
    firstOf = {};
  for (const id in buttons) if (!ids.has(id)) removeButton(id);
  for (const thing of now) {
    const { id, group, area, name } = thing;
    things[id] = thing;
    firstOf[group] ??= id;
    const button = (buttons[id] ??= newButton(thing));
    if (button.textContent !== name) button.textContent = name;
    button.style.cssText = `left:${left + area.x * scale}px;top:${top + area.y * scale}px;width:${area.w * scale}px;height:${area.h * scale}px`;
    button.tabIndex = (lastFocused[group] || firstOf[group]) === id ? 0 : -1;
  }
  const thing = focusedThing(),
    { held } = bench;
  document.body.classList.toggle('carry', !!held?.byKeyboard);
  bench.focusArea = thing && (held?.byKeyboard ? { x: held.x - 46, y: held.y - 52, w: 92, h: 104 } : thing.area);
  label.classList.toggle('on', !!thing);
  if (thing) drawLabel(thing);
}

function drawLabel({ area, group, ...thing }) {
  label.replaceChildren(...hintFor(thing));
  const { scale, left, top } = view,
    lift = (bench.held ? 34 * scale : 0) + (group === 'parts' ? 4 : 0),
    x = left + (area.x + area.w / 2) * scale - label.offsetWidth / 2,
    above = top + area.y * scale - label.offsetHeight - 14 - lift,
    below = top + (area.y + area.h) * scale + 16;
  label.style.left = Math.max(6, Math.min(innerWidth - label.offsetWidth - 6, x)) + 'px';
  label.style.top = (above < 4 ? below : above) + 'px';
}

/* The names of keys in bold. Everything goes in as text: program names come from the PC. */
function hintFor({ place, part, screen, type }) {
  const { held, turned } = bench;
  const keys = (...pairs) =>
    pairs.flatMap(([key, does], i) => {
      const bold = document.createElement('b');
      bold.textContent = key;
      return [i ? '   ' : '', bold, ` ${does}`];
    });
  if (held) return keys(['Arrows', 'move'], ['Enter', 'drop'], ['Esc', 'cancel']);
  if (place !== undefined) {
    const tile = tileAt[place];
    if (bench.asking?.use === 'move') return keys(['Enter', 'move it here'], ['Esc', 'leave it where it was']);
    if (!tile) return keys(['Enter', 'add a key']);
    return keys(['Enter', tile === turned ? 'put back' : 'turn over'], ['Space', 'pick up'], ['Delete', 'take off']);
  }
  if (part) {
    const ways = turned
      ? [
          ['Enter', 'put it in'],
          ['Esc', 'leave it as it was'],
        ]
      : [['Enter', 'put it on the panel']];
    return [parts[part].does + '\n', ...keys(...ways)];
  }
  if (screen)
    return screen === 'keys'
      ? ['Keys always stays']
      : keys(['Enter', bench.shownScreens.has(screen) ? 'hide it' : 'show it']);
  if (type === 'mat') return keys(['Enter', 'put it back']);
  if (type === 'undo') return keys(['Enter', 'undo'], ['Ctrl+Z', 'from anywhere']);
  if (type === 'sound') return keys(['Enter', bench.sound ? 'turn sounds off' : 'turn sounds on']);
  return [type === 'plug' ? 'USB' : 'Wi-Fi'];
}
