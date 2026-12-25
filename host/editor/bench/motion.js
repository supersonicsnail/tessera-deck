/* How things move: every tile and screen chases its place on a spring. */
// ---- moving things: every object chases its place on springs, with weight ----
const tiles = {};
const body = (o) => Object.assign({ x: 0, y: 0, z: 0, rx: 0, ry: 0, rz: 0, s: 1, vx: 0, vy: 0, vz: 0, vrx: 0, vry: 0, vrz: 0, vs: 0 }, o);
function mk(id) {
  return (tiles[id] = body({
    id,
    x: STACK[0],
    y: STACK[1],
    z: FLOOR + TZ * 2.5,
    act: st.acts[id],
    part: st.acts[id],
    turn: 0,
    seed: id * 0.37,
    col: [...rgb(face(st.acts[id]).c)],
    lift: 0,
  }));
}
const face = (a) => (a ? KIND[ACT[a].kind] : { c: '#dcb27a', ink: '#4a2f16' });
const spring = (o, p, t, k, c, dt) => {
  const v = 'v' + p;
  o[v] += ((t - o[p]) * k - o[v] * c) * dt;
  o[p] += o[v] * dt;
  return Math.abs(t - o[p]) + Math.abs(o[v]) * 0.02;
};
let onMat = 0,
  matT = 0,
  held = null,
  flights = [],
  knobT = 0,
  knobR = 0,
  knobV = 0,
  hover = null;
const carts = SCREENS.map((s, i) => body({ x: SX, y: screenY(i), z: 20, id: s.id, i, no: 0 }));
const aer = body({ s: 1, rz: -1.12 }),
  plug = body({ x: USBX + 50, y: 44, z: 14, rz: 0.3 }),
  sw = { x: 0, v: 0 };
const tw = body({ x: 900, y: 900, z: 120 });
function arrive() {
  for (const id in tiles) {
    const t = tiles[id],
      i = st.slots.indexOf(+id),
      [x, y] = slotXY(i);
    t.x = x + ((spanOf(id) - 1) * CW) / 2;
    t.y = y;
    if (!calm.matches) {
      t.z = 260 + i * 13;
      t.delay = 0.1 + i * 0.022;
      t.y = y - 30;
      t.rx = 0.5;
    } else t.z = FLOOR + TZ / 2;
  }
}
const spanOf = (id) => ACT[st.acts[id]]?.span || 1,
  wide = (a) => TW + CW * ((ACT[a]?.span || 1) - 1);
const spin = (t) => t.turn * Math.PI * 2;
function where(id) {
  id = +id;
  const i = st.slots.indexOf(id);
  if (i < 0) return null;
  const [x, y] = slotXY(i);
  return { x: x + ((spanOf(id) - 1) * CW) / 2, y, z: FLOOR + TZ / 2, rz: 0 };
}
const over = () => (held && held.kind !== 'cart' && held.kind !== 'plug' && held.kind !== 'aerial' ? held.target : null);
function stepTile(t, dt) {
  let g = where(t.id),
    k = 230,
    c = 25,
    ry = spin(t),
    rx = 0,
    s = 1,
    zk = 300,
    zc = 20;
  if (t.delay > 0) {
    t.delay -= dt;
    return 9;
  }
  if (!g && held && held.id === t.id) g = { x: 0, y: 0, z: 0 };
  if (!g) {
    g = { x: STACK[0], y: STACK[1], z: TZ * 2.5, rz: 0.05 };
    if (Math.hypot(t.x - g.x, t.y - g.y) < 6) {
      delete tiles[t.id];
      return 1;
    }
  }
  const o = over(),
    mine = held && held.kind === 'tile' && held.id === t.id;
  if (mine) {
    [g.x, g.y] = unproj(held.x, held.y, 86);
    g.z = 86;
    g.rz = 0;
    k = 620;
    c = 42;
    if (held.keys) {
      k = 260;
      c = 27;
    }
    rx = Math.max(-0.5, Math.min(0.5, -t.vy * 0.0007));
    ry += Math.max(-0.5, Math.min(0.5, t.vx * 0.0007));
  } else if (onMat === t.id) {
    [g.x, g.y] = unproj(MATC[0], MATC[1], 120);
    g.z = 120;
    g.rz = -0.03;
    ry += Math.PI;
    s = t.part && ACT[t.part].span > 1 ? 1.35 : 2.02;
    k = 120;
    c = 19;
    const h = hover && hover.type === 'mat';
    rx = h ? -0.1 : 0;
  } else {
    const d = Math.hypot(t.x - g.x, t.y - g.y);
    if (d > 10) {
      g.z += t.low ? 48 : 90 + Math.min(60, d * 0.12);
      k = t.fast ? 300 : 170;
      c = t.fast ? 24 : 23;
    } else t.low = t.fast = 0;
    if (Math.abs(t.ry - ry) > 0.35) g.z += 62;
    const i = st.slots.indexOf(t.id);
    if (o && i >= 0 && st.slots[o.slot] === t.id) {
      if (held.kind === 'tile') {
        rx = 0.34;
        g.z += 17;
      } else {
        ry -= 0.5;
        g.z += 22;
      }
    } else if (hover && !held && ((hover.slot === i && i >= 0) || hover.loose === t.id) && !kb) {
      rx = 0.17;
      g.z += 9;
    }
    if (t.nudge > 0) {
      t.nudge -= dt;
      ry += 1.15 * Math.sin(Math.min(1, (1.1 - t.nudge) / 1.1) * Math.PI);
      g.z += 30 * Math.sin(((1.1 - t.nudge) / 1.1) * Math.PI);
    }
  }
  if (Math.cos(t.ry) < 0 && t.act !== t.part && !t.wait) {
    t.act = t.part;
  }
  let e = 0;
  {
    const w = onMat === t.id && o && o.mat && held.kind === 'part' ? 1 : 0;
    t.pop = (t.pop || 0) + (w - (t.pop || 0)) * Math.min(1, dt * 13);
    e += Math.abs(w - t.pop) * 4;
  }
  for (const [p, v] of [
    ['x', g.x],
    ['y', g.y],
  ])
    e += spring(t, p, v, k, c, dt);
  e += spring(t, 'z', g.z, zk, zc, dt);
  if (t.z < g.z && t.vz < 0 && g.z < 120 && !mine && onMat !== t.id && Math.hypot(t.x - g.x, t.y - g.y) < 12) {
    if (t.vz < -60) knock(-t.vz / 2600);
    t.z = g.z;
    t.vz *= t.vz < -60 ? -0.3 : 0;
  }
  e +=
    20 *
    (spring(t, 'rx', rx, 190, 15, dt) +
      spring(t, 'ry', ry, 70, 12.5, dt) +
      spring(t, 'rz', g.rz, 140, 15, dt) +
      spring(t, 's', s, 130, 20, dt));
  const cl = rgb(face(onMat === t.id && !t.wait ? t.part : t.act).c);
  for (let q = 0; q < 3; q++) {
    const m = cl[q] - t.col[q];
    t.col[q] += m * Math.min(1, dt * 7);
    e += Math.abs(m) * 2;
  }
  return e;
}
function matSocket(t) {
  // where the part sits on the back of a turned key
  const m = tileM(t),
    p = [0, -13, -TZ / 2 - 3, 1];
  return [0, 1, 2].map((r) => m[r] * p[0] + m[4 + r] * p[1] + m[8 + r] * p[2] + m[12 + r]);
}
const tileM = (t) => mat(t.x, t.y, t.z, t.rx, t.ry, t.rz, t.s);
function fly(a, from, to, done, s0 = 1, s1 = 1) {
  flights.push({ a, from, to, done, t: 0, s0, s1, d: calm.matches ? 0.01 : 0.34 });
}
let simT = 0;
function sim(dt) {
  let e = 0;
  simT += dt;
  for (const id in tiles) e += stepTile(tiles[id], dt);
  for (const f of flights) {
    f.t += dt / f.d;
    e += 9;
    if (f.t >= 1) {
      f.dead = 1;
      f.done && f.done();
    }
  }
  flights = flights.filter((f) => !f.dead);
  for (const c of carts) {
    const on = st.shown[c.id],
      h = held && held.kind === 'cart' && held.id === c.id;
    let gx = on ? SX : 88,
      rz = on ? 0 : c.i % 2 ? 0.05 : -0.06,
      z = on ? 20 : 13;
    if (h) {
      gx = Math.max(80, Math.min(SX + (c.id === 'keys' ? 0 : 4), held.sx + (held.x - held.x0) * (c.id === 'keys' ? 0.06 : 1)));
      z = 24;
      rz = gx < 150 ? 0.03 : 0;
    } else if (hover && hover.screen === c.id && !kb && c.id !== 'keys') gx += on ? -9 : 9;
    if (c.no > 0) {
      c.no -= dt;
      gx += Math.sin(c.no * 34) * 5;
    }
    if (!on && !h && c.x > 150) z = 20;
    const px = c.x;
    e += spring(c, 'x', gx, h ? 700 : 240, h ? 48 : 21, dt) + spring(c, 'z', z, 300, 20, dt) + 20 * spring(c, 'rz', rz, 150, 14, dt);
    if (on && px < SX && c.x >= SX && c.vx > 40) knock(0.15);
  }
  {
    const h = held && held.kind === 'aerial';
    const g = h ? held.a : link !== 'usb' ? -1.12 : 0;
    e += 20 * spring(aer, 'rz', g, 150, 13, dt) + 9 * spring(aer, 's', h ? 1 : link !== 'usb' ? 0.66 : 0.4, 120, 17, dt);
  }
  {
    const h = held && held.kind === 'plug',
      o = !h && hover && hover.type === 'plug' && !kb;
    let g = link === 'usb' ? { x: USBX, y: 73, rz: 0, z: 13 } : { x: USBX + (o ? 28 : 44), y: 46, rz: o ? 0.12 : 0.3, z: 14 };
    if (h) {
      const near = Math.abs(held.x - USBX) < 34 && held.y > 48;
      const q = unproj(held.x, held.y, 30);
      g = {
        x: near ? USBX : q[0],
        y: Math.min(near ? 62 : 78, q[1]),
        rz: near ? 0 : Math.max(-0.5, Math.min(0.5, (q[0] - USBX) * 0.006)),
        z: near ? 13 : 30,
      };
    }
    e +=
      spring(plug, 'x', g.x, h ? 500 : 260, h ? 40 : 22, dt) +
      spring(plug, 'y', g.y, h ? 500 : 260, h ? 40 : 22, dt) +
      spring(plug, 'z', g.z, 300, 24, dt) +
      20 * spring(plug, 'rz', g.rz, 160, 15, dt);
  }
  knobV += ((knobT - knobR) * 160 - knobV * 14) * dt;
  knobR += knobV * dt;
  e += 20 * (Math.abs(knobT - knobR) + Math.abs(knobV) * 0.02);
  sw.v += ((sound ? 1 : 0) - sw.x) * 260 * dt - sw.v * 22 * dt;
  sw.x += sw.v * dt;
  e += 5 * (Math.abs((sound ? 1 : 0) - sw.x) + Math.abs(sw.v) * 0.05);
  if (kb && focusRect) {
    const r = focusRect,
      z = held ? 100 : 46,
      q = unproj(r.x + r.w - 3, r.y + r.h - 5, z);
    e += spring(tw, 'x', q[0], 230, 24, dt) + spring(tw, 'y', q[1], 230, 24, dt) + spring(tw, 'z', z, 200, 20, dt);
  }
  e += 20 * spring(tw, 's', held ? 1 : 0, 200, 20, dt);
  return e;
}
