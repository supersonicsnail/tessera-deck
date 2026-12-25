/* Double clicks, slow answers, and changes while a button is down. With the animation, as most people have it. */
import { expect, test } from './bench.js';
import { FIRST_EMPTY } from './pretend_pc.js';

test.use({ contextOptions: { reducedMotion: 'no-preference' } });

test('a double click on a part adds one step', async ({ bench }) => {
  await bench.turn(1);
  await bench.click(bench.tool('Also do'));
  await bench.doubleClick(bench.part('sound Mute'));
  await bench.click(bench.tool('Remove last step'));
  await expect(bench.tool('Remove last step')).toBeHidden();
  await expect(bench.place(1)).toHaveText(/^Terminal/);
});

test('a double click on Try it does not run a key that has to be held', async ({ bench }) => {
  await bench.turn(0);
  await bench.click(bench.tool('Also do'));
  await bench.choose(bench.part('pc Sleep'));
  await bench.doubleClick(bench.tool('Try it'));
  await expect(bench.tools).toContainText('Run Files on this PC now?');
  expect(bench.pc.tried).toEqual([]);
});

test('a slow file does not take the key that was clicked meanwhile', async ({ bench }) => {
  bench.pc.delays['command/pick-to-open'] = 500;
  await bench.turn(0);
  await bench.click(bench.tool('Also do'));
  await bench.click(bench.tool('Choose a program or file'));
  await bench.choose(bench.place(1));
  await expect(bench.said).toContainText('Science project');
  await expect(bench.place(0)).toHaveText(/^Files/);
  await expect(bench.place(1)).toHaveText(/^Terminal/);
});

test('the newest choice stays when an older one takes long', async ({ bench }) => {
  bench.pc.delays['command/program'] = 1500;
  await bench.turn(0);
  await bench.line.fill('blender');
  await bench.press('Enter');
  await bench.choose(bench.part('sound Mute'));
  await expect(bench.place(0)).toHaveText(/^Mute/);
  await expect(bench.said).toContainText('Blender was not added');
  await expect(bench.place(0)).toHaveText(/^Mute/);
});

test('a press does not count when the key changed meanwhile', async ({ bench }) => {
  await bench.turn(0);
  await bench.rename('My files');
  await expect(bench.place(0)).toHaveText(/^My files/);
  await bench.pressMouse(bench.tool('Try it'));
  await bench.page.evaluate(() => document.activeElement.blur());
  await bench.press('Control+z');
  await expect(bench.place(0)).toHaveText(/^Files/);
  await bench.page.mouse.up();
  await bench.turn(0);
  await bench.click(bench.tool('Try it'));
  await expect(bench.said).toHaveText('Files done');
  expect(bench.pc.tried.map(({ label }) => label)).toEqual(['Files']);
});

test('two quick clicks take off one key', async ({ bench }) => {
  await bench.turn(3);
  await bench.doubleClick(bench.tool('Take off'));
  await expect(bench.place(3)).toHaveText(/^Empty place/);
  await expect.poll(() => Object.keys(bench.pc.saved('main')).length).toBe(FIRST_EMPTY - 1);
});

test('a lost connection does not interrupt naming', async ({ bench }) => {
  await bench.turn(1);
  await bench.name.fill('My shell');
  bench.pc.device = { connected: false };
  for (let i = 0; i < 2; i++) await bench.page.waitForResponse('**/api/status'); // the first may have left before
  await expect(bench.name).toBeFocused();
  await expect(bench.name).toHaveValue('My shell');
  await bench.press('Enter');
  await expect(bench.place(1)).toHaveText(/^My shell/);
});
