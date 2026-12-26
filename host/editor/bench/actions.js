/* What people do on the bench: use a part, move a key, take it off, turn it over, hide a screen. */
import { describe } from './describe.js';
import { commit, showKeys } from './history.js';
import { attempt, say, sayProblem, sayWaiting } from './message.js';
import * as model from './model.js';
import { fly, nudge, refuseToHide, socketOf } from './motion.js';
import { parts } from './parts.js';
import * as pc from './pc.js';
import { click, thud } from './sound.js';
import { animate, bench, calm, changed } from './state.js';
import { addSteps, newName } from './steps.js';
import { nameOf, sharedKeysNote, tileAt, turnOver } from './tiles.js';

const idOf = (place) => place + 1; // model.js counts places from 1
const PART_ON_TRAY_Z = 14;
let backTimer = 0; // puts a key back by itself after it was changed

/* ---- the mat ---- */
export function turnKey(tile) {
  keepTurned();
  if (bench.turned) bench.turned.isWaiting = false;
  bench.asking = null;
  bench.turned = tile;
  click();
  changed();
}
/* Puts the turned key back in its place. Also forgets the question that was asked. */
export const putBack = () => turnKey(null);
/* After it was changed it goes back by itself. Whoever does something else before that is done with it. */
export const finishTurn = () => backTimer && putBack();

/* A key that just changed goes back by itself, but not from someone who is using its buttons. */
export function keepTurned() {
  clearTimeout(backTimer);
  backTimer = 0;
}

/* The next part is for something: a chosen place, or the turned key's next step or hold. Null: never mind. */
export function askFor(use, place) {
  bench.asking = use && { use, place };
  changed();
}
/* A click on an empty place chooses it; another click lets it go. */
export function choosePlace(place) {
  const wasChosen = bench.asking?.place === place;
  putBack();
  if (!wasChosen) askFor('place', place);
}

/* ---- using a part ---- */
/* Where the next key goes: the given place, else the one of the question that was asked, else the turned key's. No `target`
   means the next empty place. `part` is what is there now. */
function aimAt(place) {
  finishTurn();
  if (bench.asking?.use === 'move') bench.asking = null; // a part is no place: it replaces the turned key as usual
  const { page, asking, turned } = bench,
    target = place ?? asking?.place ?? turned?.place;
  return { page, asking, turned, place, target, part: tileAt[target]?.part };
}
/* Whether something else was chosen, or put there, since then. */
function hasMoved({ page, asking, turned, place, target, part }) {
  if (target === undefined) return false;
  if (bench.page !== page || tileAt[target]?.part !== part) return true;
  return place === null && (bench.asking !== asking || bench.turned !== turned);
}

/* Every way of choosing something ends here: the tray, the writing line, a file, a shortcut.
   Without a `place` the bench decides. `flight` is {part, from}: what flies there, and from where.
   `aim` is where the key was meant to go when it was chosen; finding it may have taken a while. */
export function useKey(key, place = null, flight = null, aim = aimAt(place)) {
  if (hasMoved(aim))
    throw new Error(`${key.label} was not added, because you clicked something else. Choose it again.`);
  const { asking, target } = aim;
  if (place === null && asking && asking.use !== 'place') return addToKey(key, asking);
  if (target !== undefined) return putKey(key, target, flight, asking);
  putInNextPlace(key, flight, aim.page);
}

/* The next empty place of a page. That may not be the page that is shown now, when finding the key took a while. */
function putInNextPlace(key, flight, page) {
  const existing = model.find(bench.config, key);
  if (existing) return pointOut(key, existing);
  const names = model.pages(bench.config);
  if (!names.includes(page)) page = bench.page; // it was taken away
  const empty = model.firstEmpty(bench.config, page, key.span);
  if (empty && page !== bench.page) {
    const config = model.put(bench.config, page, empty, key);
    return commit({ config }, `${key.label} is on Page ${names.indexOf(page) + 1}, where you chose it`);
  }
  if (empty) {
    if (bench.asking?.place === empty - 1) bench.asking = null; // that place was chosen for another key, but is taken now
    return putKey(key, empty - 1, flight);
  }
  const added = model.addPage(bench.config);
  Object.assign(bench, { asking: null, turned: null });
  commit(
    { config: model.put(added.config, added.page, 1, key), page: added.page },
    `That page was full. ${key.label} is on a new page`,
  );
}

function addToKey(key, asking) {
  const { use, place } = asking;
  bench.asking = null;
  if (!key.actions?.length) {
    bench.asking = asking; // still waiting for a part that does something
    changed();
    return sayProblem(`${key.label} only shows something, so it can't be used here. Choose another part.`);
  }
  const tile = tileAt[place];
  if (use === 'hold') return editKey(tile, { hold_actions: key.actions }, `When held: ${describe(key)}`);

  const old = keyOf(tile),
    changes = addSteps(old, key.actions);
  let note = `Then: ${describe(key)}`;
  if (key.confirm && !old.confirm) {
    // A tap must not run this by accident. The panel can't do that on a key that has something else for a hold or a double press.
    if (old.hold_actions?.length || old.double_actions?.length) {
      changed();
      return sayProblem(
        `${old.label} already has its own hold, and ${key.label} needs one too. Put it on another key.`,
      );
    }
    changes.confirm = true;
    note += `. ${old.label} now has to be held to run`;
  }
  editKey(tile, changes, note);
}

function pointOut(key, { page, id }) {
  if (bench.page !== page) Object.assign(bench, { page, asking: null, turned: null });
  showKeys();
  nudge(tileAt[id - 1]);
  say(`${key.label} is already on your panel`);
}

/* `asking` is the question this answers. It stays when the key does not fit, so that another part can go there. */
function putKey(key, place, flight, asking) {
  const old = tileAt[place],
    config = model.put(bench.config, bench.page, idOf(place), key);
  if (bench.asking === asking) bench.asking = null;
  if (old && flight) old.isWaiting = true;
  const isShared = model.at(config, bench.page)[place].pinned,
    note = old ? `${nameOf(old)} is now ${key.label}` : `${key.label} is on your panel`;
  commit({ config }, isShared ? `${note}, on every page` : note);
  const tile = tileAt[place];
  if (flight) flyTo(tile, flight, !old);
  keepTurned(); // the time starts again after another change
  if (tile === bench.turned)
    backTimer = setTimeout(() => tile === bench.turned && !bench.asking && putBack(), calm.matches ? 500 : 1100);
}

function flyTo(tile, { part, from }, isNew) {
  if (isNew) {
    // The part itself becomes the tile
    const [x, y, z] = from;
    Object.assign(tile, { x, y, z: z + 60 });
    return animate();
  }
  const isTurned = tile === bench.turned;
  const land = () => {
    tile.isWaiting = false;
    if (tile !== bench.turned) turnOver(tile);
    tile.v.z += 240;
    thud(520, 0.16, 0.04);
    animate();
  };
  fly(
    part,
    from,
    () => (tile === bench.turned ? socketOf(tile) : [tile.x, tile.y, tile.z + 20]),
    land,
    1.1,
    isTurned ? 2 : 1,
  );
  animate();
}

/* Uses a key that has to be found first, and says so when that takes a moment. It still goes where it was meant to go. */
function useFound(find, waiting, place = null, flight = null) {
  const aim = aimAt(place),
    { asking } = aim;
  if (asking?.isBusy) return; // the first answer is on its way
  return attempt(async () => {
    if (asking) asking.isBusy = true;
    const stopWaiting = sayWaiting(waiting);
    try {
      const key = await find();
      if (key) useKey(key, place, flight, aim);
    } finally {
      stopWaiting();
      if (asking) asking.isBusy = false;
    }
  });
}

/* Uses a part from the tray. A program's key is only asked for now, because its real icon takes a moment. */
export function usePart(id, place = null, from = [...bench.tray.cells[id], PART_ON_TRAY_Z]) {
  const part = parts[id],
    find = async () => (part.key ??= await pc.programKey(part.program));
  return useFound(find, `Getting ${part.name} ready…`, place, { part: id, from });
}
export const useProgram = (target) => useFound(() => pc.programKey(target), 'Getting the program ready…');
export const useFile = () => useFound(() => pc.pickFile(), 'Waiting for you to choose a program or file…');

/* ---- changing the keys ---- */
export const keyOf = (tile) => parts[tile.part].key;

export const editKey = (tile, changes, note) =>
  attempt(() => commit({ config: model.edit(bench.config, bench.page, idOf(tile.place), changes) }, note));

export function renameKey(tile, label) {
  const key = keyOf(tile);
  editKey(tile, newName(key, label), key.states?.length ? 'Renamed. The panel now always shows this name' : 'Renamed');
}

export function moveKey(tile, place) {
  const other = tileAt[place];
  if (tile.place === place || other === tile) return animate();
  return attempt(() => {
    const config = model.move(bench.config, bench.page, idOf(tile.place), idOf(place));
    commit({ config }, other ? `${nameOf(tile)} and ${nameOf(other)} swapped places` : `${nameOf(tile)} moved`);
    tile.isSwapping = true;
  });
}

/* The turned key goes to the place that was clicked after "Move". When it does not fit, another place can be clicked. */
export function moveTurnedTo(place) {
  const { config, turned } = bench;
  moveKey(turned, place);
  if (bench.config !== config || turned === tileAt[place]) putBack();
}

export function takeOff(tile) {
  bench.asking = null;
  const config = model.remove(bench.config, bench.page, idOf(tile.place));
  commit({ config }, `${nameOf(tile)} is off your panel. Undo brings it back`);
}

export const tryKey = (key) => attempt(async () => say((await pc.tryKey(key)).message));

/* ---- pages and screens ---- */
export function showPage(page) {
  Object.assign(bench, { page, turned: null, asking: null });
  showKeys();
}
export function addPage() {
  bench.asking = bench.turned = null;
  commit(model.addPage(bench.config), `New page. ${sharedKeysNote()}`);
}

export function setScreen(id, shown) {
  const { name, fixed } = model.screens(bench.config).find((screen) => screen.id === id);
  if (fixed) {
    refuseToHide(id);
    say(`${name} always stays`);
    return animate();
  }
  if (shown && !bench.shownScreens.has(id) && bench.shownScreens.size + (bench.config.panel?.shortcuts?.length || 0) >= 7) {
    say('The sidebar is full. Hide a screen first.');
    return animate();
  }
  commit({ config: model.setScreen(bench.config, id, shown) }, `${name} is ${shown ? 'on your panel' : 'hidden'}`);
  click();
}
export const flipScreen = (id) => setScreen(id, !bench.shownScreens.has(id));

export function switchSound() {
  bench.sound = !bench.sound;
  click();
  changed();
}
export const explainConnection = () =>
  say(bench.link === 'usb' ? 'Pull the cable out and it uses Wi-Fi' : 'Plug the cable in and it uses USB');
