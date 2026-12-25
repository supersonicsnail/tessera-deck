/* Everything that can be clicked or reached with the keyboard, and what a click does. */
import {
  choosePlace,
  explainConnection,
  flipScreen,
  moveTurnedTo,
  putBack,
  switchSound,
  turnKey,
  usePart,
} from './actions.js';
import { undo } from './history.js';
import {
  AERIAL,
  GRID,
  MAT,
  PLACES,
  SCREEN_LIST,
  SOUND_SWITCH,
  TILE,
  UNDO_KNOB,
  USB,
  placeCentre,
  screenY,
  tileCentre,
  tileWidth,
} from './layout.js';
import { COLUMNS, SCREENS } from './model.js';
import { parts } from './parts.js';
import { bench } from './state.js';
import { nameOf, spanOf, tileAt } from './tiles.js';
import { project, seenAt } from './view.js';

/* group -> its name for screen readers. The arrow keys stay within a group when they can. */
export const GROUPS = {
  keys: 'Keys on the panel',
  mat: 'Key turned over',
  parts: 'Parts',
  screens: 'Screens',
  link: 'Connection',
  tools: 'Tools',
};

/* A thing is {id, group, area, name, use} and says what it is: a `place`, `part`, `screen` or `type`. */
function placeThings() {
  return PLACES.filter((place) => !tileAt[place] || tileAt[place].place === place).map((place) => {
    const tile = tileAt[place],
      span = tile ? spanOf(tile) : 1,
      isTurned = !!tile && tile === bench.turned;
    const use = () => {
      if (bench.asking?.use === 'move') moveTurnedTo(place);
      else if (isTurned) putBack();
      else if (tile) turnKey(tile);
      else choosePlace(place);
    };
    const where = `row ${Math.floor(place / COLUMNS) + 1}, column ${(place % COLUMNS) + 1}`;
    return {
      id: placeId(place),
      group: 'keys',
      place,
      area: seenAt(...tileCentre(place, span), tile ? 35 : 8, tileWidth(span), TILE.height),
      name: `${tile ? nameOf(tile) : 'Empty place'}, ${where}${tile?.isShared ? ', on every page' : ''}${isTurned ? ', turned over' : ''}`,
      use,
    };
  });
}
function matThings() {
  if (!bench.turned) return [];
  const area = { x: MAT.tileX - 98, y: MAT.tileY - 108, w: 196, h: 214 };
  return [
    {
      id: 'mat',
      group: 'mat',
      type: 'mat',
      area,
      name: `${nameOf(bench.turned)}, turned over. Put it back`,
      use: putBack,
    },
  ];
}
function partThings() {
  return Object.entries(bench.tray.cells).map(([part, [x, y]]) => ({
    id: partId(part),
    group: 'parts',
    part,
    area: seenAt(x, y + 8, 8, 71, 54),
    name: `${parts[part].name} part. ${parts[part].does}`,
    use: () => usePart(part),
  }));
}
function screenThings() {
  return SCREENS.map(({ id, name }, i) => {
    const isShown = bench.shownScreens.has(id),
      state = id === 'keys' ? 'always shown' : isShown ? 'shown' : 'hidden';
    return {
      id: `screen-${id}`,
      group: 'screens',
      screen: id,
      area: seenAt(
        isShown ? SCREEN_LIST.x : SCREEN_LIST.hiddenX,
        screenY(i),
        30,
        SCREEN_LIST.width,
        SCREEN_LIST.height,
      ),
      name: `${name} screen, ${state}`,
      use: () => flipScreen(id),
    };
  });
}
function otherThings() {
  const isUsb = bench.link === 'usb';
  const button = (id, group, area, name, use) => ({ id, group, type: id, area, name, use });
  const aerialArea = isUsb
    ? { x: AERIAL.x - 14, y: AERIAL.y - 23, w: 112, h: 26 }
    : { x: AERIAL.x - 12, y: AERIAL.y - 89, w: 66, h: 92 };
  const plugArea = isUsb ? seenAt(USB.x, 72, 20, 40, 48) : seenAt(USB.x + 43, 51, 20, 46, 54);
  return [
    button('aerial', 'link', aerialArea, 'Wi-Fi aerial', explainConnection),
    button('plug', 'link', plugArea, `USB cable, ${isUsb ? 'plugged in' : 'unplugged'}`, explainConnection),
    { ...button('undo', 'tools', seenAt(UNDO_KNOB.x, UNDO_KNOB.y, 20, 50, 50), 'Undo', undo), mayRepeat: true },
    button(
      'sound',
      'tools',
      seenAt(SOUND_SWITCH.x, SOUND_SWITCH.y, 12, 56, 34),
      `Sounds, ${bench.sound ? 'on' : 'off'}`,
      switchSound,
    ),
  ];
}
export const allThings = () => [...placeThings(), ...matThings(), ...partThings(), ...screenThings(), ...otherThings()];
export const placeId = (place) => `place-${place}`;
export const partId = (part) => `part-${part}`;

/* The thing at a point, or null. The last one lies on top. */
export function thingAt(x, y) {
  const isIn = ({ area }) => x >= area.x && x <= area.x + area.w && y >= area.y && y <= area.y + area.h + 6;
  return allThings().findLast(isIn) || null;
}

/* The place on the panel at a point, or -1. */
export const placeUnder = (x, y) =>
  PLACES.findIndex((place) => {
    const [middleX, middleY] = project(...placeCentre(place), 20);
    return Math.abs(x - middleX) < GRID.column / 2 + 2 && Math.abs(y - middleY) < GRID.row / 2 + 2;
  });
