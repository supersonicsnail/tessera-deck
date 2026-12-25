/* 4 x 4 matrices, column by column. */

/* Turns by rx, ry and rz (applied as Rz * Rx * Ry), scales, and moves to x, y, z. */
export function placeAt(x, y, z, rx = 0, ry = 0, rz = 0, sx = 1, sy = sx, sz = sx) {
  const a = Math.cos(rx),
    b = Math.sin(rx),
    c = Math.cos(ry),
    d = Math.sin(ry),
    e = Math.cos(rz),
    f = Math.sin(rz);
  // prettier-ignore
  return [
    (e * c - f * b * d) * sx, (f * c + e * b * d) * sx, -a * d * sx, 0,
    -f * a * sy, e * a * sy, b * sy, 0,
    (e * d + f * b * c) * sz, (f * d - e * b * c) * sz, a * c * sz, 0,
    x, y, z, 1,
  ];
}

export function multiply(a, b) {
  const out = Array(16).fill(0);
  for (let column = 0; column < 4; column++)
    for (let row = 0; row < 4; row++)
      for (let k = 0; k < 4; k++) out[column * 4 + row] += a[k * 4 + row] * b[column * 4 + k];
  return out;
}

export const transform = (m, [x, y, z]) =>
  [0, 1, 2].map((row) => m[row] * x + m[4 + row] * y + m[8 + row] * z + m[12 + row]);
