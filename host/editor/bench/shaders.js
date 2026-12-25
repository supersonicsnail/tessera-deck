/* What the graphics card runs. One fixed eye over the bench, one warm lamp up on the left, soft shadows.
   `surface` is a SURFACE of renderer.js. LITE is the plainer version for a PC without a graphics card. */
import { EYE } from './view.js';

const NEAR = (EYE.z - 500) / EYE.z,
  FAR = (EYE.z + 60) / EYE.z;

/* Heights from 60 under the table to 500 above it fit in the shadow map; shadows fall down and to the right. */
const SHADOW = 'const vec2 SLANT = vec2(.5, .62); const float LOWEST = 60., HEIGHTS = 560.;';

export const VERTEX = `#version 300 es
layout(location=0) in vec3 position;
layout(location=1) in vec3 normal;
uniform mat4 matrix;
uniform vec4 area;      // left, top, width and height of what is seen
uniform vec3 eye;
uniform float toShadowMap;
out vec3 benchPoint, benchNormal, ownPoint, ownNormal;
const float NEAR = ${NEAR}, FAR = ${FAR};
${SHADOW}
void main() {
  vec4 point = matrix * vec4(position, 1.);
  benchPoint = point.xyz;
  benchNormal = mat3(matrix) * normal;
  ownPoint = position;
  ownNormal = normal;
  if (toShadowMap > .5) {
    vec2 fallen = point.xy + SLANT * point.z;
    gl_Position = vec4((fallen - area.xy) / area.zw * 2. - 1., 1. - 2. * (point.z + LOWEST) / HEIGHTS, 1.);
    return;
  }
  float w = (${EYE.z}. - point.z) / ${EYE.z}.;
  vec2 seen = (eye.xy * w + (point.xy - eye.xy) - area.xy * w) / area.zw * 2. - w;
  float b = 2. * NEAR * FAR / (NEAR - FAR), a = -1. - b / NEAR;
  gl_Position = vec4(seen.x, -seen.y, a * w + b, w);
}`;

export const SHADOW_FRAGMENT = `#version 300 es
precision mediump float;
out vec4 colour;
void main() { colour = vec4(1); }`;

const WOOD = `
#ifdef LITE
vec3 wood(vec2 p, vec3 base) { return base * (.9 + .16 * noise((p + seed * 37.) * vec2(.02, .5))); }
#else
vec3 wood(vec2 p, vec3 base) {
  p += seed * vec2(37., 91.);
  float wave = noise(p * vec2(.006, .03)) * 9.;
  float rings = sin((p.y + wave * 5.) * .55 + noise(p * vec2(.02, .2)) * 3.) * .5 + .5;
  float grain = noise(p * vec2(.05, 1.6)), fine = noise(p * vec2(.12, 3.4));
  return base * (.86 + .11 * rings + .09 * grain + .06 * fine) * mix(vec3(1.), vec3(1.03, .98, .9), rings);
}
#endif`;

/* How much lamp light reaches a point, from 0 to 1. The further away the thing in between, the softer its shadow. */
const LAMP_LIGHT = `
float heightAt(vec2 p) { return (1. - texture(shadowMap, p).r) * HEIGHTS - LOWEST; }
#ifdef LITE
float lampLight(vec3 point, vec3 normal) {
  vec3 q = point + normal * 2.6;
  vec2 middle = (q.xy + SLANT * q.z - shadowArea.xy) / shadowArea.zw;
  float limit = q.z + 2.5 + (1. - normal.z) * 5., light = 0.;
  for (int i = 0; i < 4; i++) {
    vec2 offset = vec2(i & 1, i >> 1) * 3. - 1.5;
    light += heightAt(middle + offset / shadowArea.zw) > limit ? 0. : .25;
  }
  return light;
}
#else
float lampLight(vec3 point, vec3 normal) {
  vec3 q = point + normal * 2.6;
  vec2 middle = (q.xy + SLANT * q.z - shadowArea.xy) / shadowArea.zw;
  float turn = random(floor(gl_FragCoord.xy)) * 6.283, slope = (1. - normal.z) * 5.;
  // First: how far above this point are the things that shade it?
  float above = 0., found = 0.;
  int looks = cheap > .5 ? 5 : 9;
  for (int i = 0; i < looks; i++) {
    float a = float(i) * 2.4 + turn, r = sqrt((float(i) + .5) / float(looks)) * 22.;
    float height = heightAt(middle + vec2(cos(a), sin(a)) * r / shadowArea.zw);
    if (height > q.z + 1.8 + slope) { above += height - q.z; found += 1.; }
  }
  if (found < .5) return 1.;
  // Then: how much of the lamp is hidden, over a circle as wide as the shadow is soft?
  float softness = clamp(above / found * .16, 1.1, 26.), light = 0.;
  int rays = cheap > .5 ? 8 : 22;
  for (int i = 0; i < rays; i++) {
    float a = float(i) * 2.4 + turn, r = sqrt((float(i) + .5) / float(rays)) * softness;
    float height = heightAt(middle + vec2(cos(a), sin(a)) * r / shadowArea.zw);
    light += height > q.z + 1.6 + r * .45 + slope ? 0. : 1.;
  }
  return light / float(rays);
}
#endif`;

export const FRAGMENT = `#version 300 es
precision highp float;
in vec3 benchPoint, benchNormal, ownPoint, ownNormal;
uniform vec4 shadowArea;
uniform vec3 eye, paint, size;
uniform float surface, seed, alpha, hasFront, hasBack, glow, cheap;
uniform sampler2D front, back;
uniform highp sampler2D shadowMap;
out vec4 colour;
${SHADOW}
float random(vec2 p) { p = fract(p * vec2(123.34, 456.21)); p += dot(p, p + 45.32); return fract(p.x * p.y); }
float noise(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  f = f * f * (3. - 2. * f);
  return mix(mix(random(i), random(i + vec2(1, 0)), f.x), mix(random(i + vec2(0, 1)), random(i + vec2(1, 1)), f.x), f.y);
}
${WOOD}
${LAMP_LIGHT}
vec3 withPicture(vec3 under, vec4 picture) { return under * (1. - picture.a) + picture.rgb; }
void main() {
  vec3 N = normalize(benchNormal), c = paint;
  float gloss = .25, sharpness = 26., cover = 1.;
  bool onTop = ownNormal.z > .93, below = ownNormal.z < -.93, metal = surface > 2.5 && surface < 3.5, picture = surface > 5.6;
  vec2 side = vec2(ownPoint.x + ownPoint.y, ownPoint.z * 1.7); // wood grain runs around the sides
  if (surface < .5) {
    // plain
  } else if (surface < 1.5) { // wood
    c = wood(onTop || below ? ownPoint.xy : side, paint);
    gloss = .12;
  } else if (surface < 2.5) { // table
#ifdef LITE
    c = paint * 1.06;
    gloss = .0;
#else
    vec2 p = benchPoint.xy;
    c = paint * (.93 + .07 * noise(p * 1.9) + .05 * noise(p * .35 + 9.) + .07 * noise(p * .012));
    c = mix(c, paint * 1.35, smoothstep(.8, .95, noise(p * .8 + 40.)) * .25);
    gloss = .05;
#endif
  } else if (metal) {
    gloss = 1.3;
    sharpness = 60.;
    c = paint * (.9 + .1 * noise(ownPoint.xy * vec2(.2, 3.)));
  } else if (surface < 4.5) { // tile: paint on a wooden foot
    if (ownPoint.z < -size.z * .5 + 9.) {
      c = wood(below ? ownPoint.xy : side, vec3(.87, .69, .46));
      gloss = .1;
    } else {
      c = paint * (.985 + .03 * noise(ownPoint.xy * .5 + seed));
      gloss = .32;
    }
  } else if (surface < 5.5) { // felt
    c = paint * (.9 + .1 * random(floor(ownPoint.xy * 1.5)) + .08 * noise(ownPoint.xy * .7));
    gloss = 0.;
  } else { // picture
    vec4 t = texture(front, ownPoint.xy / size.xy + .5);
    cover = t.a;
    c = t.a > 0. ? t.rgb / t.a : t.rgb;
    gloss = 0.;
  }
  if (!picture && onTop && hasFront > .5) c = withPicture(c, texture(front, ownPoint.xy / size.xy + .5, -.6));
  if (!picture && below && hasBack > .5)
    c = withPicture(c, texture(back, vec2(.5 - ownPoint.x / size.x, ownPoint.y / size.y + .5), -.6));

  c = pow(max(c, 0.), vec3(2.2)); // light adds up in linear colours
  vec3 toLamp = normalize(vec3(-.5, -.62, 1.)), toEye = normalize(eye - benchPoint);
  float facing = max(dot(N, toLamp), 0.), light = facing > 0. ? lampLight(benchPoint, N) : 0.;
  vec2 fromPool = (benchPoint.xy - vec2(560., 250.)) / vec2(980., 640.);
  float pool = exp(-dot(fromPool, fromPool)); // the lamp shines brightest a little left of the middle
  vec3 lamp = vec3(1., .9, .74) * (.42 + .66 * pool);
  vec3 room = mix(vec3(.12, .12, .17), vec3(.27, .3, .35), N.z * .5 + .5) * (.7 + .4 * pool);
  float shine = pow(max(dot(N, normalize(toLamp + toEye)), 0.), sharpness) * gloss;
  float edge = metal ? .35 * pow(max(dot(reflect(-toEye, N), normalize(vec3(.3, -.9, .5))), 0.), 3.) : 0.;
  vec3 lit = c * (room + lamp * facing * light * 1.12) + lamp * shine * light * (metal ? c * 1.6 : vec3(.5)) + c * edge;
  lit = mix(lit, c * 1.15, glow);
  lit = lit / (1. + max(lit - .8, 0.) * .45);
  colour = vec4(pow(lit, vec3(1. / 2.2)), 1.);
  if (picture) colour = vec4(colour.rgb, 1.) * cover * alpha;
}`;
