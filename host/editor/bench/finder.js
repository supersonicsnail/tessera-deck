/* The line at the top: finds a program or action, and understands requests like "swap Steam and Discord". */
import {
  keepTurned,
  moveKey,
  renameKey,
  setScreen,
  showPage,
  takeOff,
  useFile,
  useKey,
  useProgram,
} from './actions.js';
import { button, make, recordShortcut } from './paper.js';
import { attempt } from './message.js';
import { bench } from './state.js';
import { nameOf, tileAt } from './tiles.js';
import { read } from './words.js';

const line = document.getElementById('line'),
  list = document.getElementById('answers');
let answers = [],
  chosen = 0;

/* What choosing an answer does now. While a turned key waits for its next step or its hold, a new key becomes that;
   otherwise it replaces the turned key. */
function titleOf({ title, do: job }) {
  const { asking, turned } = bench;
  if (!/^(add|program|file|shortcut)$/.test(job.kind)) return title;
  if (asking?.use === 'hold') return title.replace(/^Add/, 'When held:');
  if (asking?.use === 'step') return title.replace(/^Add/, 'Then:');
  if (asking || !turned) return title;
  const replace = `Replace ${nameOf(turned)}${turned.isShared ? ' on every page' : ''}`;
  return title.startsWith('Add ')
    ? `${replace} with ${title.slice(4)}`
    : `${replace}: ${title[0].toLowerCase()}${title.slice(1)}`;
}

function drawAnswers() {
  list.hidden = !answers.length;
  line.ariaExpanded = String(!list.hidden);
  list.replaceChildren(
    ...answers.map((answer, i) => {
      const option = button(titleOf(answer), () => choose(answer));
      option.role = 'option';
      option.ariaSelected = String(i === chosen);
      option.onpointerdown = (event) => event.preventDefault(); // the line keeps the focus, or the list would close
      if (answer.detail) option.append(make('small', { textContent: answer.detail }));
      return option;
    }),
  );
}
function close() {
  answers = [];
  line.value = '';
  drawAnswers();
}

/* kind of answer -> how it is done. Keys are named by their id, which counts places from 1. */
const keyAt = (id) => tileAt[id - 1];
const JOBS = {
  add: ({ key }) => useKey(key),
  program: ({ target }) => useProgram(target),
  file: useFile,
  shortcut: recordShortcut,
  replace: ({ key, id }) => useKey(key, id - 1),
  remove: ({ id }) => takeOff(keyAt(id)),
  rename: ({ id, label }) => renameKey(keyAt(id), label),
  swap: ({ from, to }) => moveKey(keyAt(from), to - 1),
  screen: ({ id, shown }) => setScreen(id, shown),
};
function choose({ do: job }) {
  close();
  line.blur();
  attempt(() => {
    if (job.page && job.page !== bench.page) showPage(job.page);
    return JOBS[job.kind](job);
  });
}

line.oninput = () => {
  keepTurned(); // the answers say what happens to that key
  answers = []; // should reading fail, Enter must not do what the old text said
  answers = line.value.trim() ? read(line.value, bench) : [];
  chosen = 0;
  drawAnswers();
};
line.onblur = () => setTimeout(() => document.activeElement !== line && close(), 150);
line.onkeydown = (event) => {
  const step = { ArrowDown: 1, ArrowUp: -1 }[event.key];
  if (step && answers.length) {
    event.preventDefault();
    chosen = (chosen + step + answers.length) % answers.length;
    drawAnswers();
  } else if (event.key === 'Enter' && answers[chosen]) choose(answers[chosen]);
  else if (event.key === 'Escape') {
    close();
    line.blur();
  }
};
