// The Workbench from the real host, as the last part of smoke.mjs: it opens, and what is done on it reaches the file and is
// still there after opening it again. How it is used is tested in tests/bench_smoke, with a pretend PC.
import {readFileSync} from 'node:fs';

export async function checkBench(page, address, profiles, check) {
  const saved = () => { const all = JSON.parse(readFileSync(profiles, 'utf8')); return all.profiles[all.default_profile].pages; };
  const reaches = async (what, message) => {
    for (let tries = 0; tries < 50 && !what(); tries++) await page.waitForTimeout(100);
    check(what(), message);
  };
  const thing = id => page.locator(`#hands [data-id="${id}"]`);
  const choose = target => target.evaluate(button => button.click());
  const open = async () => {
    await page.goto(new URL('/bench/', address).href);
    await thing('place-0').waitFor({state: 'attached', timeout: 20000});
  };
  await open();
  const mic = page.locator('#hands button', {hasText: /^Mic\b/}).first();
  await mic.waitFor({state: 'attached', timeout: 20000});
  check(true, 'Workbench: shows the keys');
  await choose(mic);
  await page.fill('#tools .name', 'Smoke test mic');
  await page.keyboard.press('Enter');
  await page.locator('#said', {hasText: 'Renamed'}).waitFor({state: 'attached', timeout: 5000});
  await reaches(() => JSON.stringify(saved()).includes('Smoke test mic'), 'Workbench: a new name reaches the file');

  // A key is taken off, and a part from the tray goes in its place. The page is full after the checks before this one.
  const [first] = Object.keys(saved());
  const key = id => saved()[first].find(item => item.id === id);
  const place = await page.locator('#hands button', {hasText: /^Calculator, row/}).getAttribute('data-id');
  const id = Number(place.slice('place-'.length)) + 1;
  const takeOff = async message => {
    await choose(thing(place));
    await page.locator('#tools').getByRole('button', {name: 'Take off'}).click();
    await reaches(() => !key(id), message);
  };
  check(key(id)?.label === 'Calculator', 'Workbench: a key is where the file says');
  await takeOff('Workbench: a key that is taken off leaves the file');
  await page.locator(`#hands [data-id="${place}"]`, {hasText: /^Empty place/}).waitFor({state: 'attached', timeout: 5000});
  await choose(thing(place));
  await choose(thing('part-tray sound Mute'));
  await reaches(() => key(id)?.label === 'Mute sound', 'Workbench: a part becomes a key in the file');
  check(key(id)?.actions?.[0]?.type === 'audio', 'Workbench: the new key does what the part says');

  await open();
  check(/^Mute/.test(await thing(place).innerText()), 'Workbench: the new key is there after opening it again');
  check(await page.locator('#hands button', {hasText: /^Smoke test mic/}).count() > 0, 'Workbench: so is the new name');
  await takeOff('Workbench: the new key can be taken off too');
}
