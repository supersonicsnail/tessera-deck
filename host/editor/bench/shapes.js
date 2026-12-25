/* The solid shapes on the bench, ready for the graphics card.
   An outline is a list of [x, y, nx, ny]: a point on the edge, and the way the edge faces there. */
import { gl, software } from './webgl.js';

const TURN = Math.PI * 2;

/* Points and normals are flat lists of x, y, z; triangles are point numbers, three by three. */
function upload(points, normals, triangles) {
  const count = points.length / 3,
    data = new Float32Array(count * 6);
  for (let i = 0; i < count; i++) {
    data.set(points.slice(i * 3, i * 3 + 3), i * 6);
    data.set(normals.slice(i * 3, i * 3 + 3), i * 6 + 3);
  }
  const vao = gl.createVertexArray(),
    buffers = [gl.createBuffer(), gl.createBuffer()];
  gl.bindVertexArray(vao);
  gl.bindBuffer(gl.ARRAY_BUFFER, buffers[0]);
  gl.bufferData(gl.ARRAY_BUFFER, data, gl.STATIC_DRAW);
  gl.enableVertexAttribArray(0);
  gl.enableVertexAttribArray(1);
  gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 24, 0);
  gl.vertexAttribPointer(1, 3, gl.FLOAT, false, 24, 12);
  gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, buffers[1]);
  gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, new Uint16Array(triangles), gl.STATIC_DRAW);
  gl.bindVertexArray(null);
  return { vao, count: triangles.length, buffers };
}

function free(mesh) {
  gl.deleteVertexArray(mesh.vao);
  mesh.buffers.forEach((buffer) => gl.deleteBuffer(buffer));
}

/* Joins points that lie in rows of `width` into a surface. `closed` joins the end of each row to its start. */
function joinRows(rows, width, closed) {
  const triangles = [];
  for (let r = 0; r < rows - 1; r++)
    for (let i = 0; i < (closed ? width : width - 1); i++) {
      const a = r * width + i,
        b = r * width + ((i + 1) % width);
      triangles.push(a, b, a + width, b, b + width, a + width);
    }
  return triangles;
}

/* Pushes an outline up into a solid this high. The radii round its top and bottom edges. */
export function extrude(outline, height, topRadius, bottomRadius = topRadius) {
  const points = [],
    normals = [],
    rings = [], // [how far inwards, height, how much the normal faces out, and up]
    steps = topRadius > 0.5 && !software ? 4 : 1,
    width = outline.length;
  const angles = Array.from({ length: steps + 1 }, (_, i) => ((i / steps) * Math.PI) / 2);
  for (const a of angles)
    rings.push([
      bottomRadius * (1 - Math.sin(a)),
      -height / 2 + bottomRadius * (1 - Math.cos(a)),
      Math.sin(a),
      -Math.cos(a),
    ]);
  for (const a of angles)
    rings.push([topRadius * (1 - Math.cos(a)), height / 2 - topRadius * (1 - Math.sin(a)), Math.cos(a), Math.sin(a)]);
  for (const [inwards, z, out, up] of rings)
    for (const [x, y, nx, ny] of outline) {
      points.push(x - nx * inwards, y - ny * inwards, z);
      normals.push(nx * out, ny * out, up);
    }
  const triangles = joinRows(rings.length, width, true);
  const closeWithLid = (ring, up) => {
    const first = points.length / 3,
      middle = first + width;
    points.push(...points.slice(ring * width * 3, (ring + 1) * width * 3), 0, 0, (up * height) / 2);
    for (let i = 0; i <= width; i++) normals.push(0, 0, up);
    for (let i = 0; i < width; i++) triangles.push(middle, first + i, first + ((i + 1) % width));
  };
  closeWithLid(0, -1);
  closeWithLid(rings.length - 1, 1);
  return upload(points, normals, triangles);
}

function roundedRect(width, height, radius) {
  const outline = [],
    steps = software ? 3 : 6;
  for (let corner = 0; corner < 4; corner++) {
    const x = (corner === 0 || corner === 3 ? 1 : -1) * (width / 2 - radius),
      y = (corner < 2 ? 1 : -1) * (height / 2 - radius);
    for (let i = 0; i <= steps; i++) {
      const a = ((corner + i / steps) * Math.PI) / 2;
      outline.push([x + Math.cos(a) * radius, y + Math.sin(a) * radius, Math.cos(a), Math.sin(a)]);
    }
  }
  return outline;
}

/* The outline that lies radiusAt(angle) from its middle. */
export function around(radiusAt, steps = 72) {
  const count = software ? 24 : steps;
  const points = Array.from({ length: count }, (_, i) => {
    const angle = (i / count) * TURN,
      radius = radiusAt(angle);
    return [Math.cos(angle) * radius, Math.sin(angle) * radius];
  });
  return points.map(([x, y], i) => {
    const before = points[(i + count - 1) % count],
      after = points[(i + 1) % count],
      dx = after[0] - before[0],
      dy = after[1] - before[1],
      length = Math.hypot(dx, dy);
    return [x, y, dy / length, -dx / length];
  });
}

/* For around(): a polygon whose corners are rounder when `sharpness` is low. */
const polygon = (radius, sides, sharpness) => (angle) => {
  const half = Math.PI / sides,
    fromSide = ((angle + half) % (2 * half)) - half,
    toSide = (radius * Math.cos(half)) / Math.cos(fromSide);
  return Math.pow(Math.pow(toSide, -sharpness) + Math.pow(radius * 0.985, -sharpness), -1 / sharpness) * 1.06;
};

const meshes = {};
/* Makes a shape once and remembers it by name. */
export const cached = (name, make) => (meshes[name] ??= make());

export const box = (w, h, height, radius = 3, edge = 1.5) =>
  cached(`box ${w},${h},${height},${radius},${edge}`, () => extrude(roundedRect(w, h, radius), height, edge));

export function cylinder(radius, height, edge = 2) {
  const outline = () => around(() => radius, 48);
  return cached(`cylinder ${radius},${height},${edge}`, () => extrude(outline(), height, edge));
}

/* Every kind of part has its own shape, so that colour is not the only difference. */
const PART_OUTLINES = {
  open: () => roundedRect(34, 34, 8),
  sound: () => around(() => 18.5),
  music: () => around(polygon(20, 6, 14)),
  pc: () => roundedRect(42, 30, 13),
  time: () => around((angle) => 18.2 + 1.1 * Math.cos(angle * 12)),
  show: () => around(polygon(23, 4, 9)),
};
export const partShape = (kind) => cached(`part ${kind}`, () => extrude(PART_OUTLINES[kind](), 12, 2.6, 1));

export const ball = (radius) =>
  cached(`ball ${radius}`, () => {
    const points = [],
      normals = [],
      ROWS = 13,
      WIDTH = 21;
    for (let row = 0; row < ROWS; row++)
      for (let i = 0; i < WIDTH; i++) {
        const down = (row / (ROWS - 1)) * Math.PI,
          angle = (i / (WIDTH - 1)) * TURN,
          normal = [Math.sin(down) * Math.cos(angle), Math.sin(down) * Math.sin(angle), Math.cos(down)];
        points.push(...normal.map((value) => value * radius));
        normals.push(...normal);
      }
    return upload(points, normals, joinRows(ROWS, WIDTH, false));
  });

/* A 1 x 1 sheet for pictures. */
export const flat = () =>
  cached('flat', () => {
    const corners = [-0.5, -0.5, 0, 0.5, -0.5, 0, 0.5, 0.5, 0, -0.5, 0.5, 0];
    return upload(corners, [0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1], [0, 1, 2, 0, 2, 3]);
  });

let lastCable = null;
/* A cable along a line of points. It moves all the time, so each one replaces the last. */
export function cable(line, radius) {
  const points = [],
    normals = [],
    SIDES = 8;
  line.forEach(([x, y, z], i) => {
    const before = line[Math.max(0, i - 1)],
      after = line[Math.min(line.length - 1, i + 1)],
      dx = after[0] - before[0],
      dy = after[1] - before[1],
      length = Math.hypot(dx, dy) || 1;
    for (let side = 0; side < SIDES; side++) {
      const angle = (side / SIDES) * TURN,
        normal = [(-dy / length) * Math.cos(angle), (dx / length) * Math.cos(angle), Math.sin(angle)];
      points.push(x + normal[0] * radius, y + normal[1] * radius, z + normal[2] * radius);
      normals.push(...normal);
    }
  });
  if (lastCable) free(lastCable);
  return (lastCable = upload(points, normals, joinRows(line.length, SIDES, true)));
}
