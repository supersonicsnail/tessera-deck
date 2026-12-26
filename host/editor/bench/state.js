/* Everything the bench knows. Other files change it, then call changed() or redraw(). */

export const bench = {
  // What is saved. `config` is the truth; the tiles are matched to it (tiles.js).
  config: null,
  revision: null, // of the file on disk that `config` came from
  page: '',

  // What this PC has
  programs: [], // {name, target}
  icons: {}, // icon id -> svg
  hasSharedRow: true, // the bottom row is the same on every page, as in `config`
  shownScreens: new Set(), // ids of the screens on the panel's side, as in `config`
  link: 'off', // how the panel is connected: 'usb', 'wifi' or 'off'
  tray: { groups: [], cells: {} }, // see layOutTray()

  // What the person is doing
  turned: 0, // the tile that lies turned over on the mat
  asking: null, // what the next part is for: {use: 'place' | 'step' | 'hold', place}; or 'move': where the turned key goes
  held: null, // what is being carried, see carry.js
  hover: null, // the thing under the mouse, see things.js
  byKeyboard: false, // the keyboard was used last, not the mouse
  focusArea: null, // where the keyboard is, as {x, y, w, h}
  sound: true,
};

let listeners = { paper() {}, hands() {}, picture() {} };
/* Start-up says who draws the buttons and texts, the keyboard's buttons, and the picture. */
export function connect(parts) {
  listeners = parts;
}
/* The picture has to move. */
export const animate = () => listeners.picture();
/* Something was picked up, put down or focused. */
export function redraw() {
  listeners.hands();
  listeners.picture();
}
/* The keys, the page or the question on the mat changed. */
export function changed() {
  listeners.paper();
  redraw();
}

export const calm = matchMedia('(prefers-reduced-motion: reduce)');
