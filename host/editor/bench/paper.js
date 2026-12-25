/* The buttons and boxes that lie on the bench: the pages, and what can be done with a turned key. */
import { addPage, askFor, editKey, keepTurned, keyOf, showPage, takeOff, tryKey, useFile, useKey } from './actions.js';
import { isSecondClick } from './clicks.js';
import { describe } from './describe.js';
import { attempt } from './message.js';
import { pages } from './model.js';
import { pressedShortcut, shortcutKey } from './shortcuts.js';
import { bench } from './state.js';

const pageRow = document.getElementById('pages'),
  tools = document.getElementById('tools');

export function make(tag, props = {}, ...children) {
  const element = Object.assign(document.createElement(tag), props);
  element.append(...children);
  return element;
}
export const button = (text, onclick) => make('button', { type: 'button', textContent: text, onclick });
const note = (text) => make('p', { textContent: text });

/* What the buttons were made for. */
const situation = () => [bench.config, bench.page, bench.turned, bench.asking];
const isStill = (before) => situation().every((value, i) => value === before[i]);

/* The buttons stay as they are while one is pressed. Leaving the name box saves the name, for example, and the button
   that was pressed then still has to be there. If anything else changed meanwhile, the click no longer counts. */
let isPressed = false,
  isOutdated = false,
  pressedIn = [];
const paper = document.getElementById('paper');
paper.addEventListener(
  'pointerdown',
  () => {
    isPressed = true;
    pressedIn = situation();
  },
  true,
);
paper.addEventListener(
  'click',
  (event) => {
    const isByMouse = event.detail > 0;
    if (isByMouse && (isSecondClick() || !isStill(pressedIn))) event.stopPropagation();
  },
  true,
);
for (const type of ['pointerdown', 'keydown']) tools.addEventListener(type, keepTurned);
for (const end of ['pointerup', 'pointercancel'])
  addEventListener(end, () =>
    setTimeout(() => {
      isPressed = false;
      if (isOutdated) drawPaper();
    }),
  );

/* Something that takes the place of the tools, such as a question, until it is answered or something changes. */
let shownInstead = null; // the situation it is for
function showInstead(...elements) {
  shownInstead = situation();
  tools.replaceChildren(...elements);
}
function backToTools() {
  shownInstead = null;
  drawPaper();
}

export function drawPaper() {
  isOutdated = isPressed;
  if (isPressed) return;
  pageRow.replaceChildren(
    ...pages(bench.config).map((page, i) =>
      make('button', {
        type: 'button',
        textContent: `Page ${i + 1}`,
        ariaCurrent: page === bench.page ? 'page' : null,
        onclick: () => showPage(page),
      }),
    ),
    button('Add a page', addPage),
  );
  if (shownInstead && isStill(shownInstead)) return;
  shownInstead = null;
  const { turned, asking } = bench;
  tools.replaceChildren(...(!turned ? waysToAdd() : asking ? question(turned, asking) : keyTools(turned)));
}

const waysToAdd = () => [button('Choose a program or file', useFile), button('Use a shortcut', recordShortcut)];

function question(tile, { use }) {
  const { label } = keyOf(tile);
  return [
    note(use === 'hold' ? `What should holding ${label} do?` : `What should ${label} do next?`),
    note('Click a part in the tray, or find it at the top.'),
    button('Cancel', () => askFor(null)),
    ...waysToAdd(),
  ];
}

function keyTools(tile) {
  const key = keyOf(tile),
    steps = key.actions || [],
    hasHold = key.hold_actions?.length > 0;
  const buttons = [
    button('Try it', () => tryOrAsk(keyOf(tile))),
    button('Take off', () => takeOff(tile)),
    button('Also do…', () => askFor('step', tile.place)),
  ];
  if (key.confirm) {
    buttons.push(note('Hold this key for a moment to run it.'));
    // Not for commands: one of those may put the PC to sleep or shut it down
    if (!steps.some((step) => step.type === 'shell'))
      buttons.push(button('Run with a tap', () => editKey(tile, { confirm: null }, 'A tap runs it now')));
  } else if (hasHold)
    buttons.push(button('Stop hold', () => editKey(tile, { hold_actions: null }, 'Holding it does nothing extra now')));
  else buttons.push(button('When held…', () => askFor('hold', tile.place)));
  if (steps.length > 1)
    buttons.push(button('Remove last step', () => editKey(tile, { actions: steps.slice(0, -1) }, 'Step removed')));
  if (hasHold)
    buttons.push(
      make('p', { className: 'steps', textContent: 'When held: ' + describe({ actions: key.hold_actions }) }),
    );
  return [nameBox(tile, key), ...buttons];
}

/* A key that has to be held on the panel must not run after one click here either. What runs is the key that was shown. */
function tryOrAsk(key) {
  if (!key.confirm) return tryKey(key);
  const cancel = button('Cancel', backToTools);
  const run = button('Run it now', () => {
    backToTools();
    tryKey(key);
  });
  const question = make('p', { className: 'question', textContent: `Run ${key.label} on this PC now?` });
  showInstead(question, cancel, run, make('p', { className: 'steps', textContent: describe(key) }));
  cancel.focus();
}

function nameBox(tile, key) {
  const box = make('input', {
    className: 'name',
    value: key.label || '',
    maxLength: 24,
    ariaLabel: 'Name of this key',
  });
  box.onkeydown = ({ key: pressed }) => pressed === 'Enter' && box.blur();
  box.onchange = () => {
    const label = box.value.trim();
    if (label) editKey(tile, { label }, 'Renamed');
    else box.value = key.label || '';
    pressedIn = situation();
  };
  return box;
}

/* Listens for one key combination, which then becomes a key like any other part. */
export function recordShortcut() {
  const listener = button('Press the keys now');
  showInstead(listener, button('Cancel', backToTools));
  listener.focus();
  listener.onkeydown = (event) => {
    if (event.key === 'Escape') return backToTools();
    if (event.key === 'Tab' && !event.ctrlKey && !event.altKey) return; // on to the Cancel button
    event.preventDefault();
    event.stopPropagation();
    const keys = pressedShortcut(event);
    if (!keys) return;
    shownInstead = null;
    attempt(() => useKey(shortcutKey(keys)));
  };
}
