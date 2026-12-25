/* Carrying things, the mouse, and the keyboard with its tweezers. */
// ---- carrying ----
let ptr = { x: 0, y: 0 };
function grab(h, t) {
  held = { x: ptr.x, y: ptr.y, ...h, back: t && t.k };
  document.body.classList.toggle('carry', kb);
  if (kb) {
    held.keys = 1;
    let i = t && t.slot != null ? t.slot : st.slots.indexOf(0);
    if (held.kind === 'part') i = 9;
    if (i < 0) i = 0;
    aim(i);
  }
  click();
  sync();
  wake();
}
function aim(i) {
  held.slot = i;
  const [x, y] = slotXY(i),
    p = proj(x, y, 60);
  held.x = p[0] + (held.kind === 'part' ? 10 : 6);
  held.y = p[1] - (held.kind === 'part' ? 0 : 16);
  held.target = { slot: i };
  focusOn('slot' + i);
}
function cancel() {
  const h = held;
  held = null;
  if (!h) return;
  if (h.kind === 'part') fly(h.a, [...unproj(h.x, h.y, 185), 185], [...CELLS[h.a], 11], null, 1.25, 0.94);
  sync();
  wake();
  if (kb && h.back) focusOn(h.back);
}
function retarget() {
  if (!held || !['tile', 'part'].includes(held.kind)) return;
  const i = slotAt(held.x, held.y);
  held.target = i >= 0 ? { slot: i } : inMat(held.x, held.y) ? { mat: 1 } : null;
}
function release(vx = 0, vy = 0) {
  const h = held;
  if (!h) return;
  let x = h.x + Math.max(-160, Math.min(160, vx * 0.11)),
    y = h.y + Math.max(-160, Math.min(160, vy * 0.11));
  if (h.keys || Math.hypot(vx, vy) < 350) {
    x = h.x;
    y = h.y;
  }
  const i = h.keys ? h.slot : slotAt(x, y);
  held = null;
  if (h.kind === 'part') {
    const from = [...unproj(h.x, h.y, 185), 185];
    if (i >= 0) usePart(h.a, i, from);
    else if (onMat && inMat(x, y)) usePart(h.a, null, from);
    else fly(h.a, from, [...CELLS[h.a], 11], null, 1.25, 0.94);
  } else if (h.kind === 'tile') {
    tiles[h.id].fast = 1;
    if (i >= 0) moveTo(h.id, i);
    else if (inMat(x, y)) toMat(h.id);
    else if (y > PY + PH - 4 || x < PX || x > PX + PW || y < PY - 20) takeOff(h.id);
  } else if (h.kind === 'cart') {
    const out = h.sx + (h.x - h.x0) < (SX + 88) / 2;
    if (h.id === 'keys' || out === st.shown[h.id]) flip(h.id);
  }
  sync();
  wake();
  if (h.keys) focusOn('slot' + h.slot);
}
// ---- mouse and touch ----
let down = null,
  vel = [0, 0],
  lastMove = 0;
const at_ = (e) => {
  ptr = { x: (e.clientX - OX) / S, y: (e.clientY - OY) / S };
  return ptr;
};
cv.addEventListener('pointerdown', (e) => {
  if (e.button) return;
  active = true;
  leaveKeys();
  at_(e);
  if (held && held.stick) {
    held.x = ptr.x;
    held.y = ptr.y;
    release();
    down = null;
    cursor();
    return;
  }
  const t = hit(ptr.x, ptr.y);
  down = { t, x: ptr.x, y: ptr.y };
  if (!t && (onMat || want) && !inMat(ptr.x, ptr.y)) putBack();
  cv.setPointerCapture(e.pointerId);
});
cv.addEventListener('pointermove', (e) => {
  const o = ptr,
    now = performance.now();
  at_(e);
  const dt = Math.max(1, now - lastMove);
  lastMove = now;
  if (Math.abs(e.movementX) + Math.abs(e.movementY) > 0 || down) leaveKeys();
  vel = [vel[0] * 0.6 + ((ptr.x - o.x) / dt) * 400, vel[1] * 0.6 + ((ptr.y - o.y) / dt) * 400];
  if (down && down.t && !held && Math.hypot(ptr.x - down.x, ptr.y - down.y) > 5) {
    const t = down.t;
    down.moved = 1;
    if ((t.slot != null && st.slots[t.slot]) || t.type === 'mat') {
      const id = t.type === 'mat' ? onMat : st.slots[t.slot];
      if (onMat === id) {
        clearTimeout(matT);
        tiles[id].wait = 0;
        onMat = 0;
        paper();
      }
      grab({ kind: 'tile', id });
    } else if (t.part) grab({ kind: 'part', a: t.part });
    else if (t.screen) grab({ kind: 'cart', id: t.screen, sx: carts.find((c) => c.id === t.screen).x, x0: down.x });
  }
  if (held) {
    held.x = ptr.x;
    held.y = ptr.y;
    if (held.kind === 'aerial') held.a = Math.max(-1.35, Math.min(0, Math.atan2(ptr.y - AER[1] + 12, ptr.x - AER[0])));
    retarget();
    wake();
  } else {
    const h = hit(ptr.x, ptr.y);
    if ((h && h.k) !== (hover && hover.k)) {
      hover = h;
      wake();
    }
  }
  cursor();
});
const up = () => {
  if (!down) return;
  const d = down;
  down = null;
  if (held && !held.stick) release(...(performance.now() - lastMove < 60 ? vel : [0, 0]));
  else if (d.t && !d.moved) act(d.t);
  hover = hit(ptr.x, ptr.y);
  cursor();
};
cv.addEventListener('pointerup', up);
cv.addEventListener('pointercancel', () => {
  down = null;
  cancel();
});
cv.addEventListener('pointerleave', () => {
  if (!down) {
    hover = null;
    wake();
  }
});
const cursor = () =>
  (cv.style.cursor = held
    ? 'grabbing'
    : hover
      ? (hover.slot != null && st.slots[hover.slot]) || hover.part || hover.screen
        ? 'grab'
        : 'pointer'
      : 'default');
// ---- keyboard: tweezers go from object to object ----
let kb = false,
  focusRect = null,
  focusKey = null;
const hands = document.getElementById('hands'),
  tag = document.getElementById('tag'),
  btn = {},
  grp = {};
const lastIn = {};
function leaveKeys() {
  if (!kb) return;
  if (held && held.keys) cancel();
  kb = false;
  document.body.classList.remove('kb');
  document.activeElement.blur?.();
  wake();
}
const GN = { keys: 'Keys on the panel', mat: 'Key turned over', parts: 'Parts', screens: 'Screens', link: 'Connection', tools: 'Tools' };
for (const g in GN) {
  const d = (grp[g] = document.createElement('div'));
  d.setAttribute('role', 'group');
  d.setAttribute('aria-label', GN[g]);
  hands.append(d);
}
function sync() {
  document.body.classList.toggle('carry', !!(held && held.keys));
  const a = things(),
    seen = {};
  for (const t of a) {
    seen[t.k] = 1;
    let b = btn[t.k];
    if (!b) {
      b = btn[t.k] = document.createElement('button');
      b.type = 'button';
      b.dataset.k = t.k;
      b.addEventListener('click', () => {
        active = true;
        if (held) release();
        else act(b.t);
      });
      b.addEventListener('focus', () => {
        focusKey = t.k;
        lastIn[t.g] = t.k;
        sync();
        wake();
      });
      b.addEventListener('blur', () => {
        focusKey = null;
        focusRect = null;
        wake();
      });
      grp[t.g].append(b);
    }
    b.t = t;
    if (b.textContent !== t.name) b.textContent = t.name;
    b.style.cssText = `left:${OX + t.r.x * S}px;top:${OY + t.r.y * S}px;width:${t.r.w * S}px;height:${t.r.h * S}px`;
    b.tabIndex = (lastIn[t.g] && seen !== 0 ? lastIn[t.g] === t.k : a.find((q) => q.g === t.g) === t) ? 0 : -1;
  }
  for (const k in btn)
    if (!seen[k]) {
      const t = btn[k].t,
        f = document.activeElement === btn[k];
      btn[k].remove();
      delete btn[k];
      if (lastIn[t.g] === k) delete lastIn[t.g];
      if (f && kb) setTimeout(() => document.activeElement === document.body && focusOn('slot0'));
    }
  const f = focusKey && btn[focusKey]?.t;
  focusRect = f ? (held && held.keys ? { x: held.x - 46, y: held.y - 52, w: 92, h: 104 } : f.r) : null;
  tag.className = f ? 'on' : '';
  if (f) {
    tag.replaceChildren(...hint(f).split('\u0001').map((text, i) => (i % 2 ? make('b', { textContent: text }) : text)));
    const w = tag.offsetWidth,
      h = tag.offsetHeight,
      r = f.r;
    let x = OX + (r.x + r.w / 2) * S - w / 2,
      y = OY + r.y * S - h - 14;
    if (held) y -= 34 * S;
    if (f.g === 'parts') y -= 4;
    if (y < 4) y = OY + (r.y + r.h) * S + (r.y < 20 ? 16 : 16);
    tag.style.left = Math.max(6, Math.min(innerWidth - w - 6, x)) + 'px';
    tag.style.top = y + 'px';
  }
}
/* The key names stand between two \u0001 marks and are shown in bold. Names from the PC are only ever text. */
function hint(t) {
  const k = (a, b) => `\u0001${a}\u0001 ${b}`;
  if (held) return k('Arrows', 'move') + '   ' + k('Enter', held.kind === 'part' ? 'put it in' : 'drop') + '   ' + k('Esc', 'cancel');
  if (t.slot != null)
    return st.slots[t.slot]
      ? k('Enter', onMat === st.slots[t.slot] ? 'put back' : 'turn over') + '   ' + k('Space', 'pick up') + '   ' + k('Delete', 'take off')
      : k('Enter', 'add a key');
  if (t.part)
    return ACT[t.part].desc + '\n' + k('Enter', onMat ? 'put it in' : 'pick up') + (onMat ? '   ' + k('Esc', 'leave it as it was') : '');
  if (t.type === 'mat') return k('Enter', 'put it back');
  if (t.screen) return t.screen === 'keys' ? 'Keys always stays' : k('Enter', st.shown[t.screen] ? 'hide it' : 'show it');
  if (t.type === 'aerial') return 'Wi-Fi';
  if (t.type === 'plug') return 'USB';
  if (t.type === 'undo') return k('Enter', 'undo') + '   ' + k('Ctrl+Z', 'from anywhere');
  return k('Enter', sound ? 'turn sounds off' : 'turn sounds on');
}
function focusOn(k) {
  sync();
  if (btn[k]) {
    btn[k].focus();
    return true;
  }
}
function go(dx, dy) {
  const a = things(),
    c = a.find((t) => t.k === focusKey);
  if (!c) {
    focusOn('slot0');
    return;
  }
  if (held) {
    const x = (held.slot % 7) + dx,
      y = ((held.slot / 7) | 0) + dy;
    if (x >= 0 && x < 7 && y >= 0 && y < 4) {
      aim(y * 7 + x);
      click();
      sync();
      wake();
    }
    return;
  }
  const m = (t) => [t.r.x + t.r.w / 2, t.r.y + t.r.h / 2],
    [cx, cy] = m(c);
  const pick = (l) => {
    let b = null,
      bs = 1e9;
    for (const t of l) {
      if (t === c) continue;
      const [x, y] = m(t),
        al = (x - cx) * dx + (y - cy) * dy,
        ac = Math.abs((x - cx) * dy) + Math.abs((y - cy) * dx);
      if (al < 8 || ac > al * 2.5) continue;
      const s = al + ac * 2.4;
      if (s < bs) {
        bs = s;
        b = t;
      }
    }
    return b;
  };
  const same = a.filter((t) => t.g === c.g);
  let n = pick(same);
  if (n && c.g !== 'keys' && c.g !== 'parts' && Math.abs((m(n)[0] - cx) * dy + (m(n)[1] - cy) * dx) > 120) n = null;
  n = n || pick(a.filter((t) => t.g !== c.g));
  if (n) focusOn(n.k);
}
addEventListener('keydown', (e) => {
  const k = e.key;
  if (e.target.closest?.('#paper') && !((e.ctrlKey || e.metaKey) && e.target.tagName !== 'INPUT')) return;
  if (k.length === 1 && /\S/.test(k) && !e.ctrlKey && !e.metaKey && !e.altKey) {
    line.focus();
    return;
  }
  if (['Control', 'Shift', 'Alt', 'Meta'].includes(k)) return;
  active = true;
  if (e.ctrlKey || e.metaKey) {
    const l = k.toLowerCase();
    if (l === 'z') {
      e.preventDefault();
      step(e.shiftKey ? 1 : -1);
    } else if (l === 'y') {
      e.preventDefault();
      step(1);
    }
    return;
  }
  const arrows = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1] }[k];
  const was = kb;
  if (arrows || ['Tab', 'Enter', ' ', 'Delete', 'Escape'].includes(k)) {
    if (held && !held.keys && k !== 'Escape') {
      e.preventDefault();
      return;
    }
    if (k !== 'Escape') {
      kb = true;
      hover = null;
      document.body.classList.add('kb');
    }
  }
  const f = focusKey && btn[focusKey]?.t;
  if (arrows) {
    e.preventDefault();
    go(...arrows);
  } else if (k === 'Escape') {
    if (held) cancel();
    else if (onMat) {
      const id = onMat;
      putBack();
      if (kb) homeFocus(id);
    }
  } else if (k === 'Tab') {
    if (held) e.preventDefault();
  } else if ((k === ' ' || k === 'Enter') && e.repeat) e.preventDefault();
  else if (k === ' ' && f && !held && f.slot != null && st.slots[f.slot]) {
    e.preventDefault();
    spaceUsed = true;
    const id = st.slots[f.slot];
    if (onMat === id) onMat = 0;
    grab({ kind: 'tile', id }, f);
  } else if (k === 'Delete' && f && f.slot != null && st.slots[f.slot] && !held) {
    const id = st.slots[f.slot];
    takeOff(id);
  }
  sync();
  wake();
});
let spaceUsed = false;
addEventListener(
  'keyup',
  (e) => {
    if (e.key === ' ' && spaceUsed) {
      e.preventDefault();
      spaceUsed = false;
    }
  },
  true,
);
