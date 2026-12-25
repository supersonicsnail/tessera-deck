/* "Make keys from Windows": the desktop on the left, the panel on the right. One click on a thing makes it a key.
   GrabModel changes the configuration, GrabWords understands the writing line, GrabBackend talks to Windows. */
(() => {
const Model = GrabModel, Words = GrabWords, Backend = GrabBackend;
const COLOURS = {'#64B5F6': 'Blue', '#4DD0E1': 'Turquoise', '#35D07F': 'Green', '#B388FF': 'Purple', '#FFB74D': 'Orange', '#FF8A80': 'Red', '#90A4AE': 'Grey'};
const $ = selector => document.querySelector(selector);

let config, revision, programs = [], icons = {}, things = [], problems = {}, link = 'wifi';
let page, undone = [], done = [], landed = null, saving = Promise.resolve();
let selected = null;   // {id} of a key, or {screen}
let waiting = null;    // what the next thing you pick is for: {use: 'place'|'change'|'hold'|'step'|'move', id}
let answers = [], answer = 0;

/* ---------- small helpers ---------- */
function make(tag, attributes = {}, ...children) {
  const node = document.createElement(tag);
  for (const [name, value] of Object.entries(attributes)) {
    if (name === 'text') node.textContent = value;
    else if (name.startsWith('on')) node.addEventListener(name.slice(2), value);
    else if (value === true) node.setAttribute(name, '');
    else if (value !== false && value != null) node.setAttribute(name, value);
  }
  node.append(...children.filter(Boolean));
  return node;
}
const button = (text, onclick, cls = 'go') => make('button', {type: 'button', class: cls, text, onclick});
function icon(id) {
  const holder = make('i', {'aria-hidden': 'true', style: 'display:contents'});
  if (id?.startsWith('im:')) holder.append(make('img', {src: `/api/image/${id}`, alt: ''}));  // a program's own icon
  else holder.innerHTML = icons[id] || icons['lc:e11d'] || '';  // from Tessera's own icon pack, never from the desktop
  return holder;
}
let sayTimer;
function say(text) {
  $('#say').textContent = text;
  $('#say').classList.add('up');
  clearTimeout(sayTimer);
  sayTimer = setTimeout(() => $('#say').classList.remove('up'), 3200);
}
const keyAt = id => Model.at(config, page)[id - 1];
const nameOf = key => key.label || 'this key';

/* ---------- changing the panel ---------- */
function change(next, message) {
  done.push({config, page});
  undone = [];
  apply(next);
  say(message + (link === 'off' ? ' It is kept, and sent when the panel is back.' : ''));
}
function apply(next) {
  config = next;
  if (!Model.pages(config).includes(page)) page = Model.pages(config)[0];
  draw();
  saving = saving.then(async () => {
    const saved = await Backend.save(next, revision);
    revision = saved.revision;
    problems = await Backend.problems(next);
    drawKeys();
  }).catch(error => say(`Not saved: ${error.message}`));
}
function step(from, to, word) {
  const last = from.pop();
  if (!last) return;
  to.push({config, page});
  page = last.page;
  selected = waiting = null;
  apply(last.config);
  say(word);
}
const undo = () => step(done, undone, 'Undone.');
const redo = () => step(undone, done, 'Done again.');

/* Every way of choosing something ends here: the desktop, the writing line, a file, a shortcut. */
function give(key) {
  try { place(key); }
  catch (error) { draw(); say(error.message); }  // for example a wide key without room
}
function place(key) {
  const want = waiting;
  waiting = null;
  if (want?.use === 'hold') return finish(want.id, Model.edit(config, page, want.id, {hold_actions: key.actions}), `Holding it now: ${Model.describe(key)}.`);
  if (want?.use === 'step') return finish(want.id, Model.edit(config, page, want.id, {actions: [...(keyAt(want.id).key.actions || []), ...key.actions]}), `Then: ${Model.describe(key)}.`);
  if (want?.use === 'change') return finish(want.id, Model.put(config, page, want.id, key), `${nameOf(key)} replaced ${nameOf(keyAt(want.id).key)}.`);
  if (want?.use === 'place') return finish(want.id, Model.put(config, page, want.id, key), `${nameOf(key)} is on your panel.`);
  const there = Model.find(config, key);
  if (there) {
    page = there.page;
    select(there.id);
    return say(`${nameOf(key)} is already on your panel.`);
  }
  const id = roomFor(key);
  if (!id) return showFull(key);
  finish(id, Model.put(config, page, id, key), `${nameOf(key)} is on your panel.`);
}
/* The first empty place where the key fits: a clock or a timer is two places wide. */
function roomFor(key) {
  const first = Model.firstEmpty(config, page);
  if (!first || (key.span || 1) < 2) return first;
  return Model.at(config, page).findIndex((spot, index, all) => !spot && !all[index + 1] && index % 7 < 6 && index + 1 < all.length) + 1;
}
function finish(id, next, message) {
  selected = {id};
  landed = id;
  change(next, message);
}
function moveTo(from, to) {
  waiting = null;
  if (from === to) return draw();
  const other = keyAt(to);
  const text = other ? `${nameOf(keyAt(from).key)} and ${nameOf(other.key)} swapped places.` : `${nameOf(keyAt(from).key)} moved.`;
  try { finish(to, Model.move(config, page, from, to), text); }
  catch (error) { draw(); say(error.message); }
}
function takeOff(id) {
  const name = nameOf(keyAt(id).key);
  selected = waiting = null;
  change(Model.remove(config, page, id), `${name} is off your panel. Undo brings it back.`);
}
async function tryIt(key) {
  try { say((await Backend.run(key)).message); }
  catch (error) { say(error.message); }
}

/* ---------- the panel ---------- */
function select(id) {
  if (waiting?.use === 'move') return moveTo(waiting.id, id);
  const spot = keyAt(id);
  selected = {id: spot?.id || id};
  waiting = spot ? null : {use: 'place', id};
  draw();
}
function drawKeys() {
  const focused = document.activeElement?.dataset?.key, next = Model.firstEmpty(config, page);
  $('#keys').replaceChildren(...Model.at(config, page).map((spot, index) => {
    const id = index + 1, where = `row ${Math.floor(index / 7) + 1}, place ${index % 7 + 1}`;
    if (spot?.covered) return null;  // the wide key on its left covers it
    const classes = ['key', selected?.id === id && 'sel', landed === id && 'land', waiting?.use === 'move' && waiting.id === id && 'held'];
    const place = `grid-area:${Math.floor(index / 7) + 1}/${index % 7 + 1}/auto/span ${spot?.key.span || 1};--c:${spot?.key.color || '#90A4AE'}`;
    if (!spot) return make('button', {class: [...classes, 'empty', next === id && !waiting && 'next'].filter(Boolean).join(' '), style: place, 'data-key': id,
      'aria-label': `Empty place, ${where}`, text: '+', onclick: () => select(id)});
    const problem = problems[`${page}/${spot.id}`];
    return make('button', {class: classes.filter(Boolean).join(' '), style: place, 'data-key': id, title: spot.key.label,
      'aria-label': `${nameOf(spot.key)}, ${where}${problem ? ', needs attention' : ''}`, onclick: () => select(id)},
      icon(spot.key.icon), make('span', {text: spot.key.label}), problem && make('b', {class: 'bad', text: '!'}));
  }).filter(Boolean));
  landed = null;
  if (focused) $(`[data-key="${focused}"]`)?.focus();
}
function drawScreens() {
  const focused = document.activeElement?.dataset?.screen;
  $('#screens').replaceChildren(...Model.screens(config).map(screen => make('button', {
    class: [!screen.shown && 'hide', selected?.screen === screen.id && 'sel'].filter(Boolean).join(' '), 'data-screen': screen.id, text: screen.name,
    'aria-label': `${screen.name} screen, ${screen.shown ? 'shown' : 'hidden'}`,
    onclick: () => { selected = {screen: screen.id}; waiting = null; draw(); }})));
  if (focused) $(`[data-screen="${focused}"]`)?.focus();
}
function drawPages() {
  const list = Model.pages(config);
  $('#pages').replaceChildren(...list.map((name, index) => {
    const tab = button(`Page ${index + 1}`, () => { page = name; selected = waiting = null; draw(); }, '');
    if (name === page) tab.setAttribute('aria-current', 'page');
    return tab;
  }), button('Add a page', addPage, ''));
}
function addPage() {
  const added = Model.addPage(config);
  selected = waiting = null;
  change(added.config, 'New page. The bottom row is the same on every page.');
  page = added.page;
  draw();
}

/* ---------- the card under the panel: what you can do with what you clicked ---------- */
const card = (...children) => $('#card').replaceChildren(...children.filter(Boolean));
const WAITING_TEXT = {
  place: () => 'Click what should go in this place',
  change: name => `Click what ${name} should do instead`,
  hold: name => `Click what holding ${name} should do`,
  step: name => `Click what ${name} should do next`,
  move: name => `Click the new place for ${name}`,
};
function heading() {
  if (!waiting) return 'Click anything to make it a key';
  const spot = keyAt(waiting.id);
  return WAITING_TEXT[waiting.use](spot ? nameOf(spot.key) : '');
}
function ask(use, id) { waiting = {use, id}; draw(); }
function drawCard() {
  if (waiting) return card(make('h2', {text: heading()}),
    make('p', {text: waiting.use === 'move' ? 'Any place on the panel. A used place swaps.' : 'Anything on your desktop, or write it below the desktop.'}),
    make('div', {class: 'row'}, button('Cancel', () => { waiting = null; if (!keyAt(selected?.id || 1)) selected = null; draw(); }),
      waiting.use !== 'move' && button('Choose a file', chooseFile), waiting.use !== 'move' && button('Use a shortcut', showShortcut)));
  if (selected?.screen) return drawScreenCard();
  const spot = selected && keyAt(selected.id);
  if (spot) return drawKeyCard(spot);
  card(make('h2', {text: 'Click a key to change it'}),
    make('p', {text: 'Click a name down the left side to hide or show that screen.'}));
}
function drawKeyCard({id, key}) {
  const name = make('input', {class: 'name', value: key.label, 'aria-label': 'Name of this key', maxlength: 24,
    onkeydown: event => { if (event.key === 'Enter') name.blur(); },
    onchange: () => { if (name.value.trim() && name.value !== key.label) change(Model.edit(config, page, id, {label: name.value.trim()}), 'Renamed.'); }});
  const problem = problems[`${page}/${id}`], steps = key.actions || [];
  card(name,
    make('p', {text: problem || `${Model.describe(key)}.`}),
    make('div', {class: 'row'}, button('Try it', () => tryIt(key), 'go main'), button('Change', () => ask('change', id)), button('Move', () => ask('move', id)),
      button('Icon and colour', () => showLook(id)), button('Take off', () => takeOff(id))),
    steps.length > 1 && stepList(id, steps),
    make('div', {class: 'row'}, button(steps.length ? 'Then do something else too' : 'Give it something to do', () => ask('step', id)),
      button(key.hold_actions?.length ? 'Change what holding does' : 'Do something else when held', () => ask('hold', id)),
      key.hold_actions?.length && button('Stop that', () => change(Model.edit(config, page, id, {hold_actions: undefined}), 'Holding it does nothing extra now.'))),
    key.hold_actions?.length && make('p', {text: `When held: ${Model.describe({...key, actions: key.hold_actions})}.`}));
}
function stepList(id, steps) {
  return make('ol', {class: 'steps', 'aria-label': 'What it does, in order'}, ...steps.map((action, index) => {
    const text = Model.describeAction(action);
    const drop = button('✕', () => change(Model.edit(config, page, id, {actions: steps.filter((_, i) => i !== index)}), 'Step removed.'), '');
    drop.setAttribute('aria-label', `Remove: ${text}`);
    return make('li', {}, make('span', {text: `${index + 1}. ${text}`}), drop);
  }));
}
function drawScreenCard() {
  const screen = Model.screens(config).find(item => item.id === selected.screen);
  const flip = () => change(Model.setScreen(config, screen.id, !screen.shown), `${screen.name} is ${screen.shown ? 'hidden' : 'on your panel'}.`);
  card(make('h2', {text: `${screen.name} screen`}),
    make('p', {text: screen.fixed ? 'This one always stays on the panel.' : screen.shown ? 'It is on your panel.' : 'It is hidden.'}),
    make('div', {class: 'row'}, !screen.fixed && button(screen.shown ? 'Hide it' : 'Show it', flip, 'go main')));
}
function showLook(id) {
  const {key} = keyAt(id), edit = (changes, text) => { change(Model.edit(config, page, id, changes), text); showLook(id); };
  card(make('h2', {text: `How ${nameOf(key)} looks`}),
    make('div', {class: 'row dots', style: 'margin-top:10px'}, ...Object.entries(COLOURS).map(([colour, name]) => make('button', {style: `--c:${colour}`, 'aria-label': name, title: name,
      'aria-pressed': String(key.color === colour), onclick: () => edit({color: colour}, `${name}.`)}))),
    make('div', {class: 'icons'}, ...Object.keys(icons).slice(0, 140).map(id => make('button', {'aria-label': `Icon ${id.slice(3)}`, 'aria-pressed': String(key.icon === id),
      onclick: () => edit({icon: id}, 'New icon.')}, icon(id)))),
    make('div', {class: 'row', style: 'margin-top:12px'}, button('Back', draw)));
}
function showFull(key) {
  card(make('h2', {text: Model.firstEmpty(config, page) ? 'It needs two places side by side' : 'This page is full'}), make('p', {text: `Where should ${nameOf(key)} go?`}),
    make('div', {class: 'row'}, button('On a new page', () => { addPage(); give(key); }, 'go main'),
      button('Replace a key', () => { waiting = null; draw(); say('Click the key to replace, then Change.'); }), button('Cancel', draw)));
}

/* When Tessera does not recognise something, there is always another way. */
function showUnknown() {
  card(make('h2', {text: 'Tessera can’t see a button there'}),
    make('p', {text: 'Some programs hide their buttons. You can still make a key for it:'}),
    make('div', {class: 'row'}, button('Use its keyboard shortcut', showShortcut, 'go main'), button('Open a program', () => { $('#line').focus(); say('Write the program’s name.'); }),
      button('Choose a file', chooseFile), button('Look again', rescan)));
}
function showShortcut() {
  let keys = null;
  const box = make('button', {class: 'press', text: 'Press the keys now', onkeydown: event => {
    if (event.key === 'Tab' || event.key === 'Escape') return;
    event.preventDefault(); event.stopPropagation();
    keys = Words.shortcut(event) || keys;
    if (keys) { box.textContent = keys.split('+').map(part => part[0].toUpperCase() + part.slice(1)).join(' + '); add.disabled = false; }
  }});
  const name = make('input', {class: 'field', placeholder: 'What does it do? For example: Mute Zoom', 'aria-label': 'Name for the shortcut', maxlength: 24});
  const add = button('Make it a key', () => give({label: name.value.trim() || box.textContent, icon: 'lc:e284' in icons ? 'lc:e284' : 'lc:e11d', color: '#FFB74D', actions: [{type: 'hotkey', keys}]}), 'go main');
  add.disabled = true;
  card(make('h2', {text: 'Use a keyboard shortcut'}), make('p', {text: 'Press the shortcut you normally use in that program.'}), box, name,
    make('div', {class: 'row'}, add, button('Cancel', () => { waiting = null; draw(); })));
  box.focus();
}
async function chooseFile() {
  try { const key = await Backend.pickFile(); if (key) give(key); }
  catch (error) { say(error.message); }
}

/* ---------- the desktop ---------- */
function drawThings() {
  $('#things').replaceChildren(...things.map(thing => {
    const {x, y, w, h} = thing.rect, used = Model.find(config, thing.key);
    const node = make('button', {class: `thing${used ? ' on-panel' : ''}${x < .06 ? ' near-left' : x + w > .94 ? ' near-right' : ''}`, 'data-thing': thing.id,
      'aria-label': `${thing.name}${used ? ', on your panel' : ''}`,
      style: `left:${x * 100}%;top:${y * 100}%;width:max(20px,${w * 100}%);height:max(18px,${h * 100}%)`, onclick: () => give(thing.key)});
    const look = make('span', {class: 'look'});
    node.append(look);
    Backend.picture(thing, look);
    const tip = () => showTip(node, `${thing.name}${used ? ' (on your panel)' : ''}`);
    node.addEventListener('pointerenter', tip); node.addEventListener('focus', tip);
    node.addEventListener('pointerleave', hideTip); node.addEventListener('blur', hideTip);
    return node;
  }));
}
function showTip(node, text) {
  hideTip();
  const box = node.getBoundingClientRect(), tip = make('div', {id: 'tip', text});
  document.body.append(tip);
  const half = tip.offsetWidth / 2 + 6;
  tip.style.left = `${Math.max(half, Math.min(innerWidth - half, box.left + box.width / 2))}px`;
  tip.style.top = `${box.top > 60 ? box.top - 10 : box.bottom + 44}px`;
}
const hideTip = () => $('#tip')?.remove();
async function rescan() {
  say('Looking again…');
  try { things = await Backend.rescan($('#picture')); draw(); say(`${things.length} things found.`); }
  catch (error) { say(error.message); }
}

/* ---------- the writing line ---------- */
function readLine() {
  const text = $('#line').value.trim();
  answers = text ? Words.read(text, {config, page, programs, things}) : [];
  answer = 0;
  drawAnswers();
}
function browse() {  // nothing written yet: show what there is
  if ($('#line').value.trim()) return;
  answers = Words.catalogue().map(({group, key}) => ({group, title: nameOf(key), detail: '', do: {kind: 'add', key}}));
  answer = -1;
  drawAnswers();
}
function drawAnswers() {
  let group;
  const rows = answers.flatMap((item, index) => {
    const row = make('button', {type: 'button', role: 'option', id: `answer${index}`, tabindex: -1, 'aria-selected': String(index === answer), onclick: () => act(item)},
      make('span', {text: item.title}), item.detail && make('small', {text: item.detail}));
    const title = item.group && item.group !== group && make('h3', {text: item.group});
    group = item.group;
    return title ? [title, row] : [row];
  });
  $('#answers').replaceChildren(...rows);
  $('#answers').hidden = !rows.length;
  $('#line').setAttribute('aria-expanded', String(!!rows.length));
  $('#line').setAttribute('aria-activedescendant', answer >= 0 ? `answer${answer}` : '');
  $(`#answer${answer}`)?.scrollIntoView({block: 'nearest'});
}
function closeAnswers() { answers = []; drawAnswers(); }
async function act({do: what}) {
  $('#line').value = '';
  closeAnswers();
  if (what.page) page = what.page;
  try {
    if (what.kind === 'add') give(what.key);
    else if (what.kind === 'program') give(await Backend.programKey(what.target));
    else if (what.kind === 'swap') moveTo(what.from, what.to);
    else if (what.kind === 'remove') takeOff(what.id);
    else if (what.kind === 'replace') { waiting = {use: 'change', id: what.id}; give(what.key); }
    else if (what.kind === 'rename') finish(what.id, Model.edit(config, page, what.id, {label: what.label}), `Renamed to ${what.label}.`);
    else if (what.kind === 'screen') change(Model.setScreen(config, what.id, what.shown), what.shown ? 'That screen is on your panel.' : 'That screen is hidden.');
    else if (what.kind === 'shortcut') showShortcut();
    else if (what.kind === 'file') chooseFile();
  } catch (error) { say(error.message); }
}
$('#line').addEventListener('input', () => $('#line').value.trim() ? readLine() : browse());
$('#line').addEventListener('focus', browse);
$('#line').addEventListener('click', browse);
$('#line').addEventListener('blur', () => setTimeout(() => { if (document.activeElement !== $('#line')) closeAnswers(); }, 150));
$('#line').addEventListener('keydown', event => {
  if (event.key === 'ArrowDown' || event.key === 'ArrowUp') {
    event.preventDefault();
    if (!answers.length) return browse();
    answer = (answer + (event.key === 'ArrowDown' ? 1 : -1) + answers.length) % answers.length;
    drawAnswers();
  } else if (event.key === 'Enter' && answers[Math.max(answer, 0)]) act(answers[Math.max(answer, 0)]);
  else if (event.key === 'Escape') { event.stopPropagation(); $('#line').value = ''; closeAnswers(); $('#line').blur(); }
});
$('#answers').addEventListener('pointerdown', event => event.preventDefault());  // keep the line focused

/* ---------- dragging still works, for those who like it ---------- */
let drag = null, dragged = false;
document.addEventListener('pointerdown', event => {
  dragged = false;
  const node = event.target.closest?.('.thing,.key:not(.empty)');
  if (node && event.button === 0) drag = {node, x: event.clientX, y: event.clientY, ghost: null};
});
document.addEventListener('pointermove', event => {
  if (!drag) return;
  if (!drag.ghost) {
    if (Math.hypot(event.clientX - drag.x, event.clientY - drag.y) < 6) return;
    const from = Number(drag.node.dataset.key), key = from ? keyAt(from).key : things.find(item => item.id === drag.node.dataset.thing).key;
    Object.assign(drag, {from, key, ghost: make('div', {id: 'ghost', class: 'key', style: `--c:${key.color}`}, icon(key.icon), make('span', {text: key.label}))});
    document.body.append(drag.ghost);
    hideTip();
  }
  drag.ghost.style.left = `${event.clientX}px`;
  drag.ghost.style.top = `${event.clientY}px`;
  const over = document.elementFromPoint(event.clientX, event.clientY)?.closest('.key');
  document.querySelectorAll('.key.over').forEach(node => node.classList.remove('over'));
  over?.classList.add('over');
});
function drop(event) {
  if (!drag) return;
  const {ghost, from, key} = drag, to = Number(document.elementFromPoint(event.clientX, event.clientY)?.closest('.key')?.dataset.key);
  drag = null;
  if (!ghost) return;
  ghost.remove();
  dragged = true;
  if (!to || event.type === 'pointercancel') return draw();
  if (from) return moveTo(from, to);
  waiting = {use: keyAt(to) ? 'change' : 'place', id: to};
  give(key);
}
document.addEventListener('pointerup', drop);
document.addEventListener('pointercancel', drop);
document.addEventListener('click', event => { if (dragged) { dragged = false; event.stopPropagation(); event.preventDefault(); } }, true);

/* ---------- keyboard ---------- */
function moveFocus(direction) {  // to the nearest neighbour in that direction, on the desktop or on the panel
  const here = document.activeElement.closest('.thing,.key,#screens button');
  if (!here) return false;
  const a = here.getBoundingClientRect(), sideways = direction === 'ArrowLeft' || direction === 'ArrowRight', sign = /Right|Down/.test(direction) ? 1 : -1;
  let best = null, score = Infinity;
  for (const node of here.parentElement.id === 'things' ? $('#things').children : document.querySelectorAll('#screens button,#keys .key')) {
    const b = node.getBoundingClientRect(), dx = b.left + b.width / 2 - a.left - a.width / 2, dy = b.top + b.height / 2 - a.top - a.height / 2;
    const ahead = (sideways ? dx : dy) * sign, aside = Math.abs(sideways ? dy : dx);
    if (node !== here && ahead > 4 && ahead + aside * 2.5 < score) { best = node; score = ahead + aside * 2.5; }
  }
  best?.focus();
  return true;
}
document.addEventListener('keydown', event => {
  const typing = event.target.matches('input'), key = Number(event.target.dataset?.key), spot = key && keyAt(key);
  if (event.ctrlKey && !typing && /^[zy]$/i.test(event.key)) { event.preventDefault(); return event.key.toLowerCase() === 'z' && !event.shiftKey ? undo() : redo(); }
  if (typing || event.ctrlKey || event.altKey || event.metaKey) return;
  if (event.key.startsWith('Arrow') && moveFocus(event.key)) return event.preventDefault();
  if (event.key === 'Escape') { if (waiting || selected) { waiting = selected = null; draw(); } return; }
  if (event.key === 'Delete' && spot) return takeOff(spot.id);
  if (/^[\p{L}\p{N}]$/u.test(event.key)) $('#line').focus();  // just start typing: the letter lands in the writing line
});

/* ---------- connection and start ---------- */
const LINKS = {wifi: 'Connected by Wi-Fi', usb: 'Connected by USB', off: 'Panel not connected'};
function drawLink() {
  $('#link').replaceChildren(make('i'), LINKS[link]);
  $('#link').className = link === 'off' ? 'off' : '';
}
function showLink() {
  const demo = Backend.demoLink && make('div', {class: 'row'}, ...Object.entries({wifi: 'Wi-Fi', usb: 'USB', off: 'Not connected'}).map(([id, name]) =>
    button(`Pretend: ${name}`, () => { Backend.demoLink(id); link = id; draw(); showLink(); })));
  card(make('h2', {text: LINKS[link]}),
    make('p', {text: link === 'off' ? 'Carry on: your changes are kept and sent when the panel is back. Check that it has power, or plug in its USB cable.' : 'Your changes reach the panel straight away.'}),
    demo, make('div', {class: 'row'}, Backend.openEditor && button('Open the full editor', () => Backend.openEditor()), button('Back', draw)));
}
function draw() {
  document.body.classList.toggle('choosing', waiting?.use === 'move');
  $('#ask').textContent = heading();
  $('#undo').disabled = !done.length;
  $('#redo').disabled = !undone.length;
  drawLink(); drawKeys(); drawScreens(); drawPages(); drawThings(); drawCard();
}
$('#undo').onclick = undo;
$('#redo').onclick = redo;
$('#done').onclick = async () => { await saving; Backend.close(); };
$('#link').onclick = showLink;
$('#spot').onclick = showUnknown;

async function start() {
  ({config, revision, programs, icons, link} = await Backend.load());
  page = Model.pages(config)[0];
  things = await Backend.mountDesktop($('#picture'));
  problems = await Backend.problems(config);
  draw();
  setInterval(async () => { const now = await Backend.status().catch(() => link); if (now !== link) { link = now; drawLink(); } }, 3000);
}
start().catch(error => { $('#ask').textContent = `Tessera could not open: ${error.message}`; });
})();
