/* Closing the window right after a change. flushBeforeClose is what the Tessera window asks the page first. */
import { expect, test } from './bench.js';

const close = (bench) => bench.page.evaluate(() => flushBeforeClose());

test('changes that are still being saved are waited for', async ({ bench }) => {
  bench.pc.delays.config = 400;
  await bench.choose(bench.part('sound Mute'));
  await bench.choose(bench.part('sound Louder'));
  await bench.turn(0);
  await bench.name.fill('My files'); // not even Enter
  expect(await close(bench)).toBe(false);
  const labels = Object.values(bench.pc.saved('main')).map(({ label }) => label);
  expect(labels).toEqual(expect.arrayContaining(['My files', 'Mute sound']));
  expect(labels).toHaveLength(11);
});

test('a save that failed is tried again, and reported when it fails again', async ({ bench }) => {
  const save = bench.pc.save;
  bench.pc.save = () => ({ status: 409, error: 'The keys were changed elsewhere' });
  await bench.choose(bench.part('sound Mute'));
  expect(await close(bench)).toBe(true);
  bench.pc.save = save;
  expect(await close(bench)).toBe(false);
  expect(Object.values(bench.pc.saved('main'))).toHaveLength(10);
  bench.errors.length = 0; // the browser logs every refused save
});

test('a browser tab only asks while something is not saved', async ({ bench }) => {
  const isHeld = () => bench.page.evaluate(() => !dispatchEvent(new Event('beforeunload', { cancelable: true })));
  expect(await isHeld()).toBe(false);
  bench.pc.delays.config = 400;
  await bench.choose(bench.part('sound Mute'));
  expect(await isHeld()).toBe(true);
  await expect.poll(isHeld).toBe(false);
});
