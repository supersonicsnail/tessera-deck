/* The keyboard: arrows go from thing to thing, Enter uses it, Space carries a key. Any letter starts writing. */
import { putBack, takeOff } from './actions.js';
import { aimAt, cancelCarry, drop, pickUpWithKeyboard } from './carry.js';
import { drawHands, focusOn, focusedThing, thingOf } from './hands.js';
import { redo, undo } from './history.js';
import { COLUMNS, ROWS } from './model.js';
import { allowSound, click } from './sound.js';
import { bench, redraw } from './state.js';
import { allThings, partId, placeId } from './things.js';
import { tileAt } from './tiles.js';

const ARROWS = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1] };
const line = document.getElementById('line');

function startKeyboard() {
  bench.byKeyboard = true;
  bench.hover = null;
  document.body.classList.add('kb');
}
/* The mouse takes over. */
export function leaveKeyboard() {
  if (!bench.byKeyboard) return;
  if (bench.held?.byKeyboard) cancelCarry();
  bench.byKeyboard = false;
  document.body.classList.remove('kb');
  document.activeElement.blur?.();
  redraw();
}

/* The nearest thing in the direction of an arrow, or undefined. Things off to the side count as further away. */
function nearest(from, things, [dx, dy]) {
  const middle = ({ area }) => [area.x + area.w / 2, area.y + area.h / 2],
    [fromX, fromY] = middle(from);
  return things
    .map((thing) => {
      const [x, y] = middle(thing),
        ahead = (x - fromX) * dx + (y - fromY) * dy,
        aside = Math.abs((x - fromX) * dy) + Math.abs((y - fromY) * dx);
      return { thing, ahead, aside, distance: ahead + aside * 2.4 };
    })
    .filter(({ ahead, aside }) => ahead >= 8 && aside <= ahead * 2.5)
    .sort((a, b) => a.distance - b.distance)[0];
}
/* Without a focus the arrows start at the key that was clicked. */
function chosenThing() {
  const place = bench.turned?.place ?? bench.asking?.place;
  return place === undefined ? undefined : allThings().find(({ id }) => id === placeId(place));
}
function go(direction) {
  const from = focusedThing() || chosenThing();
  if (!from) return focusOn(placeId(0));
  const things = allThings().filter(({ id }) => id !== from.id),
    isSmallGroup = from.group !== 'keys' && from.group !== 'parts';
  let found = nearest(
    from,
    things.filter(({ group }) => group === from.group),
    direction,
  );
  if (isSmallGroup && found?.aside > 120) found = null;
  found ??= nearest(
    from,
    things.filter(({ group }) => group !== from.group),
    direction,
  );
  if (found) focusOn(found.thing.id);
}
function moveHeld([dx, dy]) {
  const { place } = bench.held.target,
    column = (place % COLUMNS) + dx,
    row = Math.floor(place / COLUMNS) + dy;
  if (column < 0 || column >= COLUMNS || row < 0 || row >= ROWS) return;
  aimAt(row * COLUMNS + column);
  click();
}

/* After Enter the next useful thing gets the focus: the parts when a key waits for one, else the key itself. */
function useThing(thing) {
  if (bench.held) return drop();
  const { turned } = bench;
  if (!thing) return;
  thing.use();
  if (thing.place !== undefined && (bench.turned || bench.asking)) focusOn(partId(bench.tray.groups[0].parts[0]));
  else if (turned && (thing.part || thing.type === 'mat')) focusOn(placeId(Math.max(0, turned.place)));
}
function escape() {
  if (bench.held) return cancelCarry();
  const { turned } = bench;
  if (!turned && !bench.asking) return;
  putBack();
  if (turned && bench.byKeyboard) focusOn(placeId(turned.place));
}

const KEYS = {
  Enter: () => useThing(focusedThing()),
  Escape: escape,
  ' '() {
    const tile = tileAt[focusedThing()?.place];
    if (bench.held) drop();
    else if (tile) pickUpWithKeyboard(tile);
    else useThing(focusedThing());
  },
  Delete() {
    const tile = tileAt[focusedThing()?.place];
    if (tile && !bench.held) takeOff(tile);
  },
};

function shortcut(event) {
  const isUndo = event.key.toLowerCase() === 'z',
    isRedo = event.key.toLowerCase() === 'y';
  if (!isUndo && !isRedo) return;
  event.preventDefault();
  allowSound();
  cancelCarry();
  if (isRedo || event.shiftKey) redo();
  else undo();
}

addEventListener('keydown', (event) => {
  const { key } = event,
    isWriting = event.target.tagName === 'INPUT';
  if (event.ctrlKey || event.metaKey) return isWriting ? undefined : shortcut(event);
  if (event.altKey || event.target.closest?.('#paper')) return; // buttons and boxes there work by themselves
  if (key.length === 1 && key !== ' ') return line.focus(); // and the letter goes in the box
  const arrow = ARROWS[key];
  if (!arrow && !KEYS[key] && key !== 'Tab') return;
  allowSound();
  const heldByMouse = bench.held && !bench.held.byKeyboard;
  if (key === 'Tab' || heldByMouse) {
    if (bench.held && key !== 'Escape') return event.preventDefault();
    if (key === 'Tab') return startKeyboard();
  }
  event.preventDefault();
  if (key !== 'Escape') startKeyboard();
  if (arrow) bench.held ? moveHeld(arrow) : go(arrow);
  else if (!event.repeat) KEYS[key]();
  drawHands();
  redraw();
});
addEventListener('keyup', (event) => {
  if (event.key === ' ' && event.target.closest?.('#hands')) event.preventDefault(); // or the button is clicked as well
});
/* Screen readers click the buttons without any key. */
document.getElementById('hands').addEventListener('click', ({ target }) => {
  allowSound();
  useThing(thingOf(target));
});
