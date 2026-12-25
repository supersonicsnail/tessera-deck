/* Mouse and touch: a click uses a thing, moving with the button down carries it. */
import { putBack } from './actions.js';
import { cancelCarry, carryTo, drop, pickUpPart, pickUpScreen, pickUpTile } from './carry.js';
import { leaveKeyboard } from './keyboard.js';
import { isOnMat } from './layout.js';
import { allowSound } from './sound.js';
import { animate, bench } from './state.js';
import { thingAt } from './things.js';
import { tileAt } from './tiles.js';
import { view } from './view.js';
import { canvas } from './webgl.js';

const DRAG_DISTANCE = 5,
  DOUBLE_CLICK_MS = 450;
let pressed = null, // {thing, x, y, isDrag} while the button is down
  last = { x: 0, y: 0, time: 0 },
  speed = [0, 0],
  lastPart = { id: '', time: 0 }; // the part that was clicked last

const pointOf = (event) => ({
  x: (event.clientX - view.left) / view.scale,
  y: (event.clientY - view.top) / view.scale,
});
const tileOf = (thing) => (thing.type === 'mat' ? bench.turned : tileAt[thing.place]);

function pickUpThing(thing, point) {
  if (thing.part) pickUpPart(thing.part, point);
  else if (thing.screen) pickUpScreen(thing.screen, point, pressed.x);
  else if (tileOf(thing)) pickUpTile(tileOf(thing), point);
}

/* The first click may have answered a question, such as what a key does next. A second one would then replace that key. */
function isDoubleClick({ part }) {
  const time = performance.now(),
    isSecond = part && part === lastPart.id && time - lastPart.time < DOUBLE_CLICK_MS;
  lastPart = { id: part, time };
  return isSecond;
}

function hoverOver(point) {
  const thing = thingAt(point.x, point.y);
  if (thing?.id !== bench.hover?.id) animate();
  bench.hover = thing;
}
function showCursor() {
  const { held, hover } = bench,
    canBeCarried = hover && (hover.part || hover.screen || tileAt[hover.place]);
  canvas.style.cursor = held ? 'grabbing' : canBeCarried ? 'grab' : hover ? 'pointer' : 'default';
}

canvas.addEventListener('pointerdown', (event) => {
  if (event.button) return;
  allowSound();
  leaveKeyboard();
  const { x, y } = pointOf(event),
    thing = thingAt(x, y);
  pressed = { thing, x, y, isDrag: false };
  if (!thing && (bench.turned || bench.asking) && !isOnMat(x, y)) putBack();
  canvas.setPointerCapture(event.pointerId);
});

canvas.addEventListener('pointermove', (event) => {
  const point = pointOf(event),
    time = performance.now(),
    passed = Math.max(1, time - last.time);
  speed = [speed[0] * 0.6 + ((point.x - last.x) / passed) * 400, speed[1] * 0.6 + ((point.y - last.y) / passed) * 400];
  last = { ...point, time };
  if (event.movementX || event.movementY || pressed) leaveKeyboard(); // the browser also sends moves for a mouse that lies still
  if (pressed?.thing && !pressed.isDrag && Math.hypot(point.x - pressed.x, point.y - pressed.y) > DRAG_DISTANCE) {
    pressed.isDrag = true;
    pickUpThing(pressed.thing, point);
  }
  if (bench.held) {
    carryTo(point);
    animate();
  } else hoverOver(point);
  showCursor();
});

canvas.addEventListener('pointerup', () => {
  if (!pressed) return;
  const { thing, isDrag } = pressed,
    isMoving = performance.now() - last.time < 60;
  pressed = null;
  if (bench.held) drop(...(isMoving ? speed : []));
  else if (thing && !isDrag && !isDoubleClick(thing)) thing.use();
  hoverOver(last);
  showCursor();
});
canvas.addEventListener('pointercancel', () => {
  pressed = null;
  cancelCarry();
});
canvas.addEventListener('pointerleave', () => {
  if (pressed) return;
  bench.hover = null;
  animate();
});
