/* Fits the bench to the window, and draws it only while something moves. */
import { drawHands } from './hands.js';
import { simulate } from './motion.js';
import { forgetPictures } from './pictures.js';
import { paint } from './renderer.js';
import { drawBench } from './scene.js';
import { animate, bench, calm } from './state.js';
import { BENCH, view } from './view.js';
import { canvas, software } from './webgl.js';

const paper = document.getElementById('paper');
const RESTLESS = 0.6, // below this nobody sees a thing move
  STILL_FRAMES = 6; // that many quiet frames in a row, and drawing stops
const SLOW = 34,
  FAST = 20; // milliseconds a frame: above SLOW the picture gets coarser while it moves, below FAST sharp again

let request = 0,
  lastTime = 0,
  frameTime = 0, // the average of the last frames, in milliseconds
  stillFrames = 0,
  isSlow = false;

export function fitWindow() {
  view.sharpness = Math.min(devicePixelRatio || 1, 2.5);
  view.scale = Math.min(innerWidth / BENCH.width, innerHeight / BENCH.height);
  view.left = (innerWidth - BENCH.width * view.scale) / 2;
  view.top = (innerHeight - BENCH.height * view.scale) / 2;
  view.width = innerWidth / view.scale;
  view.height = innerHeight / view.scale;
  paper.style.transform = `translate(${view.left}px,${view.top}px) scale(${view.scale})`;
  forgetPictures();
  drawHands();
  animate();
}

function setCoarseness(factor) {
  const width = Math.round(innerWidth * view.sharpness * factor),
    height = Math.round(innerHeight * view.sharpness * factor);
  if (canvas.width === width && canvas.height === height) return;
  canvas.width = width;
  canvas.height = height;
}

/* Starts drawing, if it had stopped. */
export function wake() {
  stillFrames = 0;
  if (request) return;
  lastTime = performance.now();
  request = requestAnimationFrame(drawFrame);
}

/* Takes the bench on by some seconds, in small steps. Without animation it goes straight to the end. */
function moveOn(seconds) {
  if (calm.matches) {
    for (let i = 0; i < 400 && simulate(1 / 120) >= 0.2; i++);
    return 0;
  }
  const steps = Math.max(1, Math.ceil(seconds * 120));
  let restless = 0;
  for (let i = 0; i < steps; i++) restless = simulate(seconds / steps);
  return restless + trailHeldPart();
}
/* A carried part hangs a little behind the mouse. */
function trailHeldPart() {
  const { held } = bench;
  if (held?.kind !== 'part') return 0;
  held.shownX += (held.x - held.shownX) * 0.3;
  held.shownY += (held.y - held.shownY) * 0.3;
  return Math.abs(held.x - held.shownX) + Math.abs(held.y - held.shownY);
}

function drawFrame(now) {
  const passed = now - lastTime;
  if (passed > 5) frameTime = frameTime * 0.8 + passed * 0.2;
  lastTime = now;
  const restless = moveOn(Math.min(0.3, Math.max(0.001, passed / 1000)));
  stillFrames = restless < RESTLESS ? stillFrames + 1 : 0;
  const isDone = stillFrames > STILL_FRAMES;

  isSlow = isSlow ? frameTime >= FAST : frameTime > SLOW;
  setCoarseness(isDone || (!isSlow && !software) ? 1 : software ? 0.36 : 0.62);
  drawBench();
  paint(isSlow && !isDone);
  request = isDone ? 0 : requestAnimationFrame(drawFrame);
  if (isDone) frameTime = Math.min(frameTime, 30); // a pause says nothing about how fast this PC is
}
addEventListener('resize', fitWindow);
