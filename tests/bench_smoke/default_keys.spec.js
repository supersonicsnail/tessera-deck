/* The keys that everybody starts with. Some are toggles, whose steps are in their states. */
import { expect, test } from './bench.js';
import { defaultKeys } from './pretend_pc.js';

test.use({ keys: defaultKeys });

const { pages } = defaultKeys.profiles[defaultKeys.default_profile];

Object.values(pages).forEach((keys, index) => {
  test(`every key of page ${index + 1} can be turned over`, async ({ bench }) => {
    await bench.choose(bench.pages.nth(index));
    for (const { id, label } of keys) {
      await bench.turn(id - 1);
      await expect(bench.name).toHaveValue(label);
    }
  });
});

for (const { id, label } of pages.main.filter(({ states }) => states)) {
  test(`${label} can be tried, renamed and given a step`, async ({ bench }) => {
    const place = id - 1;
    await bench.turn(place);
    await bench.click(bench.tool('Try it'));
    await expect(bench.said).toHaveText(`${label} done`);
    expect(bench.pc.tried[0].states).toHaveLength(2);

    await bench.click(bench.tool('Also do'));
    await bench.choose(bench.part('pc Lock PC'));
    await expect(bench.said).toContainText('Then: ');
    await expect.poll(() => bench.pc.saved('main')[place].states.map(({ actions }) => actions.length)).toEqual([2, 2]);
    await bench.click(bench.tool('Remove last step'));
    await expect.poll(() => bench.pc.saved('main')[place].states.map(({ actions }) => actions.length)).toEqual([1, 1]);

    await bench.rename('Mine');
    await expect(bench.said).toContainText('always shows this name');
    await expect(bench.place(place)).toHaveText(/^Mine/);
  });
}
