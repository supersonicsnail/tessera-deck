/* Changing the keys: every change can be undone, and is saved straight away. */
import { say, sayProblem } from './message.js';
import { merge } from './merge.js';
import { forPanel, pages } from './model.js';
import { same } from './same.js';
import { forgetFlights, refuseKnob, turnKnob } from './motion.js';
import * as pc from './pc.js';
import { click } from './sound.js';
import { animate, bench, changed } from './state.js';
import { matchTiles } from './tiles.js';

const past = [], // each entry is {config, page}
  future = [];
let saving = Promise.resolve(),
  savedConfig = null, // the keys as they were last saved; null before the first change
  hasLost = false; // whether a change could not be saved, since saveNow asked

export const isUnsaved = () => savedConfig !== null && bench.config !== savedConfig;
export const canUndo = () => past.length > 0;

/* Shows the config and the page as they are now. The page may have been taken away, here or in another window. */
export function showKeys() {
  if (!pages(bench.config).includes(bench.page)) bench.page = pages(bench.config)[0];
  matchTiles();
  changed();
}

/* Makes a change: a new config, and the page to show if that changes too. */
export function commit({ config, page = bench.page }, note) {
  savedConfig ??= bench.config;
  past.push({ config: bench.config, page: bench.page });
  future.length = 0;
  Object.assign(bench, { config: forPanel(config), page });
  say(note);
  showKeys();
  save();
}

/* One at a time. Each saves the keys as they are by then, so an older change never overwrites a newer one. */
function save() {
  saving = saving.then(async () => {
    if (!isUnsaved()) return;
    const sent = bench.config;
    try {
      const saved = await pc.save(sent, bench.revision);
      bench.revision = saved.revision;
      takeOver(saved.config, sent);
    } catch (error) {
      hasLost = true;
      if (error.current) return startFrom(error.current, error.message);
      if (error.status === 400 && bench.config === sent) putBackSaved();
      sayProblem('Not saved: ' + error.message);
    }
  });
}

/* Waits until every change is saved, and tries one again that failed. True when a change could not be saved. */
export async function saveNow() {
  hasLost = false;
  save();
  await saving;
  return hasLost || isUnsaved();
}

/* The host refused these keys. Without this it would refuse every later change too. */
function putBackSaved() {
  bench.config = savedConfig;
  // Steps made since then hold refused keys too, so they go
  const saved = past.findLastIndex(({ config }) => same(config, savedConfig));
  if (saved >= 0) bench.page = past.splice(saved)[0].page;
  Object.assign(bench, { asking: null, turned: null });
  forgetFlights();
  showKeys();
}

/* Makes the changes since `base` again, one by one, on what another window saved. One that both windows made something
   else of is left out, so it does not take the others with it. */
function replay(base, theirs) {
  const now = { config: bench.config, page: bench.page },
    first = past.findLastIndex(({ config }) => config === base),
    states = first >= 0 ? [...past.slice(first), now] : [{ ...now, config: base }, now]; // undone since then
  const steps = []; // what can be undone, as in `past`
  let config = theirs;
  for (let i = 1; i < states.length; i++) {
    try {
      const next = merge(states[i - 1].config, states[i].config, config);
      steps.push({ config, page: states[i - 1].page });
      config = next;
    } catch {} // left out
  }
  return { config, steps, isComplete: steps.length === states.length - 1 };
}

/* Another window changed the same key. What is on the panel now counts, and nothing before it can be undone. */
function startFrom({ config, revision }, problem) {
  const mine = replay(savedConfig, config);
  past.splice(0, past.length, ...mine.steps);
  future.length = 0;
  Object.assign(bench, { config: mine.config, revision, asking: null, turned: null });
  forgetFlights();
  savedConfig = config;
  showKeys();
  sayProblem('Not saved: ' + problem);
  save(); // the changes that are left
}

/* Another window or the tray menu may have changed something too. That also goes into what can be undone, or the next
   undo would take it away. A step that changed the same thing is dropped for the same reason. */
function takeOver(saved, sent) {
  const newest = bench.config;
  if (!same(saved, sent)) {
    const mine = replay(sent, saved);
    const withTheirs = (step) => {
      try {
        return [{ ...step, config: merge(sent, step.config, saved) }];
      } catch {
        return [];
      }
    };
    for (const steps of [past, future]) steps.splice(0, steps.length, ...steps.flatMap(withTheirs));
    if (!mine.isComplete) {
      hasLost = true;
      sayProblem('A change of yours was lost: the same key was changed in another window.');
    }
    bench.config = mine.config;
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
