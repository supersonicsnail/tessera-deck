// Screenshots of the editor for design review: node shots.mjs <out_dir> [WxH ...]. Starts the editor on a copy of
// the default profiles, opens it at each window size and saves <out>/editor-<W>x<H>.png plus a few dialogs.
import {spawn} from 'node:child_process';
import {copyFileSync, mkdirSync, mkdtempSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';
import {chromium} from 'playwright';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '../..');
const out = process.argv[2];
if (!out) { console.error('usage: node shots.mjs <out_dir> [WxH ...]'); process.exit(2); }
mkdirSync(out, {recursive: true});
const sizes = (process.argv.slice(3).length ? process.argv.slice(3) : ['1366x768', '1920x1080']).map(s => s.split('x').map(Number));
const profiles = join(mkdtempSync(join(tmpdir(), 'tessera-shots-')), 'profiles.json');
copyFileSync(join(root, process.env.PROFILES || 'host/profiles.default.json'), profiles);
const port = process.env.EDITOR_PORT || '8766';
const editor = spawn(process.env.PYTHON || 'python', ['host/tessera_app.py', '--no-browser', '--profiles', profiles, '--port', port], {cwd: root});
editor.stderr.pipe(process.stderr);
const address = await new Promise((done, fail) => {
  let seen = '';
  const timer = setTimeout(() => fail(new Error('editor did not start:\n' + seen)), 60000);
  editor.stdout.on('data', chunk => { seen += chunk; const m = /^Open (http\S+)/m.exec(seen); if (m) { clearTimeout(timer); done(m[1]); } });
  editor.on('exit', code => fail(new Error(`editor stopped (${code}):\n${seen}`)));
});
const browser = await chromium.launch();
try {
  for (const [width, height] of sizes) {
    const page = await (await browser.newContext({viewport: {width, height}, bypassCSP: true})).newPage();
    await page.goto(address);
    await page.waitForFunction(() => document.querySelectorAll('#deck-grid .deck-key').length > 0, null, {timeout: 20000});
    await page.waitForTimeout(800);
    await page.screenshot({path: join(out, `editor-${width}x${height}.png`)});
    await page.locator('#deck-grid .deck-key:not(.empty)').first().click({timeout: 3000}).catch(e => console.log('no key click', e.message.split('\n')[0]));
    await page.waitForTimeout(400);
    await page.screenshot({path: join(out, `editor-${width}x${height}-key.png`)});
    const extra = [['#app-settings', 'settings'], ['#more-toggle', 'more']];
    for (const [sel, name] of extra) {
      if (await page.locator(sel).count()) { await page.click(sel); await page.waitForTimeout(400);
        await page.screenshot({path: join(out, `editor-${width}x${height}-${name}.png`)}); await page.keyboard.press('Escape'); }
    }
  }
} finally { await browser.close(); editor.kill(); }
