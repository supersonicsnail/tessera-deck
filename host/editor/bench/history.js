/* Changing the keys: every change can be undone, and is saved straight away. */
import { say, sayProblem } from './message.js';
import { same } from './model.js';
import { forgetFlights, refuseKnob, turnKnob } from './motion.js';
import * as pc from './pc.js';
import { click } from './sound.js';
import { animate, bench, changed } from './state.js';
import { matchTiles } from './tiles.js';

const past = [], // each entry is {config, page}
  future = [];
let saving = Promise.resolve();

export const canUndo = () => past.length > 0;

/* Shows the config and the page as they are now. */
export function showKeys() {
  matchTiles();
  changed();
}

/* Makes a change: a new config, and the page to show if that changes too. */
export function commit({ config, page = bench.page }, note) {
  past.push({ config: bench.config, page: bench.page });
  future.length = 0;
  Object.assign(bench, { config, page });
  say(note);
  showKeys();
  save();
}

/* One at a time and in order, so that an older change never overwrites a newer one. */
function save() {
  const { config } = bench;
  saving = saving
    .then(async () => {
      const saved = await pc.save(config, bench.revision);
      bench.revision = saved.revision;
      if (saved.merged) takeOver(saved.merged, config);
    })
    .catch((error) => sayProblem('Not saved: ' + error.message));
}

/* Another window changed something too. Its changes also go into what can be undone, or undo would take them away. */
function takeOver(merged, sent) {
  const theirs = Object.keys(merged).filter((part) => !same(merged[part], sent[part]));
  for (const entry of [bench, ...past, ...future]) {
    entry.config = { ...entry.config };
    for (const part of theirs) if (same(entry.config[part], sent[part])) entry.config[part] = merged[part];
  }
  showKeys();
}

function step(from, to, direction, note) {
  const entry = from.pop();
  if (!entry) {
    refuseKnob();
    return animate();
  }
  to.push({ config: bench.config, page: bench.page });
  Object.assign(bench, entry, { asking: null, turned: null });
  forgetFlights();
  turnKnob(direction);
  click();
  say(note);
  showKeys();
  save();
}
export const undo = () => step(past, future, -1, 'Undone');
export const redo = () => step(future, past, 1, 'Done again');
