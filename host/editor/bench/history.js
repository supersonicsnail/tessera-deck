/* Changing the keys: every change can be undone, and is saved straight away. */
import { say, sayProblem } from './message.js';
import { pages } from './model.js';
import { same } from './same.js';
import { forgetFlights, refuseKnob, turnKnob } from './motion.js';
import * as pc from './pc.js';
import { click } from './sound.js';
import { animate, bench, changed } from './state.js';
import { matchTiles } from './tiles.js';

const past = [], // each entry is {config, page}
  future = [];
let saving = Promise.resolve(),
  savedConfig = null; // the keys as they were last saved

export const canUndo = () => past.length > 0;

/* Shows the config and the page as they are now. */
export function showKeys() {
  matchTiles();
  changed();
}

/* Makes a change: a new config, and the page to show if that changes too. */
export function commit({ config, page = bench.page }, note) {
  savedConfig ??= bench.config;
  past.push({ config: bench.config, page: bench.page });
  future.length = 0;
  Object.assign(bench, { config, page });
  say(note);
  showKeys();
  save();
}

/* One at a time. Each saves the keys as they are by then, so an older change never overwrites a newer one. */
function save() {
  saving = saving.then(async () => {
    const sent = bench.config;
    if (sent === savedConfig) return;
    try {
      const saved = await pc.save(sent, bench.revision);
      bench.revision = saved.revision;
      takeOver(saved.config, sent);
    } catch (error) {
      if (error.status === 400 && bench.config === sent) putBackSaved();
      sayProblem('Not saved: ' + error.message);
    }
  });
}

/* The host refused these keys. Without this it would refuse every later change too. */
function putBackSaved() {
  bench.config = savedConfig;
  // Steps made since then hold refused keys too, so they go
  const saved = past.findLastIndex(({ config }) => same(config, savedConfig));
  if (saved >= 0) bench.page = past.splice(saved)[0].page;
  if (!pages(savedConfig).includes(bench.page)) bench.page = pages(savedConfig)[0];
  Object.assign(bench, { asking: null, turned: null });
  forgetFlights();
  showKeys();
}

/* Another window or the tray menu may have changed something too. Its parts of the config also go into what can be
   undone, or the next undo would take them away. A step where that part was different is dropped for the same reason. */
function takeOver(saved, sent) {
  const parts = Object.keys({ ...sent, ...saved }), // a part only `sent` has was taken away by them
    theirs = parts.filter((part) => !same(saved[part], sent[part])),
    newest = bench.config;
  if (theirs.length) {
    const hasSame = ({ config }) => theirs.every((part) => same(config[part], sent[part]));
    const withTheirs = (config) => {
      const next = { ...config };
      for (const part of theirs) {
        if (part in saved) next[part] = saved[part];
        else delete next[part];
      }
      return next;
    };
    for (const steps of [past, future]) {
      const kept = steps.filter(hasSame).map(({ config, page }) => ({ config: withTheirs(config), page }));
      steps.splice(0, steps.length, ...kept);
    }
    if (!hasSame(bench)) sayProblem('Your last change was lost: the keys were changed in another window.');
    bench.config = withTheirs(newest);
    if (!pages(bench.config).includes(bench.page)) bench.page = pages(bench.config)[0];
    showKeys();
  }
  savedConfig = newest === sent ? bench.config : saved;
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
