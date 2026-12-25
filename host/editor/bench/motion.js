/* How everything moves: simulate() takes the whole bench one small step further. */
import { rgb } from './colour.js';
import { MAT, OFFSTAGE, SCREEN_LIST, TILE, TILE_Z, USB, screenY, tileCentre } from './layout.js';
import { placeAt, transform } from './matrix.js';
import { SCREENS } from './model.js';
import { KINDS, parts } from './parts.js';
import { knock, thud } from './sound.js';
import { body, chase, clamp } from './springs.js';
import { bench, calm } from './state.js';
import { spanOf, tileAt, tiles } from './tiles.js';
import { unproject } from './view.js';

const TURN = Math.PI * 2;
const HELD_TILE_Z = 86; // how high a tile is carried
const NUDGE_SECONDS = 1.1;

export const screenTiles = SCREENS.map(
  ({ id }, index) => body({ x: SCREEN_LIST.x, y: screenY(index), z: 20, id, index, refuse: 0 }), // refuse: seconds left of shaking "no"
);
export const aerial = body({ rz: -1.12, size: 1 }); // size: how far it is pulled out
export const plug = body({ x: USB.x + 50, y: 44, z: 14, rz: 0.3 });
export const undoKnob = body({ goal: 0 });
export const soundSwitch = body({ x: 0 }); // 0 is off, 1 is on
export const tweezers = body({ x: 900, y: 900, z: 120, size: 0 }); // size: how far they are closed

/* Parts on their way through the air: {part, from, to, done, progress, seconds, startSize, endSize} */
export let flights = [];
/* `to` is a point, or a function that gives it, for a goal that moves. */
export function fly(part, from, to, done = () => {}, startSize = 1, endSize = 1) {
  flights.push({ part, from, to, done, progress: 0, seconds: calm.matches ? 0.01 : 0.34, startSize, endSize });
}

/* Turns the undo knob one click back (-1) or on (1). */
export function turnKnob(direction) {
  undoKnob.goal += direction * 0.55;
}
/* The knob only trembles: there is nothing to undo. */
export function refuseKnob() {
  undoKnob.v.rz -= 2;
  thud(300, 0.1);
}
export function refuseToHide(id) {
  screenTiles.find((tile) => tile.id === id).refuse = 0.45;
  thud(240, 0.12);
}
export function nudge(tile) {
  tile.nudge = NUDGE_SECONDS;
}
/* Undo may take away what a part was flying to. */
export function forgetFlights() {
  flights = [];
  for (const tile of tiles) tile.isWaiting = false;
}

/* The start: every tile drops into its place, one after the other. */
export function dropIn() {
  for (const tile of tiles) {
    const [x, y] = tileCentre(tile.place, spanOf(tile));
    if (calm.matches) Object.assign(tile, { x, y, z: TILE_Z });
    else Object.assign(tile, { x, y: y - 30, z: 260 + tile.place * 13, rx: 0.5, delay: 0.1 + tile.place * 0.022 });
  }
}

export const matrixOf = (tile) => placeAt(tile.x, tile.y, tile.z, tile.rx, tile.ry, tile.rz, tile.size);
/* Where the part sits on the back of a turned tile. */
export const socketOf = (tile) => transform(matrixOf(tile), [0, -13, -TILE.depth / 2 - 3]);

/* ---- where a tile wants to be ---- */
/* Each gives {x, y, z, rx, ry, rz, size, stiffness, damping}; ry comes on top of the turns the tile has made. */
const SETTLED = { rx: 0, ry: 0, rz: 0, size: 1, stiffness: 230, damping: 25 };

function goalInHand(tile, held) {
  const [x, y] = unproject(held.x, held.y, HELD_TILE_Z);
  const speed = held.byKeyboard ? { stiffness: 260, damping: 27 } : { stiffness: 620, damping: 42 };
  const rx = clamp(-tile.v.y * 0.0007, -0.5, 0.5),
    ry = clamp(tile.v.x * 0.0007, -0.5, 0.5);
  return { ...SETTLED, ...speed, x, y, z: HELD_TILE_Z, rx, ry };
}
function goalOnMat(tile) {
  const [x, y] = unproject(MAT.tileX, MAT.tileY, 120);
  return {
    x,
    y,
    z: 120,
    rx: bench.hover?.type === 'mat' ? -0.1 : 0,
    ry: Math.PI,
    rz: -0.03,
    size: spanOf(tile) > 1 ? 1.35 : 2.02,
    stiffness: 120,
    damping: 19,
  };
}
function goalInPlace(tile) {
  const [x, y] = tileCentre(tile.place, spanOf(tile)),
    goal = { ...SETTLED, x, y, z: TILE_Z },
    toGo = Math.hypot(tile.x - x, tile.y - y),
    { held, hover } = bench;
  if (toGo > 10) {
    // On its way, over the others: a tile that swaps goes low, one that was let go hurries
    goal.z += tile.isSwapping ? 48 : 90 + Math.min(60, toGo * 0.12);
    goal.stiffness = tile.isDropped ? 300 : 170;
    goal.damping = tile.isDropped ? 24 : 23;
  } else tile.isSwapping = tile.isDropped = false;
  if (Math.abs(tile.ry - tile.turns * TURN) > 0.35) goal.z += 62; // room to turn over
  if (held?.target && tileAt[held.target.place] === tile) {
    if (held.kind === 'tile') {
      goal.rx = 0.34;
      goal.z += 17;
    } else {
      goal.ry = -0.5;
      goal.z += 22;
    }
  } else if (!held && !bench.byKeyboard && hover?.place === tile.place) {
    goal.rx = 0.17;
    goal.z += 9;
  }
  if (tile.nudge > 0) {
    const wave = Math.sin((1 - tile.nudge / NUDGE_SECONDS) * Math.PI);
    goal.ry += 1.15 * wave;
    goal.z += 30 * wave;
  }
  return goal;
}
const goalOffstage = () => ({ ...SETTLED, ...OFFSTAGE, rz: 0.05 });

function stepTile(tile, seconds) {
  if (tile.delay > 0) {
    tile.delay -= seconds;
    return 9;
  }
  const { held } = bench,
    inHand = held?.tile === tile,
    onMat = bench.turned === tile;
  if (tile.nudge > 0) tile.nudge -= seconds;
  const goal = inHand
    ? goalInHand(tile, held)
    : onMat
      ? goalOnMat(tile)
      : tile.place < 0
        ? goalOffstage()
        : goalInPlace(tile);
  const toGo = Math.hypot(tile.x - goal.x, tile.y - goal.y);
  if (tile.place < 0 && !inHand && toGo < 6) {
    tiles.delete(tile);
    return 1;
  }
  if (Math.cos(tile.ry) < 0 && !tile.isWaiting) tile.shows = tile.part; // nobody sees its face now

  let restless = 0;
  const pulled = onMat && held?.kind === 'part' && held.target?.mat ? 1 : 0;
  tile.pulledOut += (pulled - tile.pulledOut) * Math.min(1, seconds * 13);
  restless += Math.abs(pulled - tile.pulledOut) * 4;

  restless += chase(tile, 'x', goal.x, goal.stiffness, goal.damping, seconds);
  restless += chase(tile, 'y', goal.y, goal.stiffness, goal.damping, seconds);
  restless += chase(tile, 'z', goal.z, 300, 20, seconds);
  if (
    !inHand &&
    !onMat &&
    tile.z < goal.z &&
    tile.v.z < 0 &&
    goal.z < 120 &&
    Math.hypot(tile.x - goal.x, tile.y - goal.y) < 12
  ) {
    // It lands, and bounces when it came down fast
    const isFast = tile.v.z < -60;
    if (isFast) knock(-tile.v.z / 2600);
    tile.z = goal.z;
    tile.v.z *= isFast ? -0.3 : 0;
  }
  restless +=
    20 *
    (chase(tile, 'rx', goal.rx, 190, 15, seconds) +
      chase(tile, 'ry', tile.turns * TURN + goal.ry, 70, 12.5, seconds) +
      chase(tile, 'rz', goal.rz, 140, 15, seconds) +
      chase(tile, 'size', goal.size, 130, 20, seconds));

  const colour = rgb(KINDS[parts[onMat && !tile.isWaiting ? tile.part : tile.shows].kind].colour);
  colour.forEach((wanted, i) => {
    const change = wanted - tile.colour[i];
    tile.colour[i] += change * Math.min(1, seconds * 7);
    restless += Math.abs(change) * 2;
  });
  return restless;
}

function stepScreen(tile, seconds) {
  const isShown = bench.shownScreens.has(tile.id),
    { held, hover } = bench,
    inHand = held?.kind === 'screen' && held.id === tile.id,
    isFixed = tile.id === 'keys';
  let x = isShown ? SCREEN_LIST.x : SCREEN_LIST.hiddenX,
    z = isShown ? 20 : 13,
    rz = isShown ? 0 : tile.index % 2 ? 0.05 : -0.06;
  if (inHand) {
    const moved = (held.x - held.startX) * (isFixed ? 0.06 : 1);
    x = clamp(held.fromX + moved, 80, SCREEN_LIST.x + (isFixed ? 0 : 4));
    z = 24;
    rz = x < 150 ? 0.03 : 0;
  } else if (hover?.screen === tile.id && !bench.byKeyboard && !isFixed) x += isShown ? -9 : 9;
  if (tile.refuse > 0) {
    tile.refuse -= seconds;
    x += Math.sin(tile.refuse * 34) * 5;
  }
  if (!isShown && !inHand && tile.x > 150) z = 20; // still over the edge of the panel
  const before = tile.x;
  const restless =
    chase(tile, 'x', x, inHand ? 700 : 240, inHand ? 48 : 21, seconds) +
    chase(tile, 'z', z, 300, 20, seconds) +
    20 * chase(tile, 'rz', rz, 150, 14, seconds);
  if (isShown && before < SCREEN_LIST.x && tile.x >= SCREEN_LIST.x && tile.v.x > 40) knock(0.15);
  return restless;
}

function stepConnection(seconds) {
  const isUsb = bench.link === 'usb',
    isHovered = bench.hover?.type === 'plug' && !bench.byKeyboard;
  const goal = isUsb
    ? { x: USB.x, y: USB.y, z: 13, rz: 0 }
    : { x: USB.x + (isHovered ? 28 : 44), y: 46, z: 14, rz: isHovered ? 0.12 : 0.3 };
  return (
    20 * chase(aerial, 'rz', isUsb ? 0 : -1.12, 150, 13, seconds) +
    9 * chase(aerial, 'size', isUsb ? 0.4 : 0.66, 120, 17, seconds) +
    chase(plug, 'x', goal.x, 260, 22, seconds) +
    chase(plug, 'y', goal.y, 260, 22, seconds) +
    chase(plug, 'z', goal.z, 300, 24, seconds) +
    20 * chase(plug, 'rz', goal.rz, 160, 15, seconds)
  );
}

/* The tweezers show people who use the keyboard where they are. */
function stepTweezers(seconds) {
  const { held, byKeyboard, focusArea: area } = bench;
  let restless = 20 * chase(tweezers, 'size', held ? 1 : 0, 200, 20, seconds);
  if (byKeyboard && area) {
    const z = held ? 100 : 46,
      [x, y] = unproject(area.x + area.w - 3, area.y + area.h - 5, z);
    restless +=
      chase(tweezers, 'x', x, 230, 24, seconds) +
      chase(tweezers, 'y', y, 230, 24, seconds) +
      chase(tweezers, 'z', z, 200, 20, seconds);
  }
  return restless;
}

function stepFlights(seconds) {
  const restless = flights.length * 9;
  for (const flight of flights) flight.progress += seconds / flight.seconds;
  const landed = flights.filter((flight) => flight.progress >= 1);
  flights = flights.filter((flight) => flight.progress < 1);
  landed.forEach((flight) => flight.done());
  return restless;
}

/* Everything moves for `seconds`. Gives how restless the bench still is; below 0.6 nobody sees it move. */
export function simulate(seconds) {
  let restless = 0;
  for (const tile of tiles) restless += stepTile(tile, seconds);
  restless += stepFlights(seconds);
  for (const tile of screenTiles) restless += stepScreen(tile, seconds);
  restless += stepConnection(seconds);
  restless += 20 * chase(undoKnob, 'rz', undoKnob.goal, 160, 14, seconds);
  restless += 5 * chase(soundSwitch, 'x', bench.sound ? 1 : 0, 260, 22, seconds);
  return restless + stepTweezers(seconds);
}
