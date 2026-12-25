/* The size of the picture, and drawing only while something moves. */
// ---- size, and drawing only while something moves ----
function size() {
  DPR = Math.min(devicePixelRatio || 1, 2.5);
  S = Math.min(innerWidth / DW, innerHeight / DH);
  OX = (innerWidth - DW * S) / 2;
  OY = (innerHeight - DH * S) / 2;
  VWd = innerWidth / S;
  VHd = innerHeight / S;
  document.getElementById('paper').style.transform = `translate(${OX}px,${OY}px) scale(${S})`;
  for (const k in tex) dropTex(k);
  lastSign = '';
  setRes(1);
  sync();
  wake();
}
let res = 0,
  slow = false;
function setRes(r) {
  const w = Math.round(innerWidth * DPR * r),
    h = Math.round(innerHeight * DPR * r);
  if (cv.width !== w || cv.height !== h) {
    cv.width = w;
    cv.height = h;
  }
  res = r;
}
let raf = 0,
  last = 0,
  cost = 0,
  still = 0;
function wake() {
  still = 0;
  delete cv.dataset.still;
  if (!raf) {
    last = performance.now();
    raf = requestAnimationFrame(frame);
  }
}
function frame(now) {
  raf = 0;
  let dt = Math.min(0.3, Math.max(0.001, (now - last) / 1000));
  if (now - last > 5) cost = cost * 0.8 + (now - last) * 0.2;
  last = now;
  let e = 0;
  if (calm.matches) {
    for (let i = 0; i < 400; i++) {
      e = sim(1 / 120);
      if (e < 0.2) break;
    }
    e = 0;
  } else {
    const n = Math.max(1, Math.ceil(dt * 120));
    for (let i = 0; i < n; i++) e = sim(dt / n);
  }
  if (held && held.kind === 'part' && held.px != null) e += Math.abs(held.x - held.px) + Math.abs(held.y - held.py);
  if (e < 0.6) still++;
  else still = 0;
  const done = still > 6;
  if (!slow && cost > 34) slow = true;
  else if (slow && cost < 20) slow = false;
  setRes(done || (!slow && !SOFT) ? 1 : SOFT ? 0.36 : 0.62);
  scene();
  paint(slow && !done);
  if (!done || flights.length) raf = requestAnimationFrame(frame);
  else {
    cost = Math.min(cost, 30);
    cv.dataset.still = 1;
  }
}
addEventListener('resize', size);
