/* `test` with a workbench that is open and ready, and the words for using it. */
import { test as base, expect } from '@playwright/test';
import { ADDRESS, PretendPc, fewKeys } from './pretend_pc.js';

export { expect };
const DOUBLE_CLICK = 550; // milliseconds; clicks.js ignores a second click on the same spot before that

export class Bench {
  constructor(page, pc) {
    Object.assign(this, { page, pc, lastClick: 0 });
    this.line = page.locator('#line');
    this.answers = page.locator('#answers');
    this.tools = page.locator('#tools');
    this.name = page.locator('#tools .name');
    this.pages = page.locator('#pages .strip button');
    this.said = page.locator('#said');
    this.hint = page.locator('#tag'); // says what the keyboard does here
    this.focused = page.locator('*:focus');
  }

  /* The invisible buttons of what lies on the bench. A place is counted from 0; a part is named like 'sound Mute'. */
  thing = (id) => this.page.locator(`#hands [data-id="${id}"]`);
  place = (index) => this.thing(`place-${index}`);
  part = (name) => this.thing(`part-tray ${name}`);
  tool = (text) => this.tools.getByRole('button', { name: text });

  /* A click by a screen reader. */
  choose = (thing) => thing.evaluate((button) => button.click());

  async middleOf(thing) {
    const { x, y, width, height } = await thing.boundingBox();
    return [x + width / 2, y + height / 2];
  }

  /* Presses the mouse button on something, long enough after the last time not to be a double click. */
  async pressMouse(thing) {
    await this.page.waitForTimeout(Math.max(0, this.lastClick + DOUBLE_CLICK - Date.now()));
    await this.page.mouse.move(...(await this.middleOf(thing)));
    await this.page.mouse.down();
    this.lastClick = Date.now();
  }

  async click(thing) {
    await this.pressMouse(thing);
    await this.page.mouse.up();
  }

  async doubleClick(thing) {
    await this.click(thing);
    await this.page.mouse.down({ clickCount: 2 });
    await this.page.mouse.up({ clickCount: 2 });
    this.lastClick = Date.now();
  }

  async press(...keys) {
    for (const key of keys) await this.page.keyboard.press(key);
  }

  /* Turns a key over, so that its tools are there. */
  async turn(index) {
    await this.choose(this.place(index));
    await expect(this.tool('Try it')).toBeVisible();
  }

  async rename(name) {
    await this.name.fill(name);
    await this.press('Enter');
  }
}

export const test = base.extend({
  keys: [fewKeys, { option: true }],
  bench: async ({ page, keys }, use) => {
    const errors = [],
      pc = new PretendPc(keys);
    page.on('pageerror', (error) => errors.push(String(error)));
    page.on('console', (message) => message.type() === 'error' && errors.push(message.text()));
    await pc.connect(page);
    await page.goto(ADDRESS);
    const bench = Object.assign(new Bench(page, pc), { errors });
    await expect(bench.place(0)).toBeAttached();
    await use(bench);
    expect(errors, 'errors on the page').toEqual([]);
  },
});
