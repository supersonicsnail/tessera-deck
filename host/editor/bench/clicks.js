/* Tells the second click of a double click from two clicks. The first may have changed what lies under the mouse, so
   the second would press something nobody meant to press. */
const DOUBLE_CLICK_MS = 500,
  SAME_PLACE = 8;
let last = { x: 0, y: 0, time: -Infinity },
  isSecond = false;

addEventListener(
  'pointerdown',
  ({ clientX: x, clientY: y, timeStamp: time }) => {
    isSecond = time - last.time < DOUBLE_CLICK_MS && Math.hypot(x - last.x, y - last.y) < SAME_PLACE;
    last = { x, y, time };
  },
  true,
);

export const isSecondClick = () => isSecond;
