/* What can be touched, and what a click does: use a part, move a key, take it off. */
// ---- what can be touched ----
function rectOf(x, y, z, w, h) {
  const p = proj(x, y, z);
  return { x: p[0] - (w * p[2]) / 2, y: p[1] - (h * p[2]) / 2, w: w * p[2], h: h * p[2] };
}
const nm = (id) => (id && st.acts[id] ? ACT[st.acts[id]].name : 'Key');
function things() {
  const o = [];
  for (let i = 0; i < 28; i++) {
    const id = st.slots[i],
      [x, y] = slotXY(i),
      more = id ? spanOf(id) - 1 : 0;
    if (id && st.slots[i - 1] === id) continue;
    o.push({
      k: 'slot' + i,
      g: 'keys',
      slot: i,
      r: rectOf(x + (more * CW) / 2, y, id ? 35 : 8, TW + more * CW, TH),
      name: `${id ? nm(id) : 'Empty place'}, row ${(i / 7 + 1) | 0}, column ${(i % 7) + 1}${id && onMat === id ? ', turned over' : ''}`,
    });
  }
  if (onMat)
    o.push({
      k: 'mat',
      g: 'mat',
      type: 'mat',
      r: { x: MATC[0] - 98, y: MATC[1] - 108, w: 196, h: 214 },
      name: `${nm(onMat)}, turned over. Put it back`,
    });
  for (const a in CELLS) {
    const [x, y] = CELLS[a];
    o.push({ k: 'part' + a, g: 'parts', part: a, r: rectOf(x, y + 8, 8, 71, 54), name: `${ACT[a].name} part. ${ACT[a].desc}` });
  }
  SCREENS.forEach((s, i) =>
    o.push({
      k: 'scr' + s.id,
      g: 'screens',
      screen: s.id,
      r: rectOf(st.shown[s.id] ? SX : 88, screenY(i), 30, 124, 56),
      name: s.name + ' screen, ' + (s.id === 'keys' ? 'always shown' : st.shown[s.id] ? 'shown' : 'hidden'),
    }),
  );
  o.push({
    k: 'aerial',
    g: 'link',
    type: 'aerial',
    r: link !== 'usb' ? { x: 250, y: -2, w: 66, h: 92 } : { x: 248, y: 64, w: 112, h: 26 },
    name: 'Wi-Fi aerial',
  });
  o.push({
    k: 'plug',
    g: 'link',
    type: 'plug',
    r: link === 'usb' ? rectOf(USBX, 72, 20, 40, 48) : rectOf(USBX + 43, 51, 20, 46, 54),
    name: 'USB cable, ' + (link === 'usb' ? 'plugged in' : 'unplugged'),
  });
  o.push({ k: 'undo', g: 'tools', type: 'undo', r: rectOf(KNOB[0], KNOB[1], 20, 50, 50), name: 'Undo' });
  o.push({ k: 'sound', g: 'tools', type: 'sound', r: rectOf(SND[0], SND[1], 12, 56, 34), name: 'Sounds, ' + (sound ? 'on' : 'off') });
  return o;
}
const hit = (x, y) => {
  const a = things();
  for (let i = a.length; i--;) {
    const r = a[i].r;
    if (x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h + 6) return a[i];
  }
  return null;
};
const slotAt = (x, y) => {
  for (let i = 0; i < 28; i++) {
    const [a, b] = slotXY(i),
      p = proj(a, b, 20);
    if (Math.abs(x - p[0]) < CW / 2 + 2 && Math.abs(y - p[1]) < CH / 2 + 2) return i;
  }
  return -1;
};
const inMat = (x, y) => x > MATR[0] && x < MATR[0] + MATR[2] && y > MATR[1] - 20 && y < MATR[1] + MATR[3];
// ---- the jobs ----
function toMat(id) {
  clearTimeout(matT);
  if (onMat && onMat !== id) putBack();
  want = null;
  onMat = id;
  click();
  paper();
  sync();
  wake();
}
function putBack() {
  clearTimeout(matT);
  const t = tiles[onMat];
  if (t) t.wait = 0;
  onMat = 0;
  want = null;
  click();
  paper();
  sync();
  wake();
}
const placeOf = (id) => st.slots.indexOf(id) + 1; // GrabModel counts places from 1
const attempt = async (job) => {
  try {
    await job();
  } catch (e) {
    show();
    say(e.message, true);
  }
};
/* Every way of choosing something ends here: a tray part, the writing line, a file, a shortcut. */
function use(key, slot = null, from = null, partId = null) {
  const at = want;
  want = null;
  if (at && slot == null && at.use !== 'place') {
    const id = st.slots[at.slot],
      old = ACT[st.acts[id]].key;
    const hold = at.use === 'hold';
    return commit(
      GrabModel.edit(
        config,
        page,
        at.slot + 1,
        hold ? { hold_actions: key.actions } : { actions: [...(old.actions || []), ...(key.actions || [])] },
      ),
      (hold ? 'When held: ' : 'Then: ') + GrabModel.describe(key),
    );
  }
  if (slot == null && at) slot = at.slot;
  if (slot == null && onMat) slot = placeOf(onMat) - 1;
  if (slot == null) {
    const there = GrabModel.find(config, key);
    if (there) {
      page = there.page;
      show();
      const id = st.slots[there.id - 1];
      tiles[id].nudge = 1.1;
      return say(`${key.label} is already on your panel`);
    }
    slot = roomFor(key);
    if (slot < 0) {
      const added = GrabModel.addPage(config);
      past.push({ config, page });
      config = added.config;
      page = added.page;
      const kept = past.pop();
      commitOn(kept, GrabModel.put(config, page, 1, key), `That page was full. ${key.label} is on a new page`);
      return;
    }
  }
  const old = st.slots[slot],
    was = old && nm(old),
    changed = GrabModel.put(config, page, slot + 1, key),
    src = from || (partId && [...CELLS[partId], 14]);
  const look = partId || actOf(key);
  if (old && src) tiles[old].wait = 1;
  commit(changed, old ? `${was} is now ${key.label}` : `${key.label} is on your panel`);
  const t = tiles[st.slots[slot]];
  const land = () => {
    t.wait = 0;
    if (onMat !== t.id && t.act !== t.part) t.turn++;
    t.vz += 240;
    thud(520, 0.16, 0.04);
    wake();
  };
  if (!old && src) {
    t.x = src[0];
    t.y = src[1];
    t.z = src[2] + 60;
    t.act = t.part;
  } else if (src) {
    fly(look, src, () => (onMat === t.id ? matSocket(t) : [t.x, t.y, t.z + 20]), land, 1.1, onMat === t.id ? 2 : 1);
    if (onMat === t.id) matT = setTimeout(() => onMat === t.id && !want && putBack(), calm.matches ? 500 : 1100);
  }
  wake();
}
function commitOn(before, changed, note) {
  commit(changed, note);
  past[past.length - 1] = before;
}
/* The first empty place where it fits; a clock or a timer is two places wide. -1 when the page is full. */
function roomFor(key) {
  const w = key.span || 1;
  for (let i = 0; i < 28; i++) if ((i % 7) + w <= 7 && !st.slots[i] && (w < 2 || !st.slots[i + 1])) return i;
  return w > 1 && key.actions?.length ? st.slots.indexOf(0) : -1;
}
const keyFor = async (a) => ACT[a].key || (ACT[a].key = await GrabBackend.programKey(ACT[a].program));
const usePart = (a, slot, from) => attempt(async () => use(await keyFor(a), slot, from, a));
function moveTo(id, slot) {
  const from = placeOf(id) - 1,
    other = st.slots[slot];
  if (from === slot || other === id) return wake();
  attempt(() => {
    const changed = GrabModel.move(config, page, from + 1, slot + 1);
    commit(changed, other ? `${nm(id)} and ${nm(other)} swapped places` : `${nm(id)} moved`);
    tiles[id].low = 1;
  });
}
function takeOff(id) {
  const name = nm(id);
  if (onMat === id) onMat = 0;
  want = null;
  commit(GrabModel.remove(config, page, placeOf(id)), `${name} is off your panel. Undo brings it back`);
}
function flip(id) {
  const s = SCREENS.find((z) => z.id === id),
    c = carts.find((z) => z.id === id);
  if (id === 'keys') {
    c.no = 0.45;
    thud(240, 0.12);
    say('Keys always stays');
    wake();
    return;
  }
  commit(GrabModel.setScreen(config, id, !st.shown[id]), `${s.name} is ${st.shown[id] ? 'hidden' : 'on your panel'}`);
  click();
}
const aboutLink = () => say(link === 'usb' ? 'Pull the cable out and it uses Wi-Fi' : 'Plug the cable in and it uses USB');
function act(t) {
  // a click, or Enter
  if (t.slot != null) {
    const id = st.slots[t.slot];
    if (id) {
      if (onMat === id) putBack();
      else toMat(id);
    } else {
      if (onMat) putBack();
      want = want?.slot === t.slot ? null : { use: 'place', slot: t.slot };
      click();
      paper();
      sync();
      wake();
    }
    if (kb && (onMat || want)) focusOn('part' + GROUPS[0].ids[0]);
    return;
  }
  if (t.type === 'mat') {
    const id = onMat;
    putBack();
    if (kb) homeFocus(id);
    return;
  }
  if (t.part) {
    const id = onMat;
    usePart(t.part);
    if (kb && id) homeFocus(id);
    return;
  }
  if (t.screen) return flip(t.screen);
  if (t.type === 'aerial' || t.type === 'plug') return aboutLink();
  if (t.type === 'undo') return step(-1);
  if (t.type === 'sound') {
    sound = !sound;
    click();
    sync();
    wake();
  }
}
const homeFocus = (id) => {
  const i = st.slots.indexOf(id);
  focusOn('slot' + Math.max(0, i));
};
