import { expect, test } from './bench.js';

test('a key can be renamed, tried and taken off', async ({ bench }) => {
  await bench.turn(2);
  await bench.rename('My browser');
  await expect(bench.place(2)).toHaveText(/^My browser/);
  await bench.click(bench.tool('Try it'));
  await expect(bench.said).toHaveText('My browser done');
  await bench.click(bench.tool('Take off'));
  await expect(bench.place(2)).toHaveText(/^Empty place/);
});

test('an empty name is not taken', async ({ bench }) => {
  await bench.turn(2);
  await bench.rename('');
  await expect(bench.name).toHaveValue('Chrome');
});

test('a name that was typed is saved by the click on a button', async ({ bench }) => {
  await bench.turn(2);
  await bench.name.fill('Web');
  await bench.click(bench.tool('When held'));
  await expect(bench.tools).toContainText('What should holding Web do');
});

test('a key can do something else when it is held', async ({ bench }) => {
  await bench.turn(2);
  await bench.click(bench.tool('When held'));
  await bench.choose(bench.part('show Clock'));
  await expect(bench.said).toContainText('only shows something');
  await bench.click(bench.tool('Cancel'));
  await bench.click(bench.tool('When held'));
  await bench.line.fill('mute');
  await expect(bench.answers).toContainText('When held:');
  await bench.press('Enter');
  await expect(bench.tools).toContainText('When held: ');
  await bench.click(bench.tool('Stop hold'));
  await expect(bench.tool('When held')).toBeVisible();
  await expect(bench.place(2)).toHaveText(/^Chrome/);
});

test('sleep as a step makes a key that has to be held', async ({ bench }) => {
  await bench.turn(0);
  await bench.click(bench.tool('Also do'));
  await bench.choose(bench.part('pc Sleep'));
  await expect(bench.said).toContainText('has to be held to run');
  await expect(bench.tools).toContainText('Hold this key');

  await bench.click(bench.tool('Try it'));
  await expect(bench.tools).toContainText('Run Files on this PC now?');
  await bench.click(bench.tool('Cancel'));
  await expect(bench.tool('Also do')).toBeVisible();
  expect(bench.pc.tried).toEqual([]);
  await bench.click(bench.tool('Try it'));
  await bench.click(bench.tool('Run it now'));
  await expect(bench.said).toHaveText('Files done');

  await bench.click(bench.tool('Remove last step'));
  await bench.click(bench.tool('Run with a tap'));
  await expect(bench.tool('When held')).toBeVisible();
});

test('a long list of steps stays off the tray', async ({ bench }) => {
  await bench.turn(0);
  for (const part of ['sound Mute', 'music Next', 'pc Lock PC', 'pc Sleep']) {
    await bench.click(bench.tool('Also do'));
    await bench.choose(bench.part(part));
    await expect(bench.tool('Also do')).toBeVisible();
  }
  await bench.click(bench.tool('Try it'));
  await expect(bench.tool('Run it now')).toBeVisible();
  const bottoms = await bench.tools
    .locator('> *')
    .evaluateAll((all) => all.map((box) => box.getBoundingClientRect().bottom));
  expect(Math.max(...bottoms)).toBeLessThanOrEqual(612);
});

test('a key in the bottom row is on every page', async ({ bench }) => {
  await bench.turn(21);
  await bench.click(bench.tool('Take off'));
  await expect(bench.place(21)).toHaveText(/^Empty place/);
  await bench.choose(bench.place(21));
  await bench.choose(bench.part('sound Mute'));
  await expect(bench.said).toContainText('on every page');
  await bench.click(bench.pages.nth(1));
  await expect(bench.place(21)).toHaveText(/^Mute/);
});

test('the line says which key it replaces', async ({ bench }) => {
  await bench.turn(21);
  await bench.line.fill('ctrl+shift+k');
  await expect(bench.answers).toContainText('Replace Home on every page with Ctrl+Shift+K');
  await expect(bench.answers).toContainText('Replace Home on every page: open a file');
  await bench.press('Enter');
  await expect(bench.place(21)).toHaveText(/^Ctrl\+Shift\+K/);
  await expect(bench.tool('Try it')).toBeHidden(); // it went back by itself

  await bench.choose(bench.part('sound Mute'));
  await expect(bench.said).toContainText('Mute sound is on your panel');
  await expect(bench.place(21)).toHaveText(/^Ctrl\+Shift\+K/);
});
