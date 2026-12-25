/* The paper on the bench: finding, naming, pages, choosing a file or a shortcut. */
// ---- the paper on the bench: finding, naming, pages ----
const $ = (q) => document.querySelector(q),
  line = $('#line'),
  list = $('#answers');
let answers = [],
  chosen = 0;
function make(tag, props = {}, ...kids) {
  const e = Object.assign(document.createElement(tag), props);
  e.append(...kids.filter(Boolean));
  return e;
}
const press = (text, onclick) => make('button', { type: 'button', textContent: text, onclick });
const chooseFile = () =>
  attempt(async () => {
    const key = await GrabBackend.pickFile();
    if (key) use(key);
  });
function paper() {
  const all = GrabModel.pages(config);
  $('#pages').replaceChildren(
    ...all.map((name, i) => {
      const b = press(`Page ${i + 1}`, () => {
        page = name;
        onMat = 0;
        want = null;
        show();
      });
      if (name === page) b.setAttribute('aria-current', 'page');
      return b;
    }),
    press('Add a page', () => {
      const added = GrabModel.addPage(config),
        before = { config, page };
      page = added.page;
      onMat = 0;
      want = null;
      commitOn(before, added.config, 'New page. The bottom row stays on every page');
    }),
  );
  const key = onMat && ACT[st.acts[onMat]]?.key;
  $('#more').hidden = !!key;
  $('#tools').hidden = !key;
  $('#more').replaceChildren(press('Choose a program or file', chooseFile), press('Use a shortcut', shortcut));
  if (key) $('#tools').replaceChildren(...keyTools(key, placeOf(onMat)));
}
function keyTools(key, id) {
  const edit = (changes, note) => commit(GrabModel.edit(config, page, id, changes), note),
    steps = key.actions || [];
  const name = make('input', {
    className: 'name',
    value: key.label || '',
    maxLength: 24,
    ariaLabel: 'Name of this key',
    onkeydown: (e) => e.key === 'Enter' && name.blur(),
    onchange: () => name.value.trim() && edit({ label: name.value.trim() }, 'Renamed'),
  });
  const ask = (use) => {
    want = { use, slot: id - 1 };
    paper();
    wake();
  };
  if (want)
    return [
      make('p', { textContent: want.use === 'hold' ? `What should holding ${key.label} do?` : `What should ${key.label} do next?` }),
      make('p', { textContent: 'Click a part in the tray, or find it at the top.' }),
      press('Cancel', () => {
        want = null;
        paper();
        wake();
      }),
      press('Choose a program or file', chooseFile),
    ];
  return [
    name,
    press('Try it', () => attempt(async () => say((await GrabBackend.run(key)).message))),
    press('Take off', () => takeOff(onMat)),
    steps.length > 1 ? press('Remove last step', () => edit({ actions: steps.slice(0, -1) }, 'Step removed')) : null,
    press('Also do…', () => ask('step')),
    key.hold_actions?.length
      ? press('Stop hold', () => edit({ hold_actions: undefined }, 'Holding it does nothing extra now'))
      : press('When held…', () => ask('hold')),
    key.hold_actions?.length ? make('p', { textContent: 'When held: ' + GrabModel.describe({ actions: key.hold_actions }) }) : null,
  ].filter(Boolean);
}
/* Listens for one key combination, which then becomes a key like any other part. */
function shortcut() {
  const box = press('Press the keys now', () => {}),
    stop = press('Cancel', () => paper());
  $('#more').hidden = false;
  $('#tools').hidden = true;
  $('#more').replaceChildren(box, stop);
  box.focus();
  box.onkeydown = (e) => {
    if (e.key === 'Escape') return paper();
    const keys = GrabWords.shortcut(e);
    if (e.key === 'Tab' && !e.ctrlKey && !e.altKey) return;
    e.preventDefault();
    e.stopPropagation();
    if (!keys) return;
    const key = GrabWords.read(typeof keys === 'string' ? keys : keys.keys)[0].do.key;
    if (key) attempt(() => use(key));
  };
}
const context = () => ({ config, page, programs, things: [] });
/* While a key waits for its next step or its hold action, adding means giving it that. */
const titleOf = (a) =>
  want && want.use !== 'place' && /^(add|program)$/.test(a.do.kind)
    ? a.title.replace(/^Add/, want.use === 'hold' ? 'When held:' : 'Then:')
    : a.title;
function drawAnswers() {
  list.hidden = !answers.length;
  line.setAttribute('aria-expanded', !list.hidden);
  list.replaceChildren(
    ...answers.map((a, i) => {
      const b = press(titleOf(a), () => choose(a));
      b.setAttribute('role', 'option');
      b.setAttribute('aria-selected', i === chosen);
      b.onpointerdown = (e) => e.preventDefault();
      if (a.detail) b.append(make('small', { textContent: a.detail }));
      return b;
    }),
  );
}
function closeLine() {
  answers = [];
  line.value = '';
  drawAnswers();
}
line.oninput = () => {
  answers = line.value.trim() ? GrabWords.read(line.value, context()) : [];
  chosen = 0;
  drawAnswers();
};
line.onblur = () => setTimeout(() => document.activeElement !== line && closeLine(), 150);
line.onkeydown = (e) => {
  const d = { ArrowDown: 1, ArrowUp: -1 }[e.key];
  if (d && answers.length) {
    e.preventDefault();
    chosen = (chosen + d + answers.length) % answers.length;
    drawAnswers();
  } else if (e.key === 'Enter' && answers[chosen]) choose(answers[chosen]);
  else if (e.key === 'Escape') {
    closeLine();
    line.blur();
  }
};
function choose({ do: job }) {
  closeLine();
  line.blur();
  attempt(async () => {
    if (job.page && job.page !== page) {
      page = job.page;
      lay();
    }
    if (job.kind === 'add') use(job.key);
    else if (job.kind === 'program') use(await GrabBackend.programKey(job.target));
    else if (job.kind === 'replace') use(job.key, job.id - 1);
    else if (job.kind === 'file') await chooseFile();
    else if (job.kind === 'shortcut') shortcut();
    else if (job.kind === 'remove') takeOff(st.slots[job.id - 1]);
    else if (job.kind === 'rename') commit(GrabModel.edit(config, page, job.id, { label: job.label }), 'Renamed');
    else if (job.kind === 'move' || job.kind === 'swap') moveTo(st.slots[(job.from ?? job.id) - 1], job.to - 1);
    else if (job.kind === 'screen') commit(GrabModel.setScreen(config, job.id, job.shown), job.shown ? 'Shown' : 'Hidden');
    else say('That can only be done in the full editor');
  });
}
