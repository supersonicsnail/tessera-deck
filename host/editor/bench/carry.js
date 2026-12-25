/* Carrying a tile, a part or a screen, with the mouse or the keyboard. Nobody has to: a click does the same.
   bench.held is {kind: 'tile' | 'part' | 'screen', x, y, target, byKeyboard, ...what is held}. */
import { flipScreen, moveKey, takeOff, turnKey, usePart } from './actions.js';
import { focusOn } from './hands.js';
import { SCREEN_LIST, isOffPanel, isOnMat, placeCentre } from './layout.js';
import { fly, screenTiles } from './motion.js';
import { click } from './sound.js';
import { clamp } from './springs.js';
import { bench, redraw } from './state.js';
import { placeId, placeUnder } from './things.js';
import { project, unproject } from './view.js';

export const HELD_PART_Z = 185;
const FLING = 350; // let go faster than this, in units a second, and it flies on a little

function pickUp(held) {
  bench.held = held;
  click();
  redraw();
}
function letGoOfMat(tile) {
  if (bench.turned === tile) turnKey(null);
}

export function pickUpTile(tile, { x, y }) {
  letGoOfMat(tile);
  pickUp({ kind: 'tile', tile, x, y });
}
export const pickUpPart = (part, { x, y }) => pickUp({ kind: 'part', part, x, y, shownX: x, shownY: y });
export function pickUpScreen(id, { x, y }, startX) {
  const { x: fromX } = screenTiles.find((tile) => tile.id === id);
  pickUp({ kind: 'screen', id, x, y, startX, fromX });
}
export function pickUpWithKeyboard(tile) {
  letGoOfMat(tile);
  pickUp({ kind: 'tile', tile, byKeyboard: true, from: tile.place });
  aimAt(tile.place);
}

/* The keyboard holds the tile over a place. */
export function aimAt(place) {
  const [x, y] = project(...placeCentre(place), 60);
  Object.assign(bench.held, { x: x + 6, y: y - 16, target: { place } });
  focusOn(placeId(place));
}
export function carryTo({ x, y }) {
  const { held } = bench;
  Object.assign(held, { x, y });
  if (held.kind === 'screen') return;
  const place = placeUnder(x, y);
  held.target = place >= 0 ? { place } : isOnMat(x, y) ? { mat: true } : null;
}

const handOf = (held) => [...unproject(held.x, held.y, HELD_PART_Z), HELD_PART_Z];
function flyBack(held) {
  fly(held.part, handOf(held), [...bench.tray.cells[held.part], 11], undefined, 1.25, 0.94);
}

export function cancelCarry() {
  const { held } = bench;
  if (!held) return;
  bench.held = null;
  if (held.kind === 'part') flyBack(held);
  redraw();
  if (held.byKeyboard) focusOn(placeId(held.from));
}

/* Lets go, while moving at this speed. */
export function drop(speedX = 0, speedY = 0) {
  const { held } = bench;
  bench.held = null;
  const isFlung = Math.hypot(speedX, speedY) >= FLING,
    x = held.x + (isFlung ? clamp(speedX * 0.11, -160, 160) : 0),
    y = held.y + (isFlung ? clamp(speedY * 0.11, -160, 160) : 0);
  DROP[held.kind](held, x, y);
  redraw();
  if (held.byKeyboard) focusOn(placeId(held.target.place));
}
const DROP = {
  tile(held, x, y) {
    const { tile } = held,
      place = held.byKeyboard ? held.target.place : placeUnder(x, y);
    if (tile.place < 0) return; // another window took it away
    tile.isDropped = true;
    if (place >= 0) moveKey(tile, place);
    else if (isOnMat(x, y)) turnKey(tile);
    else if (isOffPanel(x, y)) takeOff(tile);
  },
  part(held, x, y) {
    const place = placeUnder(x, y);
    if (place >= 0) usePart(held.part, place, handOf(held));
    else if (bench.turned && isOnMat(x, y)) usePart(held.part, null, handOf(held));
    else flyBack(held);
  },
  screen({ id, fromX, startX }, x) {
    const isOut = fromX + x - startX < (SCREEN_LIST.x + SCREEN_LIST.hiddenX) / 2;
    if (id === 'keys' || isOut === bench.shownScreens.has(id)) flipScreen(id);
  },
};
