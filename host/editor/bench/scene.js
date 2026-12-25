/* What the bench looks like. */
// ---- drawing the bench ----
const INK = '#f6efdc';
function prints() {
  return draw('bench', DW, DH, 1, (g) => {
    words(g, 'Undo', KNOB[0], 87, 14, INK);
    words(g, 'Sounds', SND[0], 87, 14, INK);
    words(g, 'Hidden screens', 18, 124, 15, INK, { align: 'left', w: 600 });
    words(g, 'Click a screen to hide it or show it.', 18, 144, 14, INK, { align: 'left', max: 140 });
    words(g, 'USB cable', 880, 40, 14, INK, { align: 'right' });
  });
}
function matPrint(open) {
  return draw('mat' + open + (want?.use || ''), MATR[2], MATR[3], 1, (g, w, h) => {
    g.strokeStyle = '#ffffff55';
    g.lineWidth = 1.5;
    g.setLineDash([7, 6]);
    g.beginPath();
    g.roundRect(9, 9, w - 18, h - 18, 10);
    g.stroke();
    if (open) {
      words(
        g,
        want ? (want.use === 'hold' ? 'Now click what holding it does' : 'Now click what it does next') : 'Click a part to swap it in',
        w / 2,
        35,
        16,
        '#fff',
        { w: 600 },
      );
      words(g, 'or click the key to put it back', w / 2, 55, 14, '#fff');
    } else {
      g.setLineDash([]);
      g.strokeStyle = '#ffffffaa';
      g.lineWidth = 2.5;
      g.beginPath();
      g.roundRect(w / 2 - 62, 62, 124, 138, 17);
      g.stroke();
      icon(g, 'M4 12a8 8 0 0 1 14-5.300L20 9M20 4v5h-5M20 12a8 8 0 0 1-14 5.300L4 15M4 20v-5h5', w / 2, 131, 58, '#ffffffcc', 1.7);
      words(g, want ? 'Now click a part for that place' : 'Click any part to make a key', w / 2, 240, 17, '#fff', { w: 600 });
      words(
        g,
        want ? 'Or write what you want at the top.' : 'It goes straight on the panel. Click a key to turn it over and change it.',
        w / 2,
        265,
        14.5,
        '#fff',
        { max: 270 },
      );
    }
  });
}
function trayPrint() {
  return draw('tray', TR[2] - 16, TR[3] - 14, 1, (g) => {
    g.translate(-TI[0], -TI[1]);
    for (const G of GROUPS) {
      words(g, KIND[G.k].name, G.x + 6, TI[1] + 12, 13.7, '#3b2413', { align: 'left', w: 700 });
      for (const a of G.ids) {
        const [x, y] = CELLS[a];
        fitWords(g, ACT[a].name, x, y + 31.5, 13.7, '#2b1a0e', 71);
      }
    }
  });
}
/* One line that never leaves its place: smaller first, then cut short. */
function fitWords(g, text, x, y, size, ink, max) {
  let s = size;
  const wide = () => {
    g.font = `500 ${s}px Rubik,"Segoe UI",sans-serif`;
    return g.measureText(text).width > max;
  };
  while (wide() && s > size - 2.5) s -= 0.5;
  if (wide()) {
    while (text.length > 2 && g.measureText(text + '…').width > max) text = text.slice(0, -1);
    text = text.trim() + '…';
  }
  words(g, text, x, y, s, ink, { w: 500 });
}
function tileTop(a) {
  const f = face(a);
  return draw('t' + a, wide(a), TH, 1.5, (g, w) => {
    if (!a) return;
    icon(g, ACT[a].icon, w / 2, 39, 39, f.ink, 2);
    fitWords(g, ACT[a].name, w / 2, 81, 14.5, f.ink, w - 8);
  });
}
function tileBack(a) {
  return draw('k' + a, wide(a), TH, 2.6, (g, w, h) => {
    const G = g.createRadialGradient(w / 2 - 3, 31, 6, w / 2, 36, 25);
    G.addColorStop(0, '#160c06');
    G.addColorStop(0.8, '#4a2c15');
    G.addColorStop(1, '#2a1708');
    g.fillStyle = G;
    g.beginPath();
    g.arc(w / 2, 36, 24.5, 0, 7);
    g.fill();
    g.strokeStyle = '#fff6';
    g.lineWidth = 0.8;
    g.beginPath();
    g.arc(w / 2, 36.5, 24.7, 0.5, 2.6);
    g.stroke();
    const d = a ? ACT[a].desc : '';
    words(g, d.length > 44 ? d.slice(0, 43) + '…' : d, w / 2, 75, 7.6, '#2f1a0a', { max: w - 12, w: 600 });
  });
}
const partTop = (a) => draw('p' + a, 46, 46, 2.6, (g) => icon(g, ACT[a].icon, 23, 23, 22, KIND[ACT[a].kind].ink, 2.2));
function cartTop(s, on) {
  return draw('s' + s.id + on, 124, 56, 1, (g, w, h) => {
    g.fillStyle = on ? '#fff0c9' : '#b9c4bb';
    g.beginPath();
    g.roundRect(20, 7, w - 28, h - 14, 5);
    g.fill();
    icon(g, s.icon, 40, h / 2, 23, '#241a30', 2);
    words(g, s.name, 57, h / 2 + 5, 14.5, '#241a30', { align: 'left', w: 600 });
    g.strokeStyle = '#0007';
    g.lineWidth = 2;
    for (const x of [7, 12]) {
      g.beginPath();
      g.moveTo(x, 14);
      g.lineTo(x, h - 14);
      g.stroke();
    }
  });
}
let lastSign = '';
function sign() {
  const t = signText();
  if (lastSign !== t) {
    dropTex('sign');
    lastSign = t;
  }
  return draw('sign', 440, 30, 1.5, (g) => words(g, t, 0, 20, 15.5, '#26222e', { align: 'left', w: 600 }));
}
function putPart(a, M, s = 1, o = {}) {
  const k = ACT[a].kind;
  put(partMesh(k), M, KIND[k].c, { A: partTop(a), sz: [46, 46, 12], seed: a.length, ...o });
}
function putTile(t) {
  const wait = t.wait;
  const showBack = Math.cos(t.ry) < 0.4 || t.nudge > 0;
  const M = tileM(t);
  const w = wide(t.act || t.part);
  put(box(w, TH, TZ, 14, 5), M, [...t.col], {
    mode: 4,
    A: tileTop(t.act),
    B: showBack ? tileBack(wait ? 0 : t.part) : null,
    sz: [w, TH, TZ],
    seed: t.seed,
  });
  if (showBack && t.part && !wait)
    putPart(
      t.part,
      mul(M, mat(-(t.pop || 0) * 27, -13 + (t.pop || 0) * 3, -TZ / 2 - 3 - (t.pop || 0) * 12, 0, Math.PI, (t.pop || 0) * 0.22, 1)),
    );
}
function scene() {
  L = [];
  D = [];
  const wood = '#d8a869',
    shell = '#e4dfd6',
    well = '#5d5661';
  put(box(3200, 2200, 20, 1, 0), mat(683, 384, -10), '#3f8a6d', { mode: 2, noShadow: 1, sz: [3200, 2200, 20] });
  decal(prints(), DW / 2, DH / 2, 0.4, DW, DH);
  // panel: a pale metal tray
  put(box(PW, PH, 4, 16, 1), mat(PX + PW / 2, PY + PH / 2, 2), well, { sz: [PW, PH, 4] });
  const bar = (x, y, w, h, z, c = shell, o = {}) =>
    put(box(w, h, z, Math.min(5, w / 2, h / 2), 1.6), mat(x + w / 2, y + h / 2, z / 2), c, o);
  put(box(PW, 40, 27, 12, 3), mat(PX + PW / 2, PY + 20, 13.5), shell);
  bar(PX + PW - 13, PY + 20, 13, PH - 20, 27);
  put(box(PW, 24, 27, 10, 3), mat(PX + PW / 2, PY + PH - 12, 13.5), shell);
  bar(311, PY + 30, 10, PH - 45, 27);
  for (let i = 1; i < 7; i++) {
    bar(PX, SY + SHh * i - 2.5, 140, 5, 16);
  }
  for (let c = 1; c < 7; c++) bar(GX + CW * c - 2.5, GY, 5, CH * 4, 13, '#c9c3ba');
  for (let r = 1; r < 4; r++)
    bar(GX, GY + CH * r - 3, CW * 7, 6, r === 3 ? 18 : 13, r === 3 ? '#e0a63a' : '#c9c3ba', r === 3 ? { mode: 3 } : {});
  for (let i = 0; i < 28; i++) {
    const id = st.slots[i],
      [x, y] = slotXY(i);
    if (!id)
      decal(
        draw('plus', 40, 40, 1, (g) => icon(g, 'M12 5v14M5 12h14', 20, 20, 34, '#fff', 2.4)),
        x,
        y,
        4.4,
        40,
        40,
        { alpha: 0.55 },
      );
    else if (st.slots[i - 1] !== id && (id === onMat || (held && held.id === id)))
      decal(
        draw('gone' + st.acts[id], TW, 24, 1.5, (g) => fitWords(g, nm(id), TW / 2, 17, 14.5, '#fff', TW)),
        x,
        y,
        4.4,
        TW,
        24,
        { alpha: 0.75 },
      );
  }
  decal(
    draw('foot', 400, 20, 1.5, (g) => words(g, 'The bottom row stays on every page', 200, 14.5, 14, '#26222e')),
    GX + CW * 3.5,
    PY + PH - 12,
    27.4,
    400,
    20,
  );
  const o = over() || (want?.use === 'place' ? want : null);
  if (o && o.slot != null) {
    const [x, y] = slotXY(o.slot);
    decal(
      draw('glow', CW, CH, 1, (g, w, h) => {
        g.fillStyle = '#ffe9a8';
        g.beginPath();
        g.roundRect(3, 3, w - 6, h - 6, 10);
        g.fill();
      }),
      x,
      y,
      4.8,
      CW,
      CH,
      { emit: 0.75, alpha: 0.95 },
    );
  }
  // lamp and words on the panel's edge
  const l = link,
    lc = l === 'off' ? '#ff7a2e' : '#35e08a';
  put(cyl(9, 6, 1), mat(PX + 22, PY + 20, 28), '#26222e');
  put(ball(7), mat(PX + 22, PY + 20, 30), lc, { emit: 0.9 });
  decal(sign(), PX + 40 + 220, PY + 20, 27.4, 440, 30);
  // screens
  for (const c of carts) {
    const s = SCREENS[c.i],
      on = c.x > SX - 22;
    put(box(124, 56, 22, 7, 3), mat(c.x, c.y, c.z, 0, 0, c.rz), c.id === 'keys' ? '#8a6a2a' : '#33283f', {
      A: cartTop(s, on),
      sz: [124, 56, 22],
    });
  }
  // work mat, spare keys, parts tray
  put(box(MATR[2], MATR[3], 5, 16, 1.5), mat(MATR[0] + MATR[2] / 2, MATR[1] + MATR[3] / 2, 2.5), '#d5572f', { mode: 5 });
  decal(matPrint(onMat ? 1 : 0), MATR[0] + MATR[2] / 2, MATR[1] + MATR[3] / 2, 5.4, MATR[2], MATR[3]);
  const [tx, ty, tw_, th] = TR;
  put(box(tw_, th, 5, 8, 1), mat(tx + tw_ / 2, ty + th / 2, 2.5), '#edcfa0', { mode: 1, seed: 2 });
  const tb = (x, y, w, h, z) => put(box(w, h, z, 3, 1.5), mat(x + w / 2, y + h / 2, z / 2), wood, { mode: 1, seed: x * 0.01 });
  tb(tx, ty - 3, tw_, 8, 13);
  tb(tx, ty + th - 6, tw_, 7, 13);
  tb(tx, ty, 8, th, 16);
  tb(tx + tw_ - 8, ty, 8, th, 16);
  for (const G of GROUPS.slice(1)) tb(G.x - 7, ty + 4, 5, th - 10, 11);
  decal(trayPrint(), TI[0] + (tw_ - 16) / 2, TI[1] + (th - 14) / 2, 5.4, tw_ - 16, th - 14);
  for (const a in CELLS) {
    const [x, y] = CELLS[a],
      h = hover && hover.part === a && !held && !kb,
      mine = held && held.kind === 'part' && held.a === a;
    if (!mine) putPart(a, mat(x, y, 11 + (h ? 9 : 0), h ? 0.16 : 0, 0, ((a.charCodeAt(1) % 7) - 3) * 0.02, h ? 1.1 : 0.94));
  }
  if (held && held.kind === 'part') {
    held.px = held.px ?? held.x;
    held.py = held.py ?? held.y;
    const k = calm.matches ? 1 : 0.3;
    held.px += (held.x - held.px) * k;
    held.py += (held.y - held.py) * k;
    const [x, y] = unproj(held.px, held.py, 185);
    putPart(held.a, mat(x, y, 185, (held.y - held.py) * -0.012, (held.x - held.px) * 0.012, 0, 1.25));
  }
  for (const f of flights) {
    const q = 1 - Math.pow(1 - Math.min(1, f.t), 2.2),
      b = typeof f.to === 'function' ? f.to() : f.to,
      s = f.s0 + (f.s1 - f.s0) * q;
    putPart(
      f.a,
      mat(
        f.from[0] + (b[0] - f.from[0]) * q,
        f.from[1] + (b[1] - f.from[1]) * q,
        f.from[2] + (b[2] - f.from[2]) * q + Math.sin(q * Math.PI) * 60,
        Math.sin(q * Math.PI) * 0.7,
        0,
        q * 0.8,
        s,
      ),
    );
  }
  for (const id in tiles) putTile(tiles[id]);
  // aerial
  {
    const a = aer.rz,
      cx = Math.cos(a),
      sy = Math.sin(a),
      e = aer.s;
    put(cyl(11, 20, 3), mat(AER[0], AER[1], 10), '#26222e');
    [
      [5.5, 0],
      [4, 28 * e],
      [2.8, 56 * e],
    ].forEach(([r, o_], i) =>
      put(
        box(34, r * 2, r * 2, r * 0.9, r * 0.8),
        mat(AER[0] + cx * (17 + o_), AER[1] + sy * (17 + o_), 17, 0, 0, a),
        i ? '#d9dde2' : '#b9bec6',
        { mode: 3 },
      ),
    );
    put(ball(7.5), mat(AER[0] + cx * (36 + 56 * e), AER[1] + sy * (36 + 56 * e), 17), '#dc3f27');
    if (link === 'wifi' && !held)
      decal(
        draw('waves', 60, 60, 1.5, (g) => {
          g.strokeStyle = INK;
          g.lineCap = 'round';
          g.lineWidth = 3;
          for (const r of [15, 24]) {
            g.beginPath();
            g.arc(18, 42, r, -1.2, 0.0);
            g.stroke();
          }
        }),
        AER[0] + cx * 74 + 18,
        AER[1] + sy * 74 - 3,
        1,
        60,
        60,
        { alpha: 1 },
      );
  }
  // cable
  {
    const c = Math.cos(plug.rz),
      s = Math.sin(plug.rz),
      p = (x, y) => [plug.x + c * x - s * y, plug.y + s * x + c * y];
    put(box(26, 32, 17, 6, 3), mat(plug.x, plug.y, plug.z, 0, 0, plug.rz), '#26222e');
    const q = p(0, 22);
    put(box(16, 16, 8, 2, 1), mat(q[0], q[1], plug.z, 0, 0, plug.rz), '#d9dde2', { mode: 3 });
    put(box(12, 3, 2, 1, 0.4), mat(...p(0, 2), plug.z + 8.6, 0, 0, plug.rz), '#f2b21f', { emit: link === 'usb' ? 0.8 : 0 });
    put(box(24, 8, 22, 2, 1), mat(USBX, PY + 1, 11), '#4a4450');
    const A = p(0, -14),
      B = p(0, -60),
      E = [1240, -120],
      C = [1130, plug.y + 6],
      pts = [];
    for (let i = 0; i <= 40; i++) {
      const t = i / 40,
        u = 1 - t;
      pts.push([
        u * u * u * A[0] + 3 * u * u * t * B[0] + 3 * u * t * t * C[0] + t * t * t * E[0],
        u * u * u * A[1] + 3 * u * u * t * B[1] + 3 * u * t * t * C[1] + t * t * t * E[1],
        plug.z * u + 5 * t,
      ]);
    }
    put(tube(pts, 4.2), mat(0, 0, 0), '#f2b21f');
  }
  // undo knob and sound switch
  put(cyl(25, 6, 2), mat(KNOB[0], KNOB[1], 3), '#2f2838');
  put(
    mesh('knob', () =>
      solid(
        round((a) => 20 + 0.8 * Math.cos(a * 18)),
        20,
        3,
      ),
    ),
    mat(KNOB[0], KNOB[1], 16 + (hover && hover.type === 'undo' && !kb ? 3 : 0), 0, 0, knobR),
    past.length ? '#f2b21f' : '#b9a87e',
    {
      A: draw('knob', 44, 44, 1.5, (g) => icon(g, 'M9 14L4 9l5-5M4 9h10a6 6 0 0 1 0 12h-3', 22, 22, 24, '#2a1a0a', 2.4)),
      sz: [44, 44, 20],
    },
  );
  put(box(54, 28, 8, 13, 2), mat(SND[0], SND[1], 4), '#2f2838');
  put(cyl(11, 14, 3), mat(SND[0] - 13 + 26 * sw.x, SND[1], 14), sound ? '#35c27c' : '#a9a3ab');
  // tweezers, for people using the keyboard
  if (kb && focusRect)
    for (const k of [-1, 1]) {
      const len = 250,
        g = (4 + 9 * (1 - tw.s)) * k,
        a = 0.86,
        ca = Math.cos(a),
        sa = Math.sin(a),
        nx = -sa,
        ny = ca;
      const open_ = g * 0.5;
      put(
        mesh('prong', () =>
          solid(
            [
              [-125, -2, -0.05, -1],
              [60, -7, 0, -1],
              [125, -7, 0.7, -0.7],
              [125, 7, 0.7, 0.7],
              [60, 7, 0, 1],
              [-125, 2, -0.05, 1],
            ],
            5,
            1.5,
          ),
        ),
        mat(
          tw.x + ca * (len / 2 - 4) + nx * (open_ + k * 3),
          tw.y + sa * (len / 2 - 4) + ny * (open_ + k * 3),
          tw.z + 34,
          0,
          -0.26,
          a - g / len + k * 0.022,
        ),
        '#e8b24a',
        { mode: 3 },
      );
    }
}
