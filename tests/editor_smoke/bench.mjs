// The Workbench from the real host, as the last part of smoke.mjs: it opens, and its changes reach the file.
// How it is used is tested in tests/bench_smoke.
import {readFileSync} from 'node:fs';

export async function checkBench(page, address, profiles, check) {
  const isSaved = () => readFileSync(profiles, 'utf8').includes('Smoke test mic');
  await page.goto(new URL('/bench/', address).href);
  const mic = page.locator('#hands button', {hasText: /^Mic\b/}).first();
  await mic.waitFor({state: 'attached', timeout: 20000});
  check(true, 'Workbench: shows the keys');
  await mic.evaluate(button => button.click());
  await page.fill('#tools .name', 'Smoke test mic');
  await page.keyboard.press('Enter');
  await page.locator('#said', {hasText: 'Renamed'}).waitFor({state: 'attached', timeout: 5000});
  for (let tries = 0; tries < 50 && !isSaved(); tries++) await page.waitForTimeout(100);
  check(isSaved(), 'Workbench: a new name reaches the file');
}
