/* Flat pictures and words, painted once at the screen's own sharpness and then laid on the shapes. */
import { iconAddress } from './pc.js';
import { animate } from './state.js';
import { view } from './view.js';
import { gl } from './webgl.js';

const textures = {};

/* A picture w x h in bench units, painted once by paint(g, w, h). `detail` above 1 is for things seen from close by. */
export function picture(name, w, h, detail, paint) {
  if (textures[name]) return textures[name];
  const sharpness = view.scale * view.sharpness * detail,
    canvas = document.createElement('canvas');
  canvas.width = Math.max(2, Math.ceil(w * sharpness));
  canvas.height = Math.max(2, Math.ceil(h * sharpness));
  const g = canvas.getContext('2d');
  g.scale(canvas.width / w, canvas.height / h);
  paint(g, w, h);
  const texture = (textures[name] = gl.createTexture());
  gl.bindTexture(gl.TEXTURE_2D, texture);
  gl.pixelStorei(gl.UNPACK_PREMULTIPLY_ALPHA_WEBGL, true);
  gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, canvas);
  gl.generateMipmap(gl.TEXTURE_2D);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR_MIPMAP_LINEAR);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
  return texture;
}

/* The pictures with this text in their name are painted again when they are needed; without it all of them, for when the
   window changed size. */
export function forgetPictures(text = '') {
  for (const name in textures) {
    if (!name.includes(text)) continue;
    gl.deleteTexture(textures[name]);
    delete textures[name];
  }
}

const font = (size, weight) => `${weight} ${size}px Rubik,"Segoe UI",sans-serif`;

/* The image of an icon. What shows it is painted again when it has arrived. */
const images = {}; // icon id -> image
function imageOf(id) {
  if (images[id]) return images[id];
  const image = (images[id] = new Image());
  image.onload = image.onerror = () => {
    forgetPictures(id); // the names of these pictures have the whole key in them
    animate();
  };
  image.src = iconAddress(id);
  return image;
}

/* `icon` is as parts.js has it. */
export function drawIcon(g, icon, x, y, size, ink, lineWidth = 2) {
  if (typeof icon !== 'string') {
    const image = imageOf(icon.image);
    if (image.naturalWidth) g.drawImage(image, x - size / 2, y - size / 2, size, size);
    else if (image.complete) drawIcon(g, icon.outline, x, y, size, ink, lineWidth);
    return;
  }
  g.save();
  g.translate(x - size / 2, y - size / 2);
  g.scale(size / 24, size / 24);
  g.strokeStyle = ink;
  g.lineWidth = lineWidth;
  g.lineCap = g.lineJoin = 'round';
  g.stroke(new Path2D(icon));
  g.restore();
}

function linesOf(g, text, width) {
  const lines = [''];
  for (const word of text.split(' ')) {
    const last = lines.at(-1),
      longer = last ? `${last} ${word}` : word;
    if (last && g.measureText(longer).width > width) lines.push(word);
    else lines[lines.length - 1] = longer;
  }
  return lines;
}

/* Writes text. With a `width` it goes on over several lines. */
export function write(g, text, x, y, size, ink, { weight = 500, align = 'center', width = 0 } = {}) {
  g.font = font(size, weight);
  g.fillStyle = ink;
  g.textAlign = align;
  g.textBaseline = 'alphabetic';
  const lines = width ? linesOf(g, text, width) : [text];
  lines.forEach((line, i) => g.fillText(line, x, y + i * size * 1.25));
}

/* Writes a few lines between two heights: smaller when they don't fit. */
export function writeInside(g, text, x, [top, bottom], size, ink, width) {
  let fitting = size;
  const isTooTall = () => {
    g.font = font(fitting, 600);
    return top + linesOf(g, text, width).length * fitting * 1.25 > bottom;
  };
  while (isTooTall() && fitting > size * 0.7) fitting -= 0.2;
  write(g, text, x, top + fitting, fitting, ink, { width, weight: 600 });
}

/* Writes one line that never gets wider than its place: smaller first, then cut short. */
export function writeToFit(g, text, x, y, size, ink, width) {
  const tooWide = (line, at) => {
    g.font = font(at, 500);
    return g.measureText(line).width > width;
  };
  let fitting = size,
    line = text;
  while (tooWide(line, fitting) && fitting > size - 2.5) fitting -= 0.5;
  if (tooWide(line, fitting)) {
    while (line.length > 2 && tooWide(line + '…', fitting)) line = line.slice(0, -1);
    line = line.trim() + '…';
  }
  write(g, line, x, y, fitting, ink);
}
