/* The buttons and boxes that lie on the bench: the pages, and what can be done with a turned key. */
import {
  addPage,
  askFor,
  editKey,
  keepTurned,
  keyOf,
  renameKey,
  showPage,
  takeOff,
  tryKey,
  useFile,
  useKey,
} from './actions.js';
import { isSecondClick } from './clicks.js';
import { describe } from './describe.js';
import { focusOn } from './hands.js';
import { attempt } from './message.js';
import { pages } from './model.js';
import { pressedShortcut, shortcutKey } from './shortcuts.js';
import { bench } from './state.js';
import { placeId } from './things.js';
import { canRemoveLastStep, removeLastStep, runsCommand } from './steps.js';

const pageRow = document.getElementById('pages'),
  tools = document.getElementById('tools');
const MOST_NAMED_PAGES = 5; // more would lie over the connection

export function make(tag, props = {}, ...children) {
  const element = Object.assign(document.createElement(tag), props);
  element.append(...children);
  return element;
}
export const button = (text, onclick) => make('button', { type: 'button', textContent: text, onclick });
const note = (text) => make('p', { textContent: text });

const situation = () => [bench.config, bench.page, bench.turned, bench.asking];
const isStill = (before) => situation().every((value, i) => value === before[i]);
let shownFor = [], // the situation that the buttons were drawn for
  usableIn = []; // the one they may be used in: the same, or the same key with its new name

/* The buttons stay as they are while one is pressed. Leaving the name box saves the name, for example, and the button
   that was pressed then still has to be there. After any other change a click on an old button does not count. */
let isPressed = false,
  isOutdated = false;
const paper = document.getElementById('paper');
paper.addEventListener('pointerdown', () => (isPressed = true), true);
paper.addEventListener(
  'click',
  (event) => {
    const isByMouse = event.detail > 0;
    if (!isStill(usableIn) || (isByMouse && isSecondClick())) event.stopPropagation();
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

/* Shows something else in place of the tools, such as a question, until it is answered or the situation changes. */
function showInstead(...elements) {
  shownFor = usableIn = situation();
  tools.replaceChildren(...elements);
}
function backToTools() {
  shownFor = [];
  drawPaper();
}

/* A change from outside must not take the name box away from someone who is writing in it. */
function isNaming() {
  const [, , turned, asking] = shownFor;
  return tools.querySelector('.name:focus') && bench.turned === turned && bench.asking === asking;
}
tools.addEventListener('focusout', () => isOutdated && drawPaper());

export function drawPaper() {
  if (isStill(shownFor)) return;
  isOutdated = isPressed || isNaming();
  if (isOutdated) return;
  shownFor = usableIn = situation();
  drawPages();
  const { turned, asking } = bench;
  tools.replaceChildren(...(!turned ? waysToAdd() : asking ? question(turned, asking) : keyTools(turned)));
}

/* With many pages the buttons only have room for the number. Even more pages scroll. */
function drawPages() {
  const names = pages(bench.config),
    areMany = names.length > MOST_NAMED_PAGES;
  const tabs = names.map((page, i) => {
    const tab = button(areMany ? `${i + 1}` : `Page ${i + 1}`, () => showPage(page));
    tab.ariaLabel = `Page ${i + 1}`;
    if (page === bench.page) tab.ariaCurrent = 'page';
    return tab;
  });
  const strip = make('div', { className: 'strip' }, ...tabs);
  pageRow.replaceChildren(
    ...(areMany ? [make('span', { textContent: 'Page' })] : []),
    strip,
    button('Add a page', addPage),
  );
  tabs[names.indexOf(bench.page)]?.scrollIntoView({ block: 'nearest', inline: 'center' });
}

const waysToAdd = () => [button('Choose a program or file', useFile), button('Use a shortcut', recordShortcut)];

function question(tile, { use }) {
  const { label } = keyOf(tile);
  if (use === 'move')
    return [
      note(`Where should ${label} go?`),
      note('Click a place on the panel. A key that is already there swaps with it.'),
      button('Cancel', () => askFor(null)),
    ];
  return [
    note(use === 'hold' ? `What should holding ${label} do?` : `What should ${label} do next?`),
    note('Click a part in the tray, or find it at the top.'),
    button('Cancel', () => askFor(null)),
    ...waysToAdd(),
  ];
}

function keyTools(tile) {
  const key = keyOf(tile),
    hasHold = key.hold_actions?.length > 0;
  const buttons = [
    button('Try it', () => tryOrAsk(keyOf(tile))),
    button('Move…', () => askWhere(tile)),
    button('Take off', () => takeOff(tile)),
    button('Also do…', () => askFor('step', tile.place)),
  ];
  if (key.confirm) {
    // Not for commands: one of those may put the PC to sleep or shut it down
    if (!runsCommand(key))
      buttons.push(button('Tap to run', () => editKey(tile, { confirm: null }, 'A tap runs it now')));
  } else if (hasHold)
    buttons.push(button('Stop hold', () => editKey(tile, { hold_actions: null }, 'Holding it does nothing extra now')));
  else buttons.push(button('When held…', () => askFor('hold', tile.place)));
  if (canRemoveLastStep(key))
    buttons.push(button('Remove step', () => editKey(tile, removeLastStep(key), 'Last step removed')));
  if (hasHold)
    buttons.push(
      make('p', { className: 'hold', textContent: 'When held: ' + describe({ actions: key.hold_actions }) }),
    );
  if (key.confirm) buttons.push(make('p', { className: 'hold', textContent: 'Hold this key for a moment to run it.' }));
  return [nameBox(tile, key), ...buttons];
}

function askWhere(tile) {
  askFor('move', tile.place);
  if (bench.byKeyboard) focusOn(placeId(tile.place));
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
    const label = box.value.trim(),
      isUsable = isStill(usableIn);
    if (label) renameKey(tile, label);
    else box.value = key.label || '';
    if (isUsable) usableIn = situation();
  };
  return box;
}

/* Listens for one key combination, which then becomes a key like any other part. */
export function recordShortcut() {
  const listener = button('Press the keys now');
  showInstead(listener, button('Cancel', backToTools));
  listener.focus();
  listener.onkeydown = (event) => {
    const isAlone = !(event.ctrlKey || event.shiftKey || event.altKey || event.metaKey);
    if (isAlone && event.key === 'Escape') return backToTools();
    if (isAlone && event.key === 'Tab') return; // on to the Cancel button
    event.preventDefault();
    event.stopPropagation();
    const keys = pressedShortcut(event);
    if (!keys) return;
    shownFor = [];
    attempt(() => useKey(shortcutKey(keys)));
  };
}
