// Editor smoke test in a real browser: the deck renders, dialogs open and close and give the focus back,
// the tab lists answer the arrow keys, and axe finds no serious problems. CI only (editor-smoke.yml).
import {spawn} from 'node:child_process';
import {copyFileSync, mkdtempSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';
import {chromium} from 'playwright';
import * as axe from '@axe-core/playwright';
import {checkBench} from './bench.mjs';

const AxeBuilder = axe.AxeBuilder || axe.default?.default || axe.default;  // named or default export, CJS or ESM

const root = resolve(dirname(fileURLToPath(import.meta.url)), '../..');
const profiles = join(mkdtempSync(join(tmpdir(), 'tessera-smoke-')), 'profiles.json');
copyFileSync(join(root, 'host/profiles.default.json'), profiles);  // the editor saves backups beside it: not in the repo
const port = process.env.EDITOR_PORT || '8765';
const editor = spawn(process.env.PYTHON || 'python', ['host/tessera_app.py', '--no-browser', '--profiles', profiles, '--port', port], {cwd: root});
editor.stderr.pipe(process.stderr);

const address = await new Promise((done, fail) => {
  let seen = '';
  const timer = setTimeout(() => fail(new Error('The editor did not start within 60 s:\n' + seen)), 60000);
  editor.stdout.on('data', chunk => {
    seen += chunk;
    const found = /^Open (http\S+)/m.exec(seen);
    if (found) { clearTimeout(timer); done(found[1]); }
  });
  editor.on('exit', code => fail(new Error(`The editor stopped (exit ${code}):\n${seen}`)));
});

const problems = [];
const check = (ok, message) => { if (!ok) problems.push(message); console.log(`${ok ? 'ok  ' : 'FAIL'} ${message}`); };
const browser = await chromium.launch({args: ['--enable-unsafe-swiftshader']});  // the Workbench needs WebGL, and CI has no graphics card
try {
  // The editor's CSP forbids eval; Playwright's waitForFunction and axe need it, so the test context bypasses it.
  // axe needs a page from an explicit context, not browser.newPage().
  const context = await browser.newContext({viewport: {width: 1450, height: 900}, bypassCSP: true});
  const page = await context.newPage();
  page.on('pageerror', error => check(false, `no script error (${error.message})`));
  await page.goto(address);
  // the 7 x 4 panel: 28 slots, fewer tiles where a wide key covers more than one; a 6 x 3 deck has 18 at most
  await page.waitForFunction(() => document.querySelectorAll('#deck-grid .deck-key').length > 18, null, {timeout: 20000});
  check(true, 'the deck renders the 7 x 4 grid');
  check(await page.locator('#deck-grid .deck-key:not(.empty)').count() > 0, 'the default profile has keys on the deck');

  // The default profile shares Home and keeps conflicting legacy keys on their own pages.
  const home = page.locator('#deck-grid [data-slot="28"]');
  const clock = page.locator('#deck-grid [data-slot="22"]');
  // Chromium rounds border widths at the editor's responsive zoom levels.
  const bottomBorder = tile => tile.evaluate(el => {
    const style = getComputedStyle(el);
    return parseFloat(style.borderBottomWidth) >= 3 && style.borderBottomColor;
  });
  check(await bottomBorder(home) === 'rgb(117, 185, 238)', 'shared Home has a blue bottom edge');
  check(await bottomBorder(clock) === 'rgb(255, 183, 77)', 'conflicting Clock has an amber bottom edge');
  const pin = await home.locator('.pin-badge').boundingBox();
  const hold = await home.locator('.gesture-mark.ring').boundingBox();
  check(pin && hold && hold.x + hold.width < pin.x, 'Home hold ring clears the pin badge');

  const focused = () => page.evaluate(() => document.activeElement?.id || document.activeElement?.textContent?.trim() || '');
  async function dialogRoundTrip(name, open, dialog, close, opener) {
    await open();
    await page.locator(`${dialog}[open]`).waitFor({timeout: 5000});
    await close();
    await page.locator(`${dialog}:not([open])`).waitFor({state: 'attached', timeout: 5000});
    await page.waitForFunction(id => document.activeElement?.id === id, opener, {timeout: 2000}).catch(() => {});
    check(await focused() === opener, `${name}: opens, closes and gives the focus back to #${opener} (focus is on “${await focused()}”)`);
  }
  await dialogRoundTrip('Keyboard shortcuts', () => page.click('#shortcuts-bar'), '#shortcuts-dialog', () => page.keyboard.press('Escape'), 'shortcuts-bar');
  await dialogRoundTrip('Program settings', () => page.click('#app-settings'), '#form-dialog', () => page.click('#form-dialog [value=cancel]'), 'app-settings');
  await dialogRoundTrip('Page settings from the Page menu', async () => { await page.click('#page-menu-toggle'); await page.click('#page-options'); },
    '#form-dialog', () => page.keyboard.press('Escape'), 'page-menu-toggle');
  await dialogRoundTrip('Automatic actions from the More menu', async () => { await page.click('#more-toggle'); await page.click('#auto-open'); },
    '#auto-dialog', () => page.keyboard.press('Escape'), 'more-toggle');

  // The action tabs are one Tab stop; the right arrow opens and focuses the next tab.
  const tabs = page.locator('#library-tabs [role=tab]');
  check(await page.locator('#library-tabs [role=tab][tabindex="0"]').count() === 1, 'one action tab is in the Tab order');
  await page.locator('#library-tabs [role=tab][aria-selected=true]').focus();
  const before = await tabs.evaluateAll(list => list.findIndex(tab => tab.getAttribute('aria-selected') === 'true'));
  await page.keyboard.press('ArrowRight');
  const after = await tabs.evaluateAll(list => list.findIndex(tab => tab.getAttribute('aria-selected') === 'true' && tab === document.activeElement));
  check(after === (before + 1) % await tabs.count(), 'the right arrow moves to the next action tab');

  // Wi-Fi and devices: with no host running it says so instead of hanging, and nothing can be paired.
  await page.click('#panel-menu-toggle'); await page.click('#wifi-open');
  await page.locator('#wifi-dialog[open]').waitFor({timeout: 5000});
  await page.locator('#wifi-state .warn').waitFor({timeout: 8000});
  check(/not running/i.test(await page.locator('#wifi-state').innerText()), 'Wi-Fi and devices: says the host is not running');
  check(await page.locator('#wifi-pair').isDisabled(), 'Wi-Fi and devices: no pairing without a connected panel');
  check(await page.locator('#wifi-scan').isDisabled(), 'Wi-Fi and devices: no looking for networks without a connected panel');
  await page.click('#wifi-dialog summary');
  const wifiAxe = await new AxeBuilder({page}).include('#wifi-dialog').analyze();
  for (const v of wifiAxe.violations.filter(item => ['serious', 'critical'].includes(item.impact) && item.id !== 'color-contrast'))
    check(false, `axe on Wi-Fi and devices ${v.impact} ${v.id}: ${v.help}`);
  if (process.env.SMOKE_SHOTS) await page.locator('#wifi-dialog').screenshot({path: join(process.env.SMOKE_SHOTS, 'wifi-dialog.png')});
  await page.keyboard.press('Escape');
  await page.locator('#wifi-dialog:not([open])').waitFor({state: 'attached', timeout: 5000});
  check(true, 'Wi-Fi and devices: opens and closes');
  // The network picker, with a stand-in for the host's two answers.
  const reply = body => route => route.fulfill({status: 200, contentType: 'application/json', body: JSON.stringify(body)});
  await page.route('**/command/wifi', reply({paired: true, connected: true, supported: true, scan: true, link: 'usb', name: 'Desk', devices: [],
    panel: {state: 'off', ssid: '', ip: '', rssi: 0, channel: 0}}));
  await page.route('**/command/wifi-scan', reply({networks: [{ssid: 'Home', rssi: -48, locked: true, ghz5: true},
    {ssid: '<b>Guest</b>', rssi: -70, locked: false, ghz5: false}]}));
  await page.click('#panel-menu-toggle'); await page.click('#wifi-open');
  await page.click('#wifi-scan:enabled');
  await page.locator('.wifi-network').first().waitFor({timeout: 5000});
  check(await page.locator('.wifi-network').count() === 2 && await page.locator('.wifi-network b').count() === 0, 'network picker: lists names as plain text');
  check(await page.getByRole('button', {name: 'Home, signal 4 of 4, 5 GHz'}).count() === 1, 'network picker: says the signal and the band');
  const pickerAxe = await new AxeBuilder({page}).include('#wifi-dialog').analyze();
  for (const v of pickerAxe.violations.filter(item => ['serious', 'critical'].includes(item.impact) && item.id !== 'color-contrast'))
    check(false, `axe on the network picker ${v.impact} ${v.id}: ${v.help}`);
  if (process.env.SMOKE_SHOTS) await page.locator('#wifi-dialog').screenshot({path: join(process.env.SMOKE_SHOTS, 'wifi-networks.png')});
  await page.locator('.wifi-network').nth(1).click();
  check(await page.inputValue('#wifi-ssid') === '<b>Guest</b>' && await page.locator('#wifi-networks').isHidden(), 'network picker: a click fills in the name');
  check(await page.evaluate(() => document.activeElement.id) === 'wifi-password', 'network picker: the password is next');
  await page.keyboard.press('Escape');
  await page.locator('#wifi-dialog:not([open])').waitFor({state: 'attached', timeout: 5000});
  await page.unroute('**/command/wifi'); await page.unroute('**/command/wifi-scan');

  // The T3 Code page against a stand-in T3 Code: the address, the approval in a browser tab, the pasted address, the
  // sign-in and sign-out. The threads need the host, which is not running here.
  await page.click('#more-toggle'); await page.click('#discord-open');
  check(await page.getByLabel('Application ID', {exact: true}).isVisible(), 'Discord setup opens from Connect');
  check(await page.getByLabel('Client secret', {exact: true}).getAttribute('type') === 'password', 'Discord secret is masked');
  // The voice channel picker, with stand-in answers from Discord: two servers, one channel chosen, renamed and saved.
  await page.click('text=Choose a voice channel …');
  await page.getByText(/not running/i).last().waitFor({timeout: 5000});
  check(await page.getByRole('button', {name: 'Try again'}).isVisible(), 'Discord picker: says the host is not running and offers another try');
  await page.route('**/command/discord-browse', route => route.fulfill({json: route.request().postDataJSON().server === '20'
    ? {channels: [{id: '201', name: 'Lobby'}, {id: '202', name: 'A channel with a very long name'}]}
    : {servers: [{id: '10', name: 'Book club'}, {id: '20', name: 'Game night'}]}}));
  await page.getByRole('button', {name: 'Try again'}).click();
  await page.getByLabel('Server', {exact: true}).selectOption({label: 'Game night'});
  await page.getByLabel('Voice channel', {exact: true}).selectOption({label: 'A channel with a very long name'});
  check(await page.getByLabel('Name on the panel for channel 1').inputValue() === 'A channel with a very', 'Discord picker: a long name is cut for the panel');
  await page.getByLabel('Name on the panel for channel 1').fill('Raid'); await page.keyboard.press('Tab');
  const discordAxe = await new AxeBuilder({page}).include('#screens-view').analyze();
  check(discordAxe.violations.length === 0, 'Discord page: axe rules ' + discordAxe.violations.map(v => v.id).join(', '));
  if (process.env.SMOKE_SHOTS) await page.locator('#screens-view').screenshot({path: join(process.env.SMOKE_SHOTS, 'discord-picker.png')});
  let discordSaved;
  await page.route('**/command/discord-setup', route => { discordSaved = route.request().postDataJSON(); return route.fulfill({json: {client_id: '1', channels: discordSaved.channels}}); });
  await page.getByRole('button', {name: 'Save', exact: true}).click();
  await page.waitForTimeout(300);
  check(discordSaved?.channels === 'Raid 202', 'Discord picker: saves the chosen channel under its new name');
  await page.getByRole('button', {name: 'Remove', exact: true}).click();
  check(await page.getByLabel('Name on the panel for channel 1').count() === 0, 'Discord picker: a channel can be removed');
  await page.unroute('**/command/discord-browse'); await page.unroute('**/command/discord-setup');
  await page.click('.rail-item[aria-label="Keys"]');
  const t3 = spawn(process.env.PYTHON || 'python', ['tests/fake_t3_server.py'], {cwd: root});
  try {
    const t3Url = await new Promise((done, fail) => {
      let seen = ''; const timer = setTimeout(() => fail(new Error('the stand-in T3 Code did not start')), 20000);
      t3.stdout.on('data', chunk => { seen += chunk; const found = /^T3 (http\S+)/m.exec(seen); if (found) { clearTimeout(timer); done(found[1]); } });
    });
    await page.click('#more-toggle'); await page.click('#t3-open');
    await page.locator('#t3-url').waitFor({timeout: 5000});
    check(await page.locator('.rail-item.on[aria-label="T3 Code"]').count() === 1, 'T3 Code in the More menu opens the T3 screen of the rail');
    await page.fill('#t3-url', t3Url);
    await page.getByRole('button', {name: 'Save', exact: true}).click();
    const signIn = page.getByRole('button', {name: 'Sign in …'});
    await signIn.waitFor({timeout: 5000});
    await signIn.click();
    const approval = page.getByRole('link', {name: 'open the approval page'});
    await approval.waitFor({timeout: 5000});
    const pendingAxe = await new AxeBuilder({page}).include('#screens-view').analyze();
    for (const v of pendingAxe.violations.filter(item => ['serious', 'critical'].includes(item.impact)))
      check(false, `axe on the waiting sign-in ${v.impact} ${v.id}: ${v.help}`);
    const tab = await context.newPage();  // the user's browser: T3 Code approves and sends it to the editor's page
    await tab.goto(await approval.getAttribute('href'));
    const landed = await tab.locator('textarea').inputValue();
    check(landed === tab.url() && landed.includes('/t3-callback?code='), 'the approval lands on the editor’s page, which shows the address to copy');
    await tab.close();
    await page.fill('#t3-paste', landed);
    await page.getByRole('button', {name: 'Finish'}).click();
    const signedIn = await Promise.race([
      page.getByRole('button', {name: 'Sign out'}).waitFor({timeout: 8000}).then(() => true),
      page.locator('#toast:visible', {hasText: /stored safely|could not|refused|different/}).waitFor({timeout: 8000}).then(() => false)]);
    if (!signedIn && process.platform !== 'win32' && /stored safely/.test(await page.locator('#toast').textContent())) {
      // A Linux container has no keyring, so the token is not stored (never in plain text): the flow got this far
      check(true, 'pasting the address signs in up to storing the token (no keyring here)');
      throw Object.assign(new Error('no keyring'), {skip: true});
    }
    await page.getByRole('button', {name: 'Sign out'}).waitFor({timeout: 5000});
    check(/Signed in/.test(await page.locator('#t3-status').textContent()), 'pasting the address signs in');
    const t3Axe = await new AxeBuilder({page}).include('#screens-view').analyze();
    for (const v of t3Axe.violations.filter(item => ['serious', 'critical'].includes(item.impact) && item.id !== 'color-contrast'))
      check(false, `axe on the T3 page ${v.impact} ${v.id}: ${v.help}`);
    await page.getByRole('button', {name: 'Sign out'}).click();
    await page.locator('#ask-ok').click();
    await signIn.waitFor({timeout: 5000});
    check(true, 'signing out shows Sign in again');
    await page.click('.rail-item[aria-label="Keys"]');
  } catch (error) {
    if (error.skip) { await page.click('.rail-item[aria-label="Keys"]'); } else {
    const said = await page.locator('#toast:visible').textContent().catch(() => '');
    if (process.env.SMOKE_SHOTS) await page.screenshot({path: join(process.env.SMOKE_SHOTS, 't3-failed.png')});
    check(false, `the T3 Code page (${error.message.split('\n')[0]}${said ? '; the editor said: ' + said : ''})`);
    }
  } finally {
    t3.kill();
  }

  // Contrast is listed but not enforced: changing the palette is a design decision, not a smoke test.
  const {violations} = await new AxeBuilder({page}).analyze();
  for (const v of violations.filter(item => ['serious', 'critical'].includes(item.impact))) {
    const where = v.nodes.slice(0, 3).map(node => node.target.join(' ')).join(', ');
    if (v.id === 'color-contrast') console.log(`warn ${v.id}: ${v.nodes.length} element(s), e.g. ${where}`);
    else check(false, `axe ${v.impact} ${v.id}: ${v.help} (${where})`);
  }
  check(true, `axe ran (${violations.length} rule(s) with findings in total)`);

  // The Spotify page, with stand-in answers: the Client ID, the approval and the new button.
  const spotify = {signed_in: false, pending: false, redirect: 'http://127.0.0.1:8000/spotify-callback'};
  await page.route('**/api/status', route => route.fulfill({json: {running: false, device: {}, spotify}}));
  await page.route('**/api/command/spotify-*', route => {
    const command = route.request().url().split('/').pop();
    if (command === 'spotify-client') spotify.client_id = route.request().postDataJSON().client_id;
    spotify.pending = command === 'spotify-sign-in';
    if (command === 'spotify-sign-out') spotify.signed_in = false;
    return route.fulfill({json: {...spotify, address: spotify.pending ? 'https://example.invalid/approve' : ''}});
  });
  await page.click('#more-toggle'); await page.click('#spotify-open');
  const spotifyAction = name => page.locator('#screens-view').getByRole('button', {name, exact: true});
  check(await page.getByText('http://127.0.0.1:8000/spotify-callback').isVisible(), 'Spotify: shows the redirect address to register');
  await page.fill('#spotify-client-id', '0123456789abcdef0123456789abcdef');
  await spotifyAction('Save').click();
  await spotifyAction('Sign in with Spotify …').waitFor();
  const spotifyAxe = await new AxeBuilder({page}).include('#screens-view').analyze();
  check(spotifyAxe.violations.length === 0, 'Spotify page: axe rules ' + spotifyAxe.violations.map(v => v.id).join(', '));
  if (process.env.SMOKE_SHOTS) await page.screenshot({path: join(process.env.SMOKE_SHOTS, 'spotify-page.png')});
  await spotifyAction('Sign in with Spotify …').click();
  await page.getByRole('link', {name: 'Open the Spotify page again'}).waitFor();
  spotify.pending = false; spotify.signed_in = true;
  await page.locator('.rail-item[aria-label="Spotify"]').waitFor();
  check(true, 'Spotify: approval adds the button');
  await page.unroute('**/api/status'); await page.unroute('**/api/command/spotify-*');
  await page.evaluate(() => { setEditorView('keys'); savePanel({screens: [...DEFAULT_SCREENS]}); renderRail(); });

  // Keep Google and the OS credential store out of this test. The real status poll delivers browser approval.
  const todo = {signed_in: false, pending: false};
  const commands = [];
  const approval = 'https://example.invalid/approve';
  await page.route('**/api/status', route => route.fulfill({json: {running: false, device: {}, todo}}));
  await page.route('**/api/command/todo-*', route => {
    const request = route.request(), command = request.url().split('/').pop();
    commands.push(command);
    if (command === 'todo-client') {
      const data = request.postDataJSON();
      check(data.client_id === 'test.apps.googleusercontent.com' && data.client_secret === 'test-secret', 'To-do saves both client fields');
      todo.client_id = data.client_id;
    } else if (command === 'todo-sign-in') {
      todo.pending = true;
    } else if (command === 'todo-cancel') {
      todo.pending = false;
    } else if (command === 'todo-sign-out') {
      todo.signed_in = false;
    }
    return route.fulfill({json: {...todo, address: todo.pending ? approval : ''}});
  });
  await page.click('#more-toggle'); await page.click('#todo-open');
  const view = page.locator('#screens-view');
  const action = name => view.getByRole('button', {name, exact: true});
  const signIn = action('Sign in with Google …'), signOut = action('Sign out');
  await page.fill('#todo-client-id', 'test.apps.googleusercontent.com');
  await page.fill('#todo-client-secret', 'test-secret');
  await action('Save').click();
  await signIn.waitFor();
  check(await page.inputValue('#todo-client-secret') === '', 'To-do clears the saved secret');
  await signIn.click();
  const reopen = view.getByRole('link', {name: 'Open the Google page again'});
  check(await reopen.getAttribute('href') === approval, 'To-do offers the pending approval link');
  await action('Cancel').click();
  await signIn.waitFor();
  check(await reopen.count() === 0 && commands.at(-1) === 'todo-cancel', 'To-do cancellation removes the approval link');
  await signIn.click();
  await reopen.waitFor();
  todo.pending = false; todo.signed_in = true;
  await page.locator('.rail-item[aria-label="To-do"]').waitFor();
  check(true, 'To-do approval adds the rail button');
  await signOut.click();
  await page.click('#ask-cancel');
  check(await signOut.isVisible() && !commands.includes('todo-sign-out'), 'To-do sign-out needs confirmation');
  await signOut.click();
  await page.click('#ask-ok');
  await signIn.waitFor();
  check(commands.at(-1) === 'todo-sign-out', 'To-do sign-out restores sign-in');

  // The sidebar: hide a screen on its button, undo, show one again from its page and from the dialog.
  const spot = name => page.locator(`.rail-item[aria-label="${name}"]`);
  await page.evaluate(() => savePanel({screens: ['keys', 't3', 'mixer', 'status', 'todo'], shortcuts: []})); await page.evaluate(() => renderRail());
  await spot('Mixer').hover();
  if (process.env.SMOKE_SHOTS) await page.screenshot({path: join(process.env.SMOKE_SHOTS, 'sidebar-hover.png')});
  await page.getByRole('button', {name: 'Hide Mixer from the sidebar'}).click();
  check(await spot('Mixer').count() === 0, 'Sidebar: a screen can be hidden on its own button');
  await page.click('#toast .toast-undo');
  await spot('Mixer').waitFor({timeout: 5000});
  check(true, 'Sidebar: hiding can be undone');
  check(await page.getByRole('button', {name: 'Hide Keys from the sidebar'}).count() === 0, 'Sidebar: Keys cannot be hidden');
  await page.evaluate(() => setEditorView('discord'));
  await page.getByText('This screen is hidden from the sidebar.').waitFor();
  await page.getByRole('button', {name: 'Show it'}).click();
  check(await spot('Discord').count() === 1, 'Sidebar: a hidden screen can be shown from its page');
  await page.getByRole('button', {name: 'Customize the sidebar'}).click();
  await page.getByRole('button', {name: 'Show Couch', exact: true}).click();
  await page.getByRole('button', {name: 'Hide Couch', exact: true}).click();
  await page.getByRole('button', {name: 'Hide Discord', exact: true}).click();
  await page.getByRole('button', {name: 'Hide To-do', exact: true}).click();
  await page.getByRole('button', {name: 'Show Discord', exact: true}).waitFor();
  const railAxe = await new AxeBuilder({page}).include('#rail-dialog').analyze();
  check(railAxe.violations.length === 0, 'Sidebar dialog: axe rules ' + railAxe.violations.map(v => v.id).join(', '));
  if (process.env.SMOKE_SHOTS) await page.locator('#rail-dialog').screenshot({path: join(process.env.SMOKE_SHOTS, 'sidebar-dialog.png')});
  await page.getByRole('button', {name: 'Show Discord', exact: true}).click();
  await page.click('#rail-apply');
  check(JSON.stringify(await page.evaluate(() => config.panel.screens)) === JSON.stringify(['keys', 't3', 'mixer', 'status', 'discord']),
        'Sidebar dialog: saves what is shown, in order');
  await page.evaluate(() => setEditorView('todo'));

  // Fill the seven places with four screens and three shortcuts before signing in again.
  const fullRail = await page.evaluate(() => {
    const shortcut = {profile, page};
    savePanel({screens: [...DEFAULT_SCREENS], shortcuts: [1, 2, 3].map(() => shortcut)});
    return config.panel;
  });
  await signIn.click();
  await reopen.waitFor();
  todo.pending = false; todo.signed_in = true;
  await page.locator('#toast').filter({hasText: 'sidebar is full'}).waitFor();
  check(JSON.stringify(await page.evaluate(() => config.panel)) === JSON.stringify(fullRail),
        'To-do warns and preserves a full rail');

  await checkBench(page, address, profiles, check);
} finally {
  await browser.close();
  editor.kill();
}
if (problems.length) { console.error(`\n${problems.length} problem(s)`); process.exit(1); }
console.log('\nThe editor smoke test passed.');
