/* The tiles on the panel: the current page of the config as things that move. */
import { rgb } from './colour.js';
import { COUNT, at, isBottomRowShared, screens } from './model.js';
import { OFFSTAGE } from './layout.js';
import { KINDS, partOf, parts } from './parts.js';
import { body } from './springs.js';
import { bench } from './state.js';

export const tiles = new Set(); // also those that are on their way out
export const tileAt = Array(COUNT).fill(null); // place -> tile; a wide tile is in every place it covers

let made = 0;
function newTile(part) {
  const tile = body({
    ...OFFSTAGE,
    place: -1, // the first place it covers, or -1 when it is no longer on the page
    isShared: false, // it is on every page
    part, // what it is
    shows: part, // what is painted on it; becomes `part` halfway through a turn
    turns: 0,
    isWaiting: false, // for a part that is still flying to it
    seed: ++made * 0.37,
    colour: [...rgb(KINDS[parts[part].kind].colour)],
    delay: 0, // seconds before it starts to move
    nudge: 0, // seconds left of a wave, to point it out
    pulledOut: 0, // how far a part held over the mat pushes the old one out, 0 to 1
  });
  tiles.add(tile);
  return tile;
}

/* Matches the tiles to the config, so that a key that moved travels there and a key that changed turns over. */
export function matchTiles() {
  const before = [...tileAt],
    free = new Set(before.filter(Boolean));
  let keys = at(bench.config, bench.page).flatMap((spot, place) =>
    spot && !spot.covered ? [{ place, part: partOf(spot.key), isShared: spot.pinned }] : [],
  );
  tileAt.fill(null);
  const take = (tile, { place, part, isShared }) => {
    free.delete(tile);
    Object.assign(tile, { place, isShared });
    tileAt.fill(tile, place, place + parts[part].span);
    if (tile.part === part) return;
    tile.part = part;
    if (tile !== bench.turned && !tile.isWaiting) turnOver(tile);
  };
  /* Gives each key that `find` has a tile for that tile, and leaves the others for the next step. */
  const match = (find) => {
    keys = keys.filter((key) => {
      const tile = find(key);
      if (tile) take(tile, key);
      return !tile;
    });
  };
  const isFree = (tile) => free.has(tile);
  match(({ place, part }) => isFree(before[place]) && before[place].part === part && before[place]);
  match(({ part }) => [...free].find((tile) => tile.part === part));
  match(({ place, part }) => (isFree(before[place]) ? before[place] : newTile(part)));
  for (const tile of free) tile.place = -1;
  if (bench.turned?.place === -1) bench.turned = null;
  bench.hasSharedRow = isBottomRowShared(bench.config);
  bench.shownScreens = new Set(screens(bench.config).flatMap(({ id, shown }) => (shown ? [id] : [])));
}

/* Turns a tile once around, if it has something new to show. */
export function turnOver(tile) {
  if (tile.shows !== tile.part) tile.turns++;
}

export const nameOf = (tile) => parts[tile.part].name;
export const spanOf = (tile) => parts[tile.part].span;

/* Which keys are on every page. */
export const sharedKeysNote = () =>
  `${bench.hasSharedRow ? 'The bottom row stays' : 'Keys with a pin stay'} on every page`;
