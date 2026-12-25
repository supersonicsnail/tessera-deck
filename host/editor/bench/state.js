/* What is on the bench: the configuration, and the same page as tiles. Also saving, undo and sound. */
/* The workbench: a tray of parts, the panel, and a mat for turning a key over. One click on a part makes it a key.
   GrabModel changes the configuration, GrabWords understands the writing line, GrabBackend talks to the PC, gl.js draws. */
// ---- where things are ----
const TW = 88,
  TH = 98,
  TZ = 30,
  PX = 172,
  PY = 94,
  PW = 840,
  PH = 514,
  GX = 322,
  GY = 136,
  CW = 97,
  CH = 112,
  FLOOR = 5;
const slotXY = (i) => [GX + CW * ((i % 7) + 0.5), GY + CH * (Math.floor(i / 7) + 0.5)];
const SX = 246,
  SY = 136,
  SHh = 64,
  screenY = (i) => SY + SHh * (i + 0.5);
const MATR = [1030, 94, 318, 342],
  MATC = [1189, 284],
  STACK = [1450, 532];
const TR = [12, 619, 1342, 143],
  TI = [20, 626];
const CELLS = {},
  GROUPS = [];
/* Lays the parts out in the tray, once it is known which programs this PC has. */
function fillTray(ids) {
  let x = TI[0];
  for (const [k, cols] of TRAY) {
    GROUPS.push({ k, x, w: cols * 75, ids: ids[k] });
    ids[k].forEach((id, i) => {
      CELLS[id] = [x + 75 * ((i % cols) + 0.5), TI[1] + 34 + Math.floor(i / cols) * 54];
    });
    x += cols * 75 + 10;
  }
}
const AER = [262, 87],
  USBX = 905,
  KNOB = [46, 44],
  SND = [122, 44];
const calm = matchMedia('(prefers-reduced-motion: reduce)');
// ---- the state that gets saved, sent and undone ----
/* `config` is the truth. `st` is the same page as tiles: which tile is in which place, and which act is on each tile.
   A key two places wide has its tile in both. */
let config,
  revision,
  page,
  programs = [],
  icons = {},
  saving = Promise.resolve();
let nextId = 1;
const st = { slots: Array(28).fill(0), acts: {}, shown: {} },
  past = [],
  next = [];
let want = null; // what the next part is for: {use:'place'|'step'|'hold',slot}
let link = 'off',
  messageTimer = 0;
const plain = (key) => {
  const { id, ...rest } = key;
  return rest;
};
function actOf(key) {
  const own = plain(key),
    id = 'k' + JSON.stringify(own);
  ACT[id] ??= {
    id,
    kind: kindOf(own),
    name: own.label || 'No name',
    desc: GrabModel.describe(own),
    icon: linesOf(icons[own.icon] || icons['lc:e11d']),
    key: own,
    span: own.span || 1,
  };
  return id;
}
/* Matches the tiles on the bench to the keys on the page, so a key that moved travels there and a changed one turns over. */
function lay() {
  const places = GrabModel.at(config, page),
    old = { ...st.acts },
    slots = st.slots,
    free = new Set(Object.keys(old).map(Number));
  st.slots = Array(28).fill(0);
  st.acts = {};
  const todo = [];
  const take = (id, act, i) => {
    free.delete(id);
    st.acts[id] = act;
    for (let n = 0; n < ACT[act].span; n++) st.slots[i + n] = id;
  };
  places.forEach((p, i) => {
    if (!p || p.covered) return;
    const act = actOf(p.key);
    if (slots[i] && free.has(slots[i]) && old[slots[i]] === act) take(slots[i], act, i);
    else todo.push([i, act]);
  });
  const rest = todo.filter(([i, act]) => {
    const id = [...free].find((f) => old[f] === act);
    if (id) take(id, act, i);
    return !id;
  });
  rest.forEach(([i, act]) => take(free.has(slots[i]) ? slots[i] : nextId++, act, i));
  for (const id in st.acts) {
    const t = tiles[id] || mk(+id);
    if (t.part !== st.acts[id]) {
      t.part = st.acts[id];
      if (onMat != id && t.act !== t.part && !t.wait) t.turn++;
    }
  }
  if (onMat && !st.acts[onMat]) onMat = 0;
  for (const s of GrabModel.screens(config)) st.shown[s.id] = s.shown;
}
const signText = () => (link === 'usb' ? 'Connected by USB' : link === 'wifi' ? 'Connected by Wi-Fi' : 'Not connected. Changes are kept');
/* The message lies just above the tray, where people are looking. A problem stays until it is clicked away. */
function setMessage(text, problem) {
  const box = document.getElementById('message');
  box.textContent = text;
  box.hidden = !text;
  box.classList.toggle('problem', !!problem);
  clearTimeout(messageTimer);
  if (!problem) messageTimer = setTimeout(() => (box.hidden = true), 4500);
}
function show() {
  lay();
  paper();
  sync();
  wake();
}
function commit(changed, note) {
  past.push({ config, page });
  next.length = 0;
  config = changed;
  say(note);
  save();
}
function save() {
  show();
  const mine = config;
  saving = saving
    .then(async () => {
      revision = (await GrabBackend.save(mine, revision)).revision;
    })
    .catch((e) => say('Not saved: ' + e.message, true));
}
function step(d) {
  if (held) cancel();
  const from = d < 0 ? past : next,
    to = d < 0 ? next : past,
    last = from.pop();
  if (!last) {
    knobV -= 2;
    thud(300, 0.1);
    wake();
    return;
  }
  to.push({ config, page });
  ({ config, page } = last);
  want = null;
  clearTimeout(matT);
  onMat = 0;
  flights = [];
  for (const id in tiles) tiles[id].wait = 0;
  knobT += d * 0.55;
  click(1);
  say(d < 0 ? 'Undone' : 'Done again');
  save();
}
const say = (text, problem) => {
  document.getElementById('said').textContent = text;
  setMessage(text, problem);
};
// ---- sound: small wooden knocks ----
let ac = null,
  sound = true;
function thud(f, v = 0.2, len = 0.07) {
  if (!sound) return;
  try {
    ac = ac || new AudioContext();
    const t = ac.currentTime,
      o = ac.createOscillator(),
      g = ac.createGain();
    o.type = 'triangle';
    o.frequency.setValueAtTime(f * 1.6, t);
    o.frequency.exponentialRampToValueAtTime(f * 0.7, t + len);
    g.gain.setValueAtTime(v, t);
    g.gain.exponentialRampToValueAtTime(0.0008, t + len * 1.7);
    o.connect(g).connect(ac.destination);
    o.start(t);
    o.stop(t + len * 2);
  } catch {}
}
const knock = (v) => {
    if (active) thud(210 + Math.random() * 50, Math.min(0.22, v));
  },
  click = () => active && thud(900, 0.08, 0.025);
let active = false;
