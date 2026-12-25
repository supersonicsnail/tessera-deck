/* A very small renderer: collect this frame's shapes and pictures with put() and lay(), then paint() them. */
import { rgb } from './colour.js';
import { placeAt } from './matrix.js';
import { FRAGMENT, SHADOW_FRAGMENT, VERTEX } from './shaders.js';
import { flat } from './shapes.js';
import { EYE, view } from './view.js';
import { canvas, gl, software } from './webgl.js';

/* What a shape is made of; shaders.js has the same numbers. */
export const SURFACE = { plain: 0, wood: 1, table: 2, metal: 3, tile: 4, felt: 5, picture: 6 };
const SHADOW_SIZE = software ? [1024, 640] : [2048, 1280];

function compile(type, source) {
  const shader = gl.createShader(type);
  gl.shaderSource(shader, source);
  gl.compileShader(shader);
  if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(shader));
  return shader;
}
function link(fragment) {
  const program = gl.createProgram();
  gl.attachShader(program, compile(gl.VERTEX_SHADER, VERTEX));
  gl.attachShader(program, compile(gl.FRAGMENT_SHADER, fragment));
  gl.linkProgram(program);
  if (!gl.getProgramParameter(program, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(program));
  const uniforms = {};
  for (let i = 0; i < gl.getProgramParameter(program, gl.ACTIVE_UNIFORMS); i++) {
    const { name } = gl.getActiveUniform(program, i);
    uniforms[name] = gl.getUniformLocation(program, name);
  }
  return { program, uniforms };
}
const picturePass = link(software ? FRAGMENT.replace('precision highp', '#define LITE 1\nprecision highp') : FRAGMENT);
const shadowPass = link(SHADOW_FRAGMENT);

const shadowMap = gl.createTexture();
gl.bindTexture(gl.TEXTURE_2D, shadowMap);
gl.texStorage2D(gl.TEXTURE_2D, 1, gl.DEPTH_COMPONENT24, ...SHADOW_SIZE);
gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
const shadowBuffer = gl.createFramebuffer();
gl.bindFramebuffer(gl.FRAMEBUFFER, shadowBuffer);
gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT, gl.TEXTURE_2D, shadowMap, 0);
gl.drawBuffers([gl.NONE]);
gl.bindFramebuffer(gl.FRAMEBUFFER, null);

const noPicture = gl.createTexture();
gl.bindTexture(gl.TEXTURE_2D, noPicture);
gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 1, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(4));

let shapes = [],
  pictures = [];
export function clear() {
  shapes = [];
  pictures = [];
}
/* Adds a shape. Options: surface, size, seed (of the wood grain), glow, front and back (pictures), noShadow. */
export function put(mesh, matrix, colour, options = {}) {
  shapes.push({ mesh, matrix, colour: rgb(colour), ...options });
}
/* Lays a picture flat at x, y, just above whatever is z high. Options: alpha, glow. */
export function lay(picture, x, y, z, w, h, options = {}) {
  const matrix = placeAt(x, y, z, 0, 0, 0, w, h, 1);
  pictures.push({ mesh: flat(), matrix, colour: [1, 1, 1], surface: SURFACE.picture, front: picture, ...options });
}

function drawMesh(mesh) {
  gl.bindVertexArray(mesh.vao);
  gl.drawElements(gl.TRIANGLES, mesh.count, gl.UNSIGNED_SHORT, 0);
}
function drawShadows(area) {
  const { program, uniforms } = shadowPass;
  gl.bindFramebuffer(gl.FRAMEBUFFER, shadowBuffer);
  gl.viewport(0, 0, ...SHADOW_SIZE);
  gl.clear(gl.DEPTH_BUFFER_BIT);
  gl.useProgram(program);
  gl.uniform4f(uniforms.area, ...area);
  gl.uniform1f(uniforms.toShadowMap, 1);
  for (const shape of shapes) {
    if (shape.noShadow) continue;
    gl.uniformMatrix4fv(uniforms.matrix, false, shape.matrix);
    drawMesh(shape.mesh);
  }
}
function drawOne(item) {
  const u = picturePass.uniforms;
  gl.uniformMatrix4fv(u.matrix, false, item.matrix);
  gl.uniform3fv(u.paint, item.colour);
  gl.uniform1f(u.surface, item.surface || SURFACE.plain);
  gl.uniform1f(u.seed, item.seed || 0);
  gl.uniform1f(u.alpha, item.alpha ?? 1);
  gl.uniform1f(u.glow, item.glow || 0);
  gl.uniform3fv(u.size, item.size || [1, 1, 1]);
  gl.uniform1f(u.hasFront, item.front ? 1 : 0);
  gl.uniform1f(u.hasBack, item.back ? 1 : 0);
  gl.activeTexture(gl.TEXTURE0);
  gl.bindTexture(gl.TEXTURE_2D, item.front || noPicture);
  gl.activeTexture(gl.TEXTURE1);
  gl.bindTexture(gl.TEXTURE_2D, item.back || noPicture);
  drawMesh(item.mesh);
}
/* Draws what was put and laid. `cheap` softens the shadows less, for a PC that cannot keep up. */
export function paint(cheap) {
  const seen = [-view.left / view.scale, -view.top / view.scale, view.width, view.height],
    shadowArea = [seen[0] - 20, seen[1] - 20, view.width + 120, view.height + 120];
  gl.enable(gl.DEPTH_TEST);
  gl.disable(gl.BLEND);
  drawShadows(shadowArea);

  const { program, uniforms } = picturePass;
  gl.bindFramebuffer(gl.FRAMEBUFFER, null);
  gl.viewport(0, 0, canvas.width, canvas.height);
  gl.clearColor(0.2, 0.4, 0.32, 1);
  gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
  gl.useProgram(program);
  gl.uniform1i(uniforms.front, 0);
  gl.uniform1i(uniforms.back, 1);
  gl.uniform1i(uniforms.shadowMap, 2);
  gl.activeTexture(gl.TEXTURE2);
  gl.bindTexture(gl.TEXTURE_2D, shadowMap);
  gl.uniform1f(uniforms.toShadowMap, 0);
  gl.uniform1f(uniforms.cheap, cheap ? 1 : 0);
  gl.uniform3f(uniforms.eye, EYE.x, EYE.y, EYE.z);
  gl.uniform4f(uniforms.area, ...seen);
  gl.uniform4f(uniforms.shadowArea, ...shadowArea);
  shapes.toReversed().forEach(drawOne); // the table was put first and lies under everything, so it goes last

  gl.enable(gl.BLEND);
  gl.blendFunc(gl.ONE, gl.ONE_MINUS_SRC_ALPHA);
  gl.depthMask(false);
  pictures.forEach(drawOne);
  gl.depthMask(true);
}
