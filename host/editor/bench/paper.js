/* The buttons and boxes that lie on the bench: the pages, and what can be done with a turned key. */
import { addPage, askFor, editKey, keyOf, showPage, takeOff, tryKey, useFile, useKey } from './actions.js';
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

/* Leaving the name box saves the name. When a click on a button did that, the button has to stay until it is clicked. */
let isPressed = false,
  isOutdated = false;
document.getElementById('paper').addEventListener('pointerdown', () => (isPressed = true), true);
for (const end of ['pointerup', 'pointercancel'])
  addEventListener(end, () =>
    setTimeout(() => {
      isPressed = false;
      if (isOutdated) drawPaper();
    }),
  );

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
    button('Try it', () => (key.confirm ? askToTry(tile, key) : tryKey(tile))),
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

/* On the panel this key has to be held, so one click must not run it here either. Nor may a double click:
   Cancel lies where "Try it" was, and the second click of two does nothing. */
function askToTry(tile, key) {
  const answer = (text, job) => button(text, ({ detail }) => detail < 2 && job());
  const cancel = answer('Cancel', drawPaper);
  const run = answer('Run it now', () => {
    drawPaper();
    tryKey(tile);
  });
  const question = make('p', { className: 'question', textContent: `Run ${key.label} on this PC now?` });
  tools.replaceChildren(question, cancel, run, make('p', { className: 'steps', textContent: describe(key) }));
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
  };
  return box;
}

/* Listens for one key combination, which then becomes a key like any other part. */
export function recordShortcut() {
  const listener = button('Press the keys now');
  tools.replaceChildren(listener, button('Cancel', drawPaper));
  listener.focus();
  listener.onkeydown = (event) => {
    if (event.key === 'Escape') return drawPaper();
    if (event.key === 'Tab' && !event.ctrlKey && !event.altKey) return; // on to the Cancel button
    event.preventDefault();
    event.stopPropagation();
    const keys = pressedShortcut(event);
    if (keys) attempt(() => useKey(shortcutKey(keys)));
  };
}
