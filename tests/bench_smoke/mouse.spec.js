import { Bench, expect, test } from './bench.js';
import { FIRST_EMPTY } from './pretend_pc.js';

test('one click on a part puts it in the next empty place, and undo takes it off', async ({ bench }) => {
  await bench.click(bench.part('sound Mute'));
  await expect(bench.place(FIRST_EMPTY)).toHaveText(/^Mute/);
  await expect.poll(() => bench.pc.saved('main')[FIRST_EMPTY]?.label).toBe('Mute sound');
  await bench.click(bench.thing('undo'));
  await expect(bench.place(FIRST_EMPTY)).toHaveText(/^Empty place/);
  await expect.poll(() => bench.pc.saved('main')[FIRST_EMPTY]).toBe(undefined);
});

test('a part goes into the empty place that was clicked', async ({ bench }) => {
  await bench.click(bench.place(15));
  await bench.click(bench.part('sound Mute'));
  await expect(bench.place(15)).toHaveText(/^Mute/);
  await expect(bench.place(FIRST_EMPTY)).toHaveText(/^Empty place/);
});

test('a key dragged onto another swaps with it', async ({ bench }) => {
  const { mouse } = bench.page;
  await bench.pressMouse(bench.place(0));
  await mouse.move(...(await bench.middleOf(bench.place(1))), { steps: 8 });
  await mouse.up();
  await expect(bench.place(0)).toHaveText(/^Terminal/);
  await expect(bench.place(1)).toHaveText(/^Files/);
});

test('a key can be moved with clicks alone', async ({ bench }) => {
  await bench.click(bench.place(0));
  await bench.click(bench.tool('Move'));
  await expect(bench.tools).toContainText('Where should Files go?');
  await bench.click(bench.place(15));
  await expect(bench.place(15)).toHaveText(/^Files/);
  await expect(bench.place(0)).toHaveText(/^Empty place/);
  await expect(bench.name).toBeHidden();
  await expect.poll(() => bench.pc.saved('main')[15]?.label).toBe('Files');

  await bench.click(bench.place(15));
  await bench.click(bench.tool('Move'));
  await bench.click(bench.place(1)); // Terminal is there
  await expect(bench.place(1)).toHaveText(/^Files/);
  await expect(bench.place(15)).toHaveText(/^Terminal/);
});

test('a part still replaces the key that was about to move', async ({ bench }) => {
  await bench.click(bench.place(0));
  await bench.click(bench.tool('Move'));
  await bench.click(bench.part('sound Mute'));
  await expect(bench.place(0)).toHaveText(/^Mute/);
});

test('the place stays chosen when a part does not fit there', async ({ bench }) => {
  await bench.click(bench.place(13)); // the last of its row
  await bench.line.fill('clock');
  await bench.press('Enter');
  await expect(bench.page.locator('#message')).toHaveClass(/problem/);
  await bench.click(bench.part('sound Mute'));
  await expect(bench.place(13)).toHaveText(/^Mute/);
  await expect(bench.place(FIRST_EMPTY)).toHaveText(/^Empty place/);
});

test('a part changes the key that is turned over', async ({ bench }) => {
  await bench.click(bench.place(2));
  await expect(bench.name).toHaveValue('Chrome');
  await bench.click(bench.part('sound Mute'));
  await expect(bench.place(2)).toHaveText(/^Mute/);
  await expect(bench.place(FIRST_EMPTY)).toHaveText(/^Empty place/);
});

test('a screen of the panel can be hidden', async ({ bench }) => {
  await bench.click(bench.thing('screen-mixer'));
  await expect(bench.said).toHaveText('Mixer is hidden');
});

/* What sticks out of the window, or has its text cut off. */
const cutOff = (page) =>
  page.evaluate(() => {
    const boxes = '#hands button:not([data-id="aerial"]), #line, #tools, #tools button, #tools .name, #pages button'; // the aerial leaves the picture on purpose
    const { scrollWidth, scrollHeight } = document.documentElement,
      isVisible = (box) => box.checkVisibility({ visibilityProperty: true }) && box.getBoundingClientRect().width > 0;
    const isCut = (box) => {
      const { left, top, right, bottom } = box.getBoundingClientRect(),
        isOutside = left < -1 || top < -1 || right > innerWidth + 1 || bottom > innerHeight + 1;
      return isOutside || (box.tagName === 'BUTTON' && !box.dataset.id && box.scrollWidth > box.clientWidth + 1);
    };
    const cut = [...document.querySelectorAll(boxes)].filter((box) => isVisible(box) && isCut(box));
    return [
      ...cut.map((box) => box.dataset.id || box.id || box.textContent || box.className),
      ...(scrollWidth > innerWidth + 1 || scrollHeight > innerHeight + 1 ? ['the page scrolls'] : []),
    ];
  });

for (const [width, height] of [
  [1366, 768],
  [1536, 864],
  [1200, 700],
  [1920, 1080],
]) {
  test.describe(`${width} x ${height}`, () => {
    test.use({ viewport: { width, height } });
    test('nothing is cut off', async ({ bench }) => {
      expect(await cutOff(bench.page)).toEqual([]);
      await bench.turn(2);
      expect(await cutOff(bench.page)).toEqual([]);
    });
  });
}

test('the buttons of many pages stay clear of the connection', async ({ bench }) => {
  const add = bench.page.locator('#pages > button');
  for (const count of [5, 11, 18]) {
    while ((await bench.pages.count()) < count) await bench.choose(add);
    const row = await bench.page.locator('#pages').boundingBox(),
      strip = await bench.page.locator('#pages .strip').boundingBox(),
      now = await bench.page.locator('#pages [aria-current]').boundingBox(),
      last = await add.boundingBox();
    expect(row.x).toBeGreaterThanOrEqual(470);
    expect(last.x + last.width).toBeLessThanOrEqual(1010);
    expect(now.x).toBeGreaterThanOrEqual(strip.x - 1);
    expect(now.x + now.width).toBeLessThanOrEqual(strip.x + strip.width + 1);
  }
});

test('what one window changes stays when another one saves', async ({ bench, context }) => {
  const page = await context.newPage();
  await bench.pc.connect(page);
  await page.goto(bench.page.url());
  const other = new Bench(page, bench.pc);
  await expect(other.place(0)).toBeAttached();
  await bench.choose(bench.part('sound Mute'));
  await expect.poll(() => bench.pc.saved('main')[FIRST_EMPTY]?.label).toBe('Mute sound');
  await other.turn(0);
  await other.rename('My files');
  await expect(other.place(FIRST_EMPTY)).toHaveText(/^Mute/);
  await expect.poll(() => bench.pc.saved('main')[0].label).toBe('My files');
});
