/* The line at the top: finds a program or action, and understands requests like "swap Steam and Discord". */
import { editKey, moveKey, setScreen, showPage, takeOff, useFile, useKey, useProgram } from './actions.js';
import { button, make, recordShortcut } from './paper.js';
import { attempt } from './message.js';
import { bench } from './state.js';
import { tileAt } from './tiles.js';
import { read } from './words.js';

const line = document.getElementById('line'),
  list = document.getElementById('answers');
let answers = [],
  chosen = 0;

/* While a turned key waits for its next step or its hold, adding something means giving it that. */
function titleOf({ title, do: job }) {
  const use = bench.asking?.use;
  if (!/^(add|program)$/.test(job.kind) || !/^(step|hold)$/.test(use)) return title;
  return title.replace(/^Add/, use === 'hold' ? 'When held:' : 'Then:');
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
  rename: ({ id, label }) => editKey(keyAt(id), { label }, 'Renamed'),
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
