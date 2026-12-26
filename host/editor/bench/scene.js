/* What the bench looks like: every frame, drawBench() puts everything where it is now. */
import { HELD_PART_Z } from './carry.js';
import { canUndo } from './history.js';
import {
  AERIAL,
  GRID,
  MAT,
  PANEL,
  PLACES,
  SCREEN_LIST,
  SOUND_SWITCH,
  TILE,
  TRAY,
  UNDO_KNOB,
  USB,
  placeCentre,
  screenY,
  tileWidth,
} from './layout.js';
import { multiply, placeAt } from './matrix.js';
import { COLUMNS, ROWS, SCREENS } from './model.js';
import { aerial, flights, matrixOf, plug, screenTiles, soundSwitch, tweezers, undoKnob } from './motion.js';
import { KINDS, parts } from './parts.js';
import { drawIcon, picture, write, writeInside, writeToFit } from './pictures.js';
import { SURFACE, clear, lay, put } from './renderer.js';
import { around, ball, box, cable, cached, cylinder, extrude, partShape } from './shapes.js';
import { bench } from './state.js';
import { nameOf, sharedKeysNote, tileAt, tiles } from './tiles.js';
import { BENCH, unproject } from './view.js';

const CREAM = '#f6efdc',
  WHITE = '#fff',
  DARK = '#26222e',
  SHELL = '#e4dfd6',
  RIB = '#c9c3ba',
  BRASS = '#e0a63a',
  STEEL = '#d9dde2',
  YELLOW = '#f2b21f',
  SOCKET = '#2f2838';

export function drawBench() {
  clear();
  drawTable();
  drawPanel();
  drawPlaces();
  drawScreens();
  drawMat();
  drawTray();
  drawPartsInTheAir();
  for (const tile of tiles) drawTile(tile);
  drawAerial();
  drawCable();
  drawControls();
  if (bench.byKeyboard && bench.focusArea) drawTweezers();
}

/* A block that stands on the table, from its left top corner. */
function block(x, y, w, h, height, colour, { radius = 3, edge = 1.5, ...options } = {}) {
  put(box(w, h, height, radius, edge), placeAt(x + w / 2, y + h / 2, height / 2), colour, options);
}

/* ---- the table and the panel ---- */
function drawTable() {
  const size = [3200, 2200, 20];
  put(box(...size, 1, 0), placeAt(BENCH.width / 2, BENCH.height / 2, -10), '#3f8a6d', {
    surface: SURFACE.table,
    noShadow: true,
    size,
  });
  const prints = picture('table', BENCH.width, BENCH.height, 1, (g) => {
    write(g, 'Undo', UNDO_KNOB.x, 87, 14, CREAM);
    write(g, 'Sounds', SOUND_SWITCH.x, 87, 14, CREAM);
    write(g, 'Hidden screens', 18, 124, 15, CREAM, { align: 'left', weight: 600 });
    write(g, 'Click a screen to hide it or show it.', 18, 144, 14, CREAM, { align: 'left', width: 140 });
    write(g, 'USB cable', USB.x - 25, 40, 14, CREAM, { align: 'right' });
  });
  lay(prints, BENCH.width / 2, BENCH.height / 2, 0.4, BENCH.width, BENCH.height);
}

const CONNECTION = {
  usb: 'Connected by USB',
  wifi: 'Connected by Wi-Fi',
  off: 'Not connected. Changes are kept',
};
function drawPanel() {
  const { left, top, width, height } = PANEL,
    rim = 27,
    bottom = top + height,
    rib = { edge: 1.6 };
  block(left, top, width, height, 4, '#5d5661', { radius: 16, edge: 1, size: [width, height, 4] });
  block(left, top, width, 40, rim, SHELL, { radius: 12, edge: 3 });
  block(left, bottom - 24, width, 24, rim, SHELL, { radius: 10, edge: 3 });
  block(left + width - 13, top + 20, 13, height - 20, rim, SHELL, { ...rib, radius: 5 });
  block(GRID.left - 11, top + 30, 10, height - 45, rim, SHELL, { ...rib, radius: 5 });
  for (let i = 1; i < SCREENS.length; i++)
    block(left, screenY(i - 0.5) - 2.5, 140, 5, 16, SHELL, { ...rib, radius: 2.5 });
  for (let column = 1; column < COLUMNS; column++)
    block(GRID.left + GRID.column * column - 2.5, GRID.top, 5, GRID.row * ROWS, 13, RIB, { ...rib, radius: 2.5 });
  for (let row = 1; row < ROWS; row++) {
    // A brass rib sets the bottom row apart: it is on every page
    const isLast = row === ROWS - 1,
      look = { ...rib, radius: 3, surface: isLast ? SURFACE.metal : SURFACE.plain };
    block(
      GRID.left,
      GRID.top + GRID.row * row - 3,
      GRID.column * COLUMNS,
      6,
      isLast ? 18 : 13,
      isLast ? BRASS : RIB,
      look,
    );
  }
  const rule = sharedKeysNote(),
    foot = picture(rule, 400, 20, 1.5, (g) => write(g, rule, 200, 14.5, 14, DARK));
  lay(foot, GRID.left + (GRID.column * COLUMNS) / 2, bottom - 12, rim + 0.4, 400, 20);

  const text = CONNECTION[bench.link],
    sign = picture(`sign ${bench.link}`, 440, 30, 1.5, (g) =>
      write(g, text, 0, 20, 15.5, DARK, { align: 'left', weight: 600 }),
    );
  put(cylinder(9, 6, 1), placeAt(left + 22, top + 20, 28), DARK);
  put(ball(7), placeAt(left + 22, top + 20, 30), bench.link === 'off' ? '#ff7a2e' : '#35e08a', { glow: 0.9 });
  lay(sign, left + 40 + 220, top + 20, rim + 0.4, 440, 30);
}

/* What lies in the places themselves: a plus, the name of a tile that is away, a glow where something will land. */
function drawPlaces() {
  const plus = picture('plus', 40, 40, 1, (g) => drawIcon(g, 'M12 5v14M5 12h14', 20, 20, 34, WHITE, 2.4));
  for (const place of PLACES) {
    const [x, y] = placeCentre(place),
      tile = tileAt[place];
    if (!tile) lay(plus, x, y, 4.4, 40, 40, { alpha: 0.55 });
    else if (tile.place === place && (tile === bench.turned || tile === bench.held?.tile)) {
      const name = picture(`away ${tile.part}`, TILE.width, 24, 1.5, (g) =>
        writeToFit(g, nameOf(tile), TILE.width / 2, 17, 14.5, WHITE, TILE.width),
      );
      lay(name, x, y, 4.4, TILE.width, 24, { alpha: 0.75 });
    }
  }
  const chosen = bench.asking?.use === 'place' ? bench.asking.place : null,
    target = bench.held?.target?.place ?? chosen;
  if (target === null) return;
  const glow = picture('glow', GRID.column, GRID.row, 1, (g, w, h) => {
    g.fillStyle = '#ffe9a8';
    g.beginPath();
    g.roundRect(3, 3, w - 6, h - 6, 10);
    g.fill();
  });
  lay(glow, ...placeCentre(target), 4.8, GRID.column, GRID.row, { glow: 0.75, alpha: 0.95 });
}

/* ---- the screens on the panel's side ---- */
const SCREEN_ICONS = {
  keys: 'M4 4h7v7H4zM13.500 4h7v7h-7zM4 13.500h7v7H4zM13.500 13.500h7v7h-7z',
  t3: 'M5 8h14v11H5zM12 8V4M9.500 12.500v2M14.500 12.500v2M2.500 12.500v3M21.500 12.500v3',
  mixer: 'M5 3v9M5 16v5M12 3v4M12 11v10M19 3v11M19 18v3M2.500 14h5M9.500 9h5M16.500 16h5',
  couch: 'M5 12V6Q5 4 7 4H17Q19 4 19 6V12M5 14V12A2 2 0 0 0 1 12V18H23V12A2 2 0 0 0 19 12V14ZM5 18V20M19 18V20',
  spotify: 'M9 18V5l11-2v13M6 15.500a2.500 2.500 0 1 0 .01 0M17 13.500a2.500 2.500 0 1 0 .01 0',
  discord: 'M4 14v-2a8 8 0 0 1 16 0v2M4 14h3.500v6H4zM16.500 14H20v6h-3.500z',
  todo: 'M4 6l1.500 1.500L8.500 4.500M4 13l1.500 1.500 3-3M4 20l1.500 1.500 3-3M12 6h8.500M12 13h8.500M12 20h8.500',
  status: 'M3 4.500h18v12H3zM8 20.500h8M12 16.500v4',
};
function screenFace({ id, name }, isLit) {
  const { width, height } = SCREEN_LIST;
  return picture(`screen ${id} ${isLit}`, width, height, 1, (g, w, h) => {
    g.fillStyle = isLit ? '#fff0c9' : '#b9c4bb';
    g.beginPath();
    g.roundRect(20, 7, w - 28, h - 14, 5);
    g.fill();
    drawIcon(g, SCREEN_ICONS[id], 40, h / 2, 23, '#241a30', 2);
    write(g, name, 57, h / 2 + 5, 14.5, '#241a30', { align: 'left', weight: 600 });
    g.strokeStyle = '#0007';
    g.lineWidth = 2;
    for (const x of [7, 12]) {
      g.beginPath();
      g.moveTo(x, 14);
      g.lineTo(x, h - 14);
      g.stroke();
    }
  });
}
function drawScreens() {
  const size = [SCREEN_LIST.width, SCREEN_LIST.height, 22];
  for (const tile of screenTiles) {
    const face = screenFace(SCREENS[tile.index], tile.x > SCREEN_LIST.x - 22);
    put(
      box(...size, 7, 3),
      placeAt(tile.x, tile.y, tile.z, 0, 0, tile.rz),
      tile.id === 'keys' ? '#8a6a2a' : '#33283f',
      { front: face, size },
    );
  }
}

/* ---- the mat ---- */
const QUESTIONS = {
  step: 'Now click what it does next',
  hold: 'Now click what holding it does',
  move: 'Now click where it goes',
};
const TURN_ICON = 'M4 12a8 8 0 0 1 14-5.300L20 9M20 4v5h-5M20 12a8 8 0 0 1-14 5.300L4 15M4 20v-5h5';
function drawMat() {
  const { left, top, width, height } = MAT,
    use = bench.asking?.use,
    paint = bench.turned ? (g, w) => printTurned(g, w, use) : (g, w) => printEmpty(g, w, use);
  block(left, top, width, height, 5, '#d5572f', { radius: 16, surface: SURFACE.felt });
  const print = picture(`mat ${!!bench.turned} ${use}`, width, height, 1, (g, w, h) => {
    g.strokeStyle = '#ffffff55';
    g.lineWidth = 1.5;
    g.setLineDash([7, 6]);
    g.beginPath();
    g.roundRect(9, 9, w - 18, h - 18, 10);
    g.stroke();
    paint(g, w);
  });
  lay(print, left + width / 2, top + height / 2, 5.4, width, height);
}
function printTurned(g, w, use) {
  write(g, QUESTIONS[use] || 'Click a part to swap it in', w / 2, 35, 16, WHITE, { weight: 600 });
  write(g, 'or click the key to put it back', w / 2, 55, 14, WHITE);
}
function printEmpty(g, w, use) {
  g.setLineDash([]);
  g.strokeStyle = '#ffffffaa';
  g.lineWidth = 2.5;
  g.beginPath();
  g.roundRect(w / 2 - 62, 62, 124, 138, 17);
  g.stroke();
  drawIcon(g, TURN_ICON, w / 2, 131, 58, '#ffffffcc', 1.7);
  const [title, text] = use
    ? ['Now click a part for that place', 'Or write what you want at the top.']
    : ['Click any part to make a key', 'It goes straight on the panel. Click a key to turn it over and change it.'];
  write(g, title, w / 2, 240, 17, WHITE, { weight: 600 });
  write(g, text, w / 2, 265, 14.5, WHITE, { width: 270 });
}

/* ---- the tray and its parts ---- */
function drawTray() {
  const { left, top, width, height, edge } = TRAY,
    { groups, cells } = bench.tray,
    innerWidth = width - 2 * edge,
    innerHeight = height - 14;
  block(left, top, width, height, 5, '#edcfa0', { radius: 8, edge: 1, surface: SURFACE.wood, seed: 2 });
  const wall = (x, y, w, h, z) => block(x, y, w, h, z, '#d8a869', { surface: SURFACE.wood, seed: x * 0.01 });
  wall(left, top - 3, width, 8, 13);
  wall(left, top + height - 6, width, 7, 13);
  wall(left, top, edge, height, 16);
  wall(left + width - edge, top, edge, height, 16);
  for (const group of groups.slice(1)) wall(group.left - 7, top + 4, 5, height - 10, 11);

  const names = picture('tray', innerWidth, innerHeight, 1, (g) => {
    g.translate(-left - edge, -top - 7);
    for (const group of groups) {
      write(g, KINDS[group.kind].name, group.left + 6, top + 19, 13.7, '#3b2413', { align: 'left', weight: 700 });
      for (const id of group.parts) {
        const [x, y] = cells[id];
        writeToFit(g, parts[id].name, x, y + 31.5, 13.7, '#2b1a0e', 71);
      }
    }
  });
  lay(names, left + width / 2, top + 7 + innerHeight / 2, 5.4, innerWidth, innerHeight);

  const { held, hover, byKeyboard } = bench;
  Object.entries(cells).forEach(([id, [x, y]], i) => {
    if (held?.part === id) return;
    const isHovered = hover?.part === id && !held && !byKeyboard,
      tilt = ((i % 7) - 3) * 0.02; // nobody lays them down quite straight
    drawPart(id, isHovered ? placeAt(x, y, 20, 0.16, 0, tilt, 1.1) : placeAt(x, y, 11, 0, 0, tilt, 0.94));
  });
}
function drawPart(id, matrix) {
  const { kind, icon } = parts[id],
    face = picture(`part ${id}`, 46, 46, 2.6, (g) => drawIcon(g, icon, 23, 23, 22, KINDS[kind].ink, 2.2));
  put(partShape(kind), matrix, KINDS[kind].colour, { front: face, size: [46, 46, 12] });
}
function drawPartsInTheAir() {
  const { held } = bench;
  if (held?.kind === 'part') {
    const [x, y] = unproject(held.shownX, held.shownY, HELD_PART_Z);
    drawPart(
      held.part,
      placeAt(x, y, HELD_PART_Z, (held.y - held.shownY) * -0.012, (held.x - held.shownX) * 0.012, 0, 1.25),
    );
  }
  for (const { part, from, to, progress, startSize, endSize } of flights) {
    const way = 1 - Math.pow(1 - Math.min(1, progress), 2.2),
      arc = Math.sin(way * Math.PI),
      goal = typeof to === 'function' ? to() : to,
      [x, y, z] = from.map((start, i) => start + (goal[i] - start) * way);
    drawPart(part, placeAt(x, y, z + arc * 60, arc * 0.7, 0, way * 0.8, startSize + (endSize - startSize) * way));
  }
}

/* ---- the tiles ---- */
const PIN_ICON = 'M12 16v6M8 3h8M9 3v7l-3 4v2h12v-2l-3-4V3'; // for keys that are on every page
function tileFace(id, isShared) {
  const { name, kind, icon, span } = parts[id],
    { ink } = KINDS[kind];
  return picture(`face ${id} ${isShared}`, tileWidth(span), TILE.height, 1.5, (g, w) => {
    drawIcon(g, icon, w / 2, 39, 39, ink, 2);
    if (isShared) drawIcon(g, PIN_ICON, w - 15, 17, 15, ink, 2);
    writeToFit(g, name, w / 2, 81, 14.5, ink, w - 8);
  });
}
/* The wooden back: a hole for the part, and what the key does. */
function tileBack(id, isEmpty) {
  const { brief, span } = parts[id];
  return picture(isEmpty ? `empty back ${span}` : `back ${id}`, tileWidth(span), TILE.height, 2.6, (g, w) => {
    const shade = g.createRadialGradient(w / 2 - 3, 31, 6, w / 2, 36, 25);
    shade.addColorStop(0, '#160c06');
    shade.addColorStop(0.8, '#4a2c15');
    shade.addColorStop(1, '#2a1708');
    g.fillStyle = shade;
    g.beginPath();
    g.arc(w / 2, 36, 24.5, 0, 7);
    g.fill();
    g.strokeStyle = '#fff6';
    g.lineWidth = 0.8;
    g.beginPath();
    g.arc(w / 2, 36.5, 24.7, 0.5, 2.6);
    g.stroke();
    if (!isEmpty) writeInside(g, brief, w / 2, [68, TILE.height - 3], 7.6, '#2f1a0a', w - 12);
  });
}
function drawTile(tile) {
  const matrix = matrixOf(tile),
    size = [tileWidth(parts[tile.shows].span), TILE.height, TILE.depth],
    showsBack = Math.cos(tile.ry) < 0.4 || tile.nudge > 0;
  put(box(...size, 14, 5), matrix, tile.colour, {
    surface: SURFACE.tile,
    front: tileFace(tile.shows, tile.isShared),
    back: showsBack ? tileBack(tile.part, tile.isWaiting) : null,
    size,
    seed: tile.seed,
  });
  if (!showsBack || tile.isWaiting) return;
  const out = tile.pulledOut,
    inSocket = placeAt(-out * 27, -13 + out * 3, -TILE.depth / 2 - 3 - out * 12, 0, Math.PI, out * 0.22);
  drawPart(tile.part, multiply(matrix, inSocket));
}

/* ---- the aerial and the cable ---- */
function drawAerial() {
  const { rz, size: length } = aerial,
    along = (distance) => [AERIAL.x + Math.cos(rz) * distance, AERIAL.y + Math.sin(rz) * distance];
  put(cylinder(11, 20, 3), placeAt(AERIAL.x, AERIAL.y, 10), DARK);
  [5.5, 4, 2.8].forEach((radius, i) => {
    const rod = box(34, radius * 2, radius * 2, radius * 0.9, radius * 0.8);
    put(rod, placeAt(...along(17 + 28 * i * length), 17, 0, 0, rz), i ? STEEL : '#b9bec6', { surface: SURFACE.metal });
  });
  put(ball(7.5), placeAt(...along(36 + 56 * length), 17), '#dc3f27');
  if (bench.link !== 'wifi' || bench.held) return;
  const waves = picture('waves', 60, 60, 1.5, (g) => {
    g.strokeStyle = CREAM;
    g.lineCap = 'round';
    g.lineWidth = 3;
    for (const radius of [15, 24]) {
      g.beginPath();
      g.arc(18, 42, radius, -1.2, 0);
      g.stroke();
    }
  });
  const [x, y] = along(74);
  lay(waves, x + 18, y - 3, 1, 60, 60);
}

function drawCable() {
  const cos = Math.cos(plug.rz),
    sin = Math.sin(plug.rz),
    onPlug = (x, y) => [plug.x + cos * x - sin * y, plug.y + sin * x + cos * y],
    at = (x, y, z) => placeAt(...onPlug(x, y), z, 0, 0, plug.rz);
  put(box(26, 32, 17, 6, 3), at(0, 0, plug.z), DARK);
  put(box(16, 16, 8, 2, 1), at(0, 22, plug.z), STEEL, { surface: SURFACE.metal });
  put(box(12, 3, 2, 1, 0.4), at(0, 2, plug.z + 8.6), YELLOW, { glow: bench.link === 'usb' ? 0.8 : 0 });
  put(box(24, 8, 22, 2, 1), placeAt(USB.x, PANEL.top + 1, 11), '#4a4450'); // the socket in the panel
  // A curve from the plug off the top of the bench
  const [a, b, c, d] = [onPlug(0, -14), onPlug(0, -60), [1130, plug.y + 6], [1240, -120]];
  const line = Array.from({ length: 41 }, (_, i) => {
    const t = i / 40,
      u = 1 - t,
      bend = (k) => u * u * u * a[k] + 3 * u * u * t * b[k] + 3 * u * t * t * c[k] + t * t * t * d[k];
    return [bend(0), bend(1), plug.z * u + 5 * t];
  });
  put(cable(line, 4.2), placeAt(0, 0, 0), YELLOW);
}

/* ---- undo, sound and the tweezers ---- */
function drawControls() {
  const { x, y } = UNDO_KNOB,
    isHovered = bench.hover?.type === 'undo' && !bench.byKeyboard,
    knob = cached('knob', () =>
      extrude(
        around((angle) => 20 + 0.8 * Math.cos(angle * 18)),
        20,
        3,
      ),
    ),
    arrow = picture('undo', 44, 44, 1.5, (g) =>
      drawIcon(g, 'M9 14L4 9l5-5M4 9h10a6 6 0 0 1 0 12h-3', 22, 22, 24, '#2a1a0a', 2.4),
    );
  put(cylinder(25, 6, 2), placeAt(x, y, 3), SOCKET);
  put(knob, placeAt(x, y, isHovered ? 19 : 16, 0, 0, undoKnob.rz), canUndo() ? YELLOW : '#b9a87e', {
    front: arrow,
    size: [44, 44, 20],
  });
  put(box(54, 28, 8, 13, 2), placeAt(SOUND_SWITCH.x, SOUND_SWITCH.y, 4), SOCKET);
  put(
    cylinder(11, 14, 3),
    placeAt(SOUND_SWITCH.x - 13 + 26 * soundSwitch.x, SOUND_SWITCH.y, 14),
    bench.sound ? '#35c27c' : '#a9a3ab',
  );
}

const PRONG_LENGTH = 250;
const PRONG = [
  [-125, -2, -0.05, -1],
  [60, -7, 0, -1],
  [125, -7, 0.7, -0.7],
  [125, 7, 0.7, 0.7],
  [60, 7, 0, 1],
  [-125, 2, -0.05, 1],
];
function drawTweezers() {
  const angle = 0.86,
    cos = Math.cos(angle),
    sin = Math.sin(angle),
    prong = cached('prong', () => extrude(PRONG, 5, 1.5));
  for (const side of [-1, 1]) {
    const gap = (4 + 9 * (1 - tweezers.size)) * side,
      along = PRONG_LENGTH / 2 - 4,
      aside = gap / 2 + side * 3;
    const matrix = placeAt(
      tweezers.x + cos * along - sin * aside,
      tweezers.y + sin * along + cos * aside,
      tweezers.z + 34,
      0,
      -0.26,
      angle - gap / PRONG_LENGTH + side * 0.022,
    );
    put(prong, matrix, '#e8b24a', { surface: SURFACE.metal });
  }
}
