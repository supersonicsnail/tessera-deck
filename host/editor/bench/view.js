/* From places on the bench to places in the window. The bench is drawn 1366 x 768 and scaled to fit. */
export const BENCH = { width: 1366, height: 768 };
export const EYE = { x: 683, y: 1040, z: 1500 }; // in front of the bench and above it, like a person sitting there
/* Set by frame.js: pixels for one bench unit, where the bench starts in the window, and the window in bench units. */
export const view = { scale: 1, left: 0, top: 0, width: BENCH.width, height: BENCH.height, sharpness: 1 };

/* Where a point at height z is seen: [x, y, how much larger it looks]. */
export function project(x, y, z) {
  const w = (EYE.z - z) / EYE.z;
  return [EYE.x + (x - EYE.x) / w, EYE.y + (y - EYE.y) / w, 1 / w];
}

/* The point at height z that is seen at x, y. */
export function unproject(x, y, z) {
  const w = (EYE.z - z) / EYE.z;
  return [EYE.x + (x - EYE.x) * w, EYE.y + (y - EYE.y) * w];
}

/* The rectangle a thing of w x h with its middle at x, y, z covers. */
export function seenAt(x, y, z, w, h) {
  const [left, top, larger] = project(x, y, z);
  return { x: left - (w * larger) / 2, y: top - (h * larger) / 2, w: w * larger, h: h * larger };
}
