import { expect, test } from './bench.js';
import { FIRST_EMPTY } from './pretend_pc.js';

const LAST = FIRST_EMPTY - 1; // the last key of the first page: Edge

const isAt = (bench, id) => expect(bench.focused).toHaveAttribute('data-id', id);
/* To the last key, which is in the second row. */
async function goToLast(bench) {
  await bench.press('ArrowRight', 'ArrowRight', 'ArrowDown');
  await isAt(bench, `place-${LAST}`);
}

test('arrows go from place to place', async ({ bench }) => {
  await bench.press('ArrowRight');
  await isAt(bench, 'place-0');
  await bench.press('ArrowRight', 'ArrowDown');
  await isAt(bench, `place-${LAST}`);
  await expect(bench.hint).toContainText('Enter turn over');
});

test('space picks a key up and puts it down', async ({ bench }) => {
  await goToLast(bench);
  await bench.press(' ');
  await expect(bench.hint).toContainText('Arrows move');
  await bench.press('ArrowLeft', ' ');
  await expect(bench.place(LAST - 1)).toHaveText(/^Edge/);
  await expect(bench.place(LAST)).toHaveText(/^Steam/);
  await isAt(bench, `place-${LAST - 1}`);

  await bench.press('Control+z');
  await expect(bench.place(LAST)).toHaveText(/^Edge/);
  await bench.press('Control+y');
  await expect(bench.place(LAST)).toHaveText(/^Steam/);

  await bench.press(' ', 'ArrowLeft', 'Escape');
  await expect(bench.place(LAST - 1)).toHaveText(/^Edge/);
  await isAt(bench, `place-${LAST - 1}`);
});

test('Move works with the keyboard', async ({ bench }) => {
  await goToLast(bench);
  await bench.press('Enter');
  await bench.tool('Move').focus();
  await bench.press('Enter');
  await isAt(bench, `place-${LAST}`);
  await expect(bench.hint).toContainText('Enter move it here');
  await bench.press('ArrowRight', 'Enter');
  await expect(bench.place(LAST + 1)).toHaveText(/^Edge/);
  await expect(bench.place(LAST)).toHaveText(/^Empty place/);
});

test('the arrows start at the key that was clicked', async ({ bench }) => {
  await bench.click(bench.place(LAST));
  await bench.click(bench.tool('Move'));
  await expect(bench.tools).toContainText('Where should Edge go?');
  await bench.press('ArrowLeft', 'Enter');
  await expect(bench.place(LAST - 1)).toHaveText(/^Edge/);
  await expect(bench.place(LAST)).toHaveText(/^Steam/);
});

test('enter turns a key over, and a part changes it', async ({ bench }) => {
  await goToLast(bench);
  await bench.press('Enter');
  await isAt(bench, /^part-/);
  await expect(bench.tool('Try it')).toBeVisible();
  await bench.press('Escape');
  await isAt(bench, `place-${LAST}`);
  await expect(bench.tool('Try it')).toBeHidden();

  await bench.press('Enter');
  await isAt(bench, /^part-/);
  await bench.press('Enter');
  await expect(bench.place(LAST)).not.toHaveText(/^Edge/);
  await isAt(bench, `place-${LAST}`);
});

test('delete takes a key off, and enter fills the empty place', async ({ bench }) => {
  await goToLast(bench);
  await bench.press('Delete');
  await expect(bench.place(LAST)).toHaveText(/^Empty place/);
  await bench.press('Enter');
  await isAt(bench, /^part-/);
  await bench.press('Enter');
  await expect(bench.place(LAST)).not.toHaveText(/^Empty place/);
});

test('typing finds a program', async ({ bench }) => {
  await bench.press('ArrowRight');
  await bench.page.keyboard.type('blend');
  await expect(bench.line).toHaveValue('blend');
  await bench.press('Enter');
  await expect(bench.said).toContainText('Blender is on your panel');
  await expect(bench.place(FIRST_EMPTY)).toHaveText(/^Blender/);
});

test('typing finds an action', async ({ bench }) => {
  await bench.line.fill('lock my PC');
  await expect(bench.answers).toContainText('Add Lock PC');
  await bench.press('Enter');
  await expect(bench.place(FIRST_EMPTY)).toHaveText(/^Lock PC/);
});

for (const [pressed, label] of [
  ['Control+Shift+M', 'Ctrl+Shift+M'],
  ['Control+Escape', 'Ctrl+Esc'],
  ['Shift+Tab', 'Shift+Tab'],
]) {
  test(`${label} can be recorded`, async ({ bench }) => {
    await bench.click(bench.tool('Use a shortcut'));
    await bench.press(pressed);
    await expect(bench.said).toContainText(`${label} is on`);
  });
}

test('escape stops recording', async ({ bench }) => {
  await bench.click(bench.tool('Use a shortcut'));
  await bench.press('Escape');
  await expect(bench.tool('Use a shortcut')).toBeVisible();
});
