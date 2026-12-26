/* The keys as plain data. Nothing here touches the page or the PC: every change returns a new config. */
import { stable } from './same.js';
import { stepsByState, stepsOf } from './steps.js';

export const COLUMNS = 7;
export const ROWS = 4;
export const COUNT = COLUMNS * ROWS; // places are numbered from 1, along the rows
const OLD_GRID = [6, 3]; // the grid of a page that names none, as in host/key_grid.py
/* The screens down the side of the panel, from top to bottom. */
export const SCREENS = [
  { id: 'keys', name: 'Keys' }, // always shown
  { id: 't3', name: 'T3' },
  { id: 'mixer', name: 'Mixer' },
  { id: 'spotify', name: 'Spotify' },
  { id: 'discord', name: 'Discord' },
  { id: 'todo', name: 'To-do' },
  { id: 'status', name: 'PC' },
  { id: 'couch', name: 'Couch' },
];
const DEFAULT_SCREENS = ['keys', 't3', 'mixer', 'status'];

const copy = (value) => JSON.parse(JSON.stringify(value));
const spanOf = (key) => key.span || 1;
const smallestSpan = (key) => (key.live ? 2 : 1); // what is shown live needs the room
const columnOf = (id) => (id - 1) % COLUMNS;
export const overlaps = (a, b) => a.id < b.id + spanOf(b) && b.id < a.id + spanOf(a);
const isBottomRow = (id) => id > COUNT - COLUMNS;
const profileOf = (config) => config.profiles[config.default_profile];

/* "Press key 5" and "change key 5" steps name a key by its place, so they follow it when it moves. */
function renumber(value, newId) {
  if (Array.isArray(value)) return value.forEach((item) => renumber(item, newId));
  if (!value || typeof value !== 'object') return;
  if (value.type === 'press') value.id = newId(value.id);
  if (value.type === 'state') value.button = newId(value.button);
  Object.values(value).forEach((item) => renumber(item, newId));
}

function renumbered(keys, from, to) {
  const next = copy(keys);
  renumber(next, (id) => (id === from ? to : id));
  return next;
}

/* Key numbers count along the rows, so a page made for a smaller grid gets new numbers for the same places. */
function widen(list, grid) {
  const [columns, rows] = typeof grid === 'string' ? grid.split('x').map(Number) : grid || OLD_GRID;
  if (columns === COLUMNS) return;
  if (columns > COLUMNS || rows > ROWS)
    throw new Error('This page is larger than the panel. Change it in the full editor.');
  const newId = (id) =>
    Number.isInteger(id) && id > 0 && id <= columns * rows
      ? Math.floor((id - 1) / columns) * COLUMNS + ((id - 1) % columns) + 1
      : id;
  for (const key of list) {
    key.id = newId(key.id);
    renumber(key, newId);
  }
}

/* An older config may have keys of one page in the bottom row. The panel shows them on every page, unless two are in each
   other's way. As shared_row() in host/key_grid.py. */
function shareBottomRow({ pages, pinned }) {
  const lists = Object.values(pages),
    found = lists.flat().filter((key) => isBottomRow(key.id));
  const isAlone = (key) => ![...pinned, ...found].some((other) => other !== key && overlaps(other, key));
  const shared = found.filter(isAlone);
  for (const list of lists) list.splice(0, list.length, ...list.filter((key) => !shared.includes(key)));
  pinned.push(...shared);
}

/* A wide key may run into a pinned one when its page was made on another grid. As on the panel, such a key gets narrower.
   One that the panel has no room for there, and so hides, moves to an empty place, or it would get lost here. */
function fitAround(list, pinned) {
  const isUnder = (key, pin) => pin.id === key.id && spanOf(key) <= spanOf(pin); // hidden, but in nobody's way
  const isInTheWay = (key) => pinned.some((pin) => overlaps(pin, key) && !isUnder(key, pin));
  for (const key of list.filter(isInTheWay)) {
    const span = widthsOf(key).find((width) => !isInTheWay({ ...key, span: width }));
    if (span) setPlace(key, { id: key.id, span });
  }
  for (const key of list.filter(isInTheWay)) moveAside(key, list, pinned);
}

/* From as wide as it is to as narrow as it may be. */
const widthsOf = (key) => Array.from({ length: spanOf(key) - smallestSpan(key) + 1 }, (_, i) => spanOf(key) - i);

function setPlace(key, { id, span }) {
  Object.assign(key, { id, span });
  if (span === 1) delete key.span;
}

function moveAside(key, list, pinned) {
  const old = key.id,
    others = [...pinned, ...list.filter((other) => other !== key)];
  const isFree = ({ id, span }) => inRow(id, span) === id && !others.some((other) => overlaps(other, { id, span }));
  // Not in the bottom row: there it would be on every page.
  const ids = Array.from({ length: COUNT - COLUMNS }, (_, i) => i + 1),
    room = widthsOf(key)
      .flatMap((span) => ids.map((id) => ({ id, span })))
      .find(isFree);
  // A step of a pinned key may mean this place on every page, and other pages keep their key there.
  const isMeant = JSON.stringify(pinned) !== JSON.stringify(renumbered(pinned, old, 0));
  if (room && !isMeant) {
    list.forEach((other) => renumber(other, (id) => (id === old ? room.id : id)));
    setPlace(key, room);
  } else if (!pinned.some((pin) => pin.id === old)) {
    // Otherwise it can stay hidden, as the host takes it like that.
    throw new Error(`There is no room for ${key.label || 'a key'}. Move it in the full editor first.`);
  }
}

/* A copy whose main profile uses the 7 x 4 grid everywhere, with every key where the panel shows it. */
export function forPanel(config) {
  const next = copy(config),
    profile = profileOf(next);
  profile.grids ??= {};
  for (const [name, list] of Object.entries(profile.pages)) {
    widen(list, profile.grids[name]);
    profile.grids[name] = [COLUMNS, ROWS];
  }
  profile.pinned ??= [];
  widen(profile.pinned, profile.pinned_grid);
  profile.pinned_grid = [COLUMNS, ROWS];
  shareBottomRow(profile);
  Object.values(profile.pages).forEach((list) => fitAround(list, profile.pinned));
  return next;
}

function listsOf(config, page) {
  const profile = profileOf(config);
  if (!Object.hasOwn(profile.pages, page)) throw new Error('That page is not there any more.');
  return { own: profile.pages[page], pinned: profile.pinned };
}

function checkPlace(id) {
  if (!Number.isInteger(id) || id < 1 || id > COUNT) throw new Error('That place is not on the panel.');
}

function placesOf(own, pinned) {
  const places = Array(COUNT).fill(null);
  const show = (key, isPinned) => {
    for (let x = 0; x < spanOf(key) && key.id + x <= COUNT; x++) {
      places[key.id + x - 1] = { key, id: key.id, pinned: isPinned, covered: x > 0 };
    }
  };
  own.filter((key) => !pinned.some((pin) => overlaps(pin, key))).forEach((key) => show(key, false));
  pinned.forEach((key) => show(key, true));
  return places;
}

export function pages(config) {
  return Object.keys(profileOf(config).pages);
}

export function at(config, page) {
  const { own, pinned } = listsOf(forPanel(config), page);
  return placesOf(own, pinned);
}

const fits = (places, id, span) =>
  columnOf(id) + span <= COLUMNS && places.slice(id - 1, id - 1 + span).every((place) => !place);

function firstFree(places, span) {
  for (let id = 1; id <= COUNT; id++) if (fits(places, id, span)) return id;
  return null;
}

/* The first empty place wide enough for a key, or null when the page has none. */
export function firstEmpty(config, page, span = 1) {
  return firstFree(at(config, page), span);
}

/* The bottom row is for pinned keys, which are on every page. Only keys that are in each other's way stay on their page. */
export function isBottomRowShared(config) {
  return Object.values(profileOf(forPanel(config)).pages).every((list) => !list.some((key) => isBottomRow(key.id)));
}

/* Puts a key on a place; on a shared bottom row it is pinned. What was there is replaced; its neighbours stay, so a wide key may become narrower. */
export function put(config, page, id, key) {
  checkPlace(id);
  const next = forPanel(config),
    { own, pinned } = listsOf(next, page),
    places = placesOf(own, pinned);
  const old = places[id - 1],
    isPinned = old ? old.pinned : isBottomRow(id) && isBottomRowShared(next),
    start = old ? old.id : id;
  const wanted = spanOf(key),
    smallest = smallestSpan(key);
  // A pinned key shows on every page, so no page may have a key where it grows.
  const used = isPinned
    ? pages(next).map((name) => placesOf(next.profiles[next.default_profile].pages[name], pinned))
    : [places];
  const free = (place) => !place || place.key === old?.key;
  let span = 1;
  while (span < wanted && columnOf(start) + span < COLUMNS && used.every((list) => free(list[start - 1 + span])))
    span++;
  if (span < smallest) throw new Error('This key needs two places next to each other.');
  const placed = { ...copy(key), id: start };
  if (span > 1) placed.span = span;
  else delete placed.span;
  const list = isPinned ? pinned : own;
  // Page keys hidden under the new one go too, or they would clash with it.
  const kept = list.filter((other) => other !== old?.key && !overlaps(other, placed));
  list.splice(0, list.length, ...kept, placed);
  return next;
}

/* A step of a pinned key names another key by its place, and each page may have its own key there. Call this before a
   move, and the function it gives afterwards: that makes the steps follow, or throws when they can't on every page. */
function followFromPinned(profile) {
  const { pinned } = profile,
    names = Object.keys(profile.pages);
  const keysAt = (id) => names.map((name) => [...pinned, ...profile.pages[name]].find((key) => key.id === id));
  const meant = new Map();
  const remember = (id) => {
    meant.set(id, keysAt(id));
    return id;
  };
  pinned.forEach((key) => renumber(key, remember));
  return () => {
    for (const key of pinned) {
      renumber(key, (id) => {
        const before = meant.get(id),
          now = before.find(Boolean)?.id ?? id;
        if (keysAt(now).every((found, i) => found === before[i])) return now;
        throw new Error(
          `${key.label || 'A key'} works on the key in this place on every page. Change that in the full editor first.`,
        );
      });
    }
  };
}

/* Swaps two places. A pinned key moves on every page, so each page's own key makes way for it. */
export function move(config, page, from, to) {
  checkPlace(from);
  checkPlace(to);
  const next = forPanel(config),
    profile = profileOf(next),
    { own, pinned } = listsOf(next, page),
    places = placesOf(own, pinned);
  const first = places[from - 1],
    second = places[to - 1];
  if (!first) throw new Error('There is no key there to move.');
  if (second?.key === first.key) return next;
  const start = first.id,
    end = inRow(second ? second.id : to, spanOf(first.key)),
    joinsSharedRow = !first.pinned && !second && isBottomRow(end) && isBottomRowShared(next);
  const followPinned = followFromPinned(profile),
    newIds = new Map([[start, end]]),
    swapped = new Set([first.key]);
  first.key.id = end;
  if (second) {
    second.key.id = inRow(start, spanOf(second.key));
    newIds.set(second.id, second.key.id);
    swapped.add(second.key);
  }
  if (pinned.some((a, i) => pinned.some((b, j) => i < j && overlaps(a, b))))
    throw new Error('A key that stays on every page is in the way.');
  for (const name of first.pinned || second?.pinned ? pages(next) : [page]) {
    const list = profile.pages[name],
      numbers = new Map(newIds);
    // A key that a pinned key already covered stays where it is: nobody saw it, so nothing changes for it.
    const covered = new Set(name === page ? list.filter((key) => !places.some((place) => place?.key === key)) : []);
    makeWay(list, pinned, { swapped, covered, vacated: start, numbers });
    list.forEach((key) => renumber(key, (id) => numbers.get(id) ?? id));
  }
  if (first.key.id === start) throw new Error('This key is too wide for that place.');
  followPinned();
  if (joinsSharedRow) pinned.push(...own.splice(own.indexOf(first.key), 1));
  return next;
}

/* The place itself, or the last one in its row where a key this wide still fits. */
const inRow = (id, span) => Math.min(id, id - columnOf(id) + COLUMNS - span);

/* After a swap, moves each key that is now overlapped: to the place that came free, else to the first empty one. */
function makeWay(list, pinned, { swapped, covered, vacated, numbers }) {
  for (const key of [...list].sort((a, b) => swapped.has(b) - swapped.has(a))) {
    if (covered.has(key)) continue;
    const others = [...pinned, ...list.filter((other) => other !== key && !covered.has(other))];
    const clash = others.find((other) => overlaps(other, key));
    if (!clash) continue;
    if (swapped.has(key) && !pinned.includes(clash) && !swapped.has(clash)) continue; // the neighbour makes way instead
    const taken = placesOf(
        others.filter((other) => !pinned.includes(other)),
        pinned,
      ),
      span = spanOf(key);
    const id = fits(taken, vacated, span) ? vacated : firstFree(taken, span);
    if (!id) throw new Error('There is no room on this page.');
    numbers.set(key.id, id);
    key.id = id;
  }
}

export function remove(config, page, id) {
  checkPlace(id);
  const next = forPanel(config),
    { own, pinned } = listsOf(next, page),
    place = placesOf(own, pinned)[id - 1];
  if (!place) return next;
  const list = place.pinned ? pinned : own;
  list.splice(list.indexOf(place.key), 1);
  return next;
}

/* Changes some fields of a key; a field set to undefined or null is taken away. */
export function edit(config, page, id, changes) {
  checkPlace(id);
  const place = at(config, page)[id - 1];
  if (!place) throw new Error('There is no key there to change.');
  const key = { ...place.key, ...changes };
  for (const name of Object.keys(key)) if (key[name] === undefined || key[name] === null) delete key[name];
  return put(config, page, place.id, key);
}

export function addPage(config) {
  const next = forPanel(config),
    profile = profileOf(next);
  let number = pages(next).length + 1;
  while (Object.hasOwn(profile.pages, `page${number}`)) number++;
  const page = `page${number}`;
  profile.pages[page] = [];
  profile.grids[page] = [COLUMNS, ROWS];
  return { config: next, page };
}

/* What a key does. A widget has no steps, so what it shows is what makes it the same. */
function purpose(key) {
  const steps = stepsOf(key);
  if (!steps) return { states: stepsByState(key) };
  if (steps.length) return { actions: steps };
  return { live: key.live, gauge: key.gauge, label: key.live || key.gauge ? undefined : key.label };
}

export function find(config, key) {
  const wanted = stable(purpose(key));
  for (const page of pages(config)) {
    const place = at(config, page).find((item) => item && !item.covered && stable(purpose(item.key)) === wanted);
    if (place) return { page, id: place.id };
  }
  return null;
}

function chosenScreens(config) {
  const chosen = (config.panel?.screens || DEFAULT_SCREENS).map((id) => (id === 'agents' ? 't3' : id));
  return chosen.includes('keys') ? chosen : ['keys', ...chosen];
}

/* Every screen, and whether it is shown. */
export function screens(config) {
  const chosen = chosenScreens(config);
  return SCREENS.map((screen) => ({ ...screen, shown: chosen.includes(screen.id), fixed: screen.id === 'keys' }));
}

export function setScreen(config, id, shown) {
  if (!SCREENS.some((screen) => screen.id === id)) throw new Error('The panel has no screen like that.');
  const next = copy(config),
    chosen = chosenScreens(config),
    wanted = shown || id === 'keys';
  const screens = wanted ? [...new Set([...chosen, id])] : chosen.filter((name) => name !== id);
  next.panel = { ...next.panel, screens };
  return next;
}
