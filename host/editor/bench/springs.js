/* Everything on the bench chases its place on springs, so it moves as if it had weight. */

/* A thing with a place, a turn and a size, and the speed of each: v.x is how fast x changes. */
export const body = (start) => ({
  ...{ x: 0, y: 0, z: 0, rx: 0, ry: 0, rz: 0, size: 1 },
  ...start,
  v: { x: 0, y: 0, z: 0, rx: 0, ry: 0, rz: 0, size: 0 },
});

/* Moves one value towards its goal for `seconds`. Gives how restless it still is; near 0 means it has arrived. */
export function chase(thing, name, goal, stiffness, damping, seconds) {
  thing.v[name] += ((goal - thing[name]) * stiffness - thing.v[name] * damping) * seconds;
  thing[name] += thing.v[name] * seconds;
  return Math.abs(goal - thing[name]) + Math.abs(thing.v[name]) * 0.02;
}

export const clamp = (value, low, high) => Math.max(low, Math.min(high, value));
