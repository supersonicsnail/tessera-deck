'use strict';
// Editor part 3 of 3: the dialogs (firmware, colors, test mode, ambient, images, icons, theme, backups, log, plugins).
/* Brand: the 3x3 mosaic mark and the tile wordmark, identical to the device header. */
function brandColor(t) {
  const stops = [[88, 224, 155], [77, 208, 225], [179, 136, 255]];
  const scaled = Math.min(Math.max(t, 0), 1) * 2, i = Math.min(Math.floor(scaled), 1), f = scaled - i;
  return `rgb(${stops[i].map((v, k) => Math.round(v + (stops[i + 1][k] - v) * f)).join(',')})`;
}
function brandTile(parent, x, y, size, radius, color) {
  const tile = document.createElement('i');
  tile.style.cssText = `left:${x}px;top:${y}px;width:${size}px;height:${size}px;border-radius:${radius}px;background:${color}`;
  parent.append(tile);
}
function mountBrand() {
  const glyphs = {
    T: ['11111', '00100', '00100', '00100', '00100', '00100', '00100'],
    E: ['11111', '10000', '10000', '11110', '10000', '10000', '11111'],
    S: ['01111', '10000', '10000', '01110', '00001', '00001', '11110'],
    R: ['11110', '10001', '10001', '11110', '10100', '10010', '10001'],
    A: ['01110', '10001', '10001', '11111', '10001', '10001', '10001']
  };
  document.querySelectorAll('[data-logo]').forEach(el => {
    for (let row = 0; row < 3; row++) for (let col = 0; col < 3; col++) {
      if (row === 0 && col === 2) continue;
      brandTile(el, col * 16, 4 + row * 16, 13, 4, brandColor((row + col) / 4));
    }
    brandTile(el, 34, 0, 12, 4, '#ffb74d');
  });
  document.querySelectorAll('[data-wordmark]').forEach(el => {
    [...'TESSERA'].forEach((letter, n) => glyphs[letter].forEach((line, row) => [...line].forEach((bit, col) => {
      if (bit === '1') brandTile(el, n * 22 + col * 4, row * 4, 3, 1, brandColor((n * 5 + col) / 34));
    })));
  });
}
mountBrand();

/* Panel firmware: list verified packages, install with progress. */
let firmwareTimer = null;
/* -1, 0 or 1 for two versions such as 1.2.3 and 1.10.0; a missing or unreadable one compares as 0 (unknown). */
function versionOrder(a, b) {
  const parts = text => /^\d+(\.\d+)*$/.test(String(text || '')) ? String(text).split('.').map(Number) : null, x = parts(a), y = parts(b);
  if (!x || !y) return 0;
  for (let i = 0; i < Math.max(x.length, y.length); i++) if ((x[i] || 0) !== (y[i] || 0)) return (x[i] || 0) < (y[i] || 0) ? -1 : 1;
  return 0;
}
/* What to know before Install: the chosen package against the panel's firmware, and whether a package for this
   Tessera is here at all. Without it the dialog offered an older package and Install went back to it in silence. */
function firmwareNote(chosen, device, host, newest = chosen) {
  if (!chosen) return '';
  const lines = [], has = device.connected && device.firmware;
  if (has && versionOrder(chosen.version, device.firmware) < 0) lines.push(`This package is older than the firmware on the panel (${device.firmware}). Installing it goes back to ${chosen.version}.`);
  else if (has && versionOrder(chosen.version, device.firmware) === 0) lines.push(`The panel already has ${chosen.version}.`);
  if (versionOrder(newest.version, host) < 0) lines.push(`There is no firmware package for Tessera ${host} here. Check for updates downloads it.`);
  return lines.join(' ');
}
/* The packages to offer and the one to preselect. `boards` is what the panel can be: its own board when a firmware
   answers, the boards with its chip when only the ROM bootloader does, null when nothing is known. A package is
   preselected only when that leaves one board: two boards with the same chip cannot be told apart before a firmware
   runs, and nothing refuses the other board's package on a panel that does not answer. */
function firmwareChoices(packages, boards, all) {
  const good = packages.filter(p => !p.error), fits = p => !boards || boards.includes(p.board || 'tessera-p4-ws10');
  const shown = all ? good : good.filter(fits);
  return {shown, newest: boards?.length === 1 ? good.find(fits) : undefined, hidden: good.length - shown.length};
}
/* firmwareFound: what the look at the USB port found while the host has no panel (command/firmware-detect).
   firmwareBlank: no Tessera firmware answers, so an install writes everything and has to be confirmed as such. */
let firmwareFound = null, firmwareBlank = false;
const chipName = chip => String(chip || '').toUpperCase().replace('ESP32', 'ESP32-');
async function openFirmware() {
  document.querySelectorAll('.more-menu').forEach(menu => { menu.hidden = true; });
  firmwareFound = null;
  $('#firmware-all').checked = false;
  $('#firmware-mode').value = dashboard?.device?.connected ? 'app' : 'full';
  $('#firmware-dialog').showModal();
  try {
    // What the host says now decides, not the dashboard the page last drew: looking at the port stops the host.
    const info = await refreshFirmware(), blank = !info.device.connected;
    $('#firmware-mode').value = blank ? 'full' : 'app';
    // With no panel in the host it is most likely new or blank: ask the USB port what is there, unless an install runs.
    if (blank && info.job.state !== 'running') await detectPanel();
  } catch (error) { showError(error); }
}
async function detectPanel(restart = false) {
  $('#firmware-device').textContent = 'Looking for the panel on USB, then on Wi-Fi …';
  $('#firmware-detect').hidden = $('#firmware-install').disabled = true;
  let failed = '';
  try { firmwareFound = await api('command/firmware-detect', {restart}); }
  catch (error) { firmwareFound = null; failed = error.message; }
  // A silent USB serial adapter can be an Arduino or a 3D printer: reading its chip restarts it, so ask first.
  if (firmwareFound?.ask) {
    const {port, ask} = firmwareFound;
    firmwareFound = null;
    if (await confirmDialog(`Restart the device on ${port}?`, `${ask} does not answer as a Tessera panel. To read which chip it has, Tessera restarts it. If it is a 3D printer or another device that is busy, choose Cancel and unplug it first.`, {ok: 'Restart and look'}))
      return detectPanel(true);
    failed = `${port} was not restarted. Connect only the panel and look again.`;
  }
  if (firmwareFound) $('#firmware-mode').value = firmwareFound.board ? 'app' : 'full';
  try { await refreshFirmware(); }
  catch (error) { $('#firmware-detect').hidden = false; throw error; }  // the list failed: leave a way to look again
  if (failed) $('#firmware-device').textContent = failed;
}
async function refreshFirmware() {
  const info = await api('command/firmware-list', {});
  const device = info.device, found = device.connected ? null : firmwareFound;
  // a panel the look found answering (the host is stopped or has not found it yet) counts like a connected one
  const panel = found?.board ? {connected: true, firmware: found.firmware, board: found.board} : device;
  const boards = panel.connected && panel.board ? [panel.board] : found?.boards || null;
  firmwareBlank = !panel.connected;
  const select = $('#firmware-package'), {shown, newest, hidden} = firmwareChoices(info.packages, boards, $('#firmware-all').checked);
  select.replaceChildren();
  for (const p of shown) select.append(element('option', {value: p.path, text: `${info.names?.[p.board || 'tessera-p4-ws10'] || p.board} · version ${p.version}`}));
  for (const p of info.packages.filter(item => item.error)) select.append(element('option', {value: '', disabled: 'true', text: `${p.path.split(/[\\/]/).pop()} · ${p.error}`}));
  if (!info.packages.length) select.append(element('option', {value: '', text: 'No package found in dist/ or firmware/'}));
  else if (!shown.length) select.append(element('option', {value: '', text: 'No package for this board here. Check for updates downloads it.'}));
  if (shown.length && !newest) select.prepend(element('option', {value: '', text: 'Choose your board'}));
  select.value = newest ? newest.path : '';
  $('.firmware-all').hidden = !hidden && !$('#firmware-all').checked;
  const note = () => { const text = firmwareNote(shown.find(p => p.path === select.value), panel, info.host, newest); $('#firmware-note').textContent = text; $('#firmware-note').hidden = !text; };
  select.onchange = () => { $('#firmware-install').disabled = !select.value; note(); };
  note();
  // The protocol number only matters to the user when it differs from the newest package's.
  const protocol = newest && device.connected && device.protocol != null && newest.protocol !== device.protocol ? ` · protocol ${device.protocol}, package needs ${newest.protocol}` : '';
  const tessera = `Tessera ${info.host || '?'}`;
  $('#firmware-device').textContent = device.connected ? `Panel connected ${device.link === 'wifi' ? 'over Wi-Fi' : 'by USB'} · firmware ${device.firmware || 'unknown'}${protocol} · ${tessera}`
    : found?.board ? `Panel found on ${String(found.port).replace(/^wifi:/, 'Wi-Fi at ')} · firmware ${found.firmware || 'unknown'} · ${tessera}`
    : found ? `New panel on ${found.port}: ${chipName(found.chip)} revision v${found.revision}, no Tessera firmware answers · ${tessera}`
    : `The panel is not connected · ${tessera}`;
  $('#firmware-detect').hidden = device.connected;
  $('#firmware-install').disabled = !select.value;
  if (info.job.state === 'running') pollFirmware();
  return info;
}
async function installFirmware() {
  const path = $('#firmware-package').value, mode = $('#firmware-mode').value;
  // A panel that does not answer gets everything written; saying yes to that here is the "force" the host asks for.
  const force = firmwareBlank && mode === 'full';
  const where = firmwareFound?.chip ? `${firmwareFound.port} has an ${chipName(firmwareFound.chip)} revision v${firmwareFound.revision} and no Tessera firmware answers.`
    : 'No Tessera firmware answers on the panel. The chip type is checked before anything is written.';
  const [title, text] = force ? ['Write the firmware to this panel?', `${where} Everything on it is replaced: bootloader, partitions and app. Do not unplug the panel until it has finished.`]
    : mode === 'app' ? ['Update the firmware now?', 'Tessera uses the USB cable when it is plugged in, otherwise Wi-Fi. Keep the panel powered until it has finished. It keeps its old firmware too, and goes back to it if the new one does not start.']
    : ['Write the firmware now?', 'A full install needs the USB cable. Do not unplug the panel until it has finished.'];
  if (!path || !await confirmDialog(title, text, {ok: 'Write firmware'})) return;
  try { await api('command/firmware-install', {package: path, mode, force}); }
  catch (error) { showError(error); return; }
  pollFirmware();
}
async function pollFirmware() {
  clearTimeout(firmwareTimer);
  $('.firmware-progress').hidden = false;
  let job;
  try { job = (await api('command/firmware-progress', {})).job; } catch (error) { showError(error); return; }
  $('#firmware-bar').value = job.percent || 0;
  const label = $('#firmware-state');
  if (job.state === 'running') {
    delete label.dataset.refreshed;
    label.textContent = `${job.stage === 'checking' ? 'Checking the panel' : job.percent >= 100 ? 'Sent. Waiting for the panel to restart' : job.link === 'wifi' ? 'Sending over Wi-Fi' : 'Writing'} … ${job.percent >= 100 ? '' : `${job.percent || 0}%`}`.trim();
    firmwareTimer = setTimeout(pollFirmware, 700);
  } else if (job.state === 'done') {
    label.textContent = `Installed ${job.result.installed}${job.result.link === 'wifi' ? ' over Wi-Fi' : ''}${job.result.previous ? ` (was ${job.result.previous})` : ''}.`
      + (job.restarted ? ' The host has started again.' : job.restart_error ? ` The host did not start again: ${job.restart_error}` : '');
    // the line at the top still names the firmware from before: read it again when the host has found the panel
    if (!label.dataset.refreshed) { label.dataset.refreshed = '1'; firmwareFound = null; setTimeout(() => refreshFirmware().catch(() => {}), 5000); }
  } else if (job.state === 'failed') {
    label.textContent = job.error || 'The installation failed.';
    // a panel that does not answer at all needs everything written: the next Install asks for exactly that. Not after
    // an update that stopped or restarted: those messages say to install the same way again.
    if ((job.error || '').includes('did not answer as a Tessera panel')) { firmwareBlank = true; $('#firmware-mode').value = 'full'; }
  }
  $('#firmware-install').disabled = job.state === 'running' || !$('#firmware-package').value;
  $('#host-update').disabled = job.state === 'running';  // the restart after a program update would cut the install off
}
$('#firmware-open').onclick = openFirmware;
$('#firmware-close').onclick = () => $('#firmware-dialog').close();
$('#firmware-install').onclick = installFirmware;
$('#firmware-detect').onclick = () => detectPanel().catch(showError);
$('#firmware-all').onchange = () => refreshFirmware().catch(showError);

/* Key colors: an own background, label color and outline per button (or per state of a toggle button), as a Look row. */
function renderStyle(propRow) {
  const row = (label, key, fallback) => {
    const input = element('input', {type: 'color', value: appearance()[key] || fallback, 'aria-label': label});
    input.addEventListener('input', () => mutate(() => { appearance()[key] = input.value.toUpperCase(); }, false, editKey('style', key)));
    const reset = button('Reset', () => mutate(() => { delete appearance()[key]; }), 'text-button', `${label}: back to the theme's color`);
    reset.hidden = !appearance()[key];  // only a color of the key's own can be reset
    return element('div', {class: 'appearance-row'}, text('span', label, 'hint'), input, reset);
  };
  const result = propRow('Key colors', row('Background', 'bg', '#172329'), row('Label text', 'text_color', '#E8F4EF'), row('Outline', 'border', '#31444D'));
  result.classList.add('prop-row-colors');
  return result;
}

/* Test mode: what pressing a key would do, explained by the host without running anything. */
async function testButton(id = selected) {
  const base = visibleButtons().find(b => b.id === id);
  if (!base) return toast('Choose a key with an action first.');
  const holder = base.states ? base.states[id === selected ? Math.min(editState, base.states.length - 1) : 0] : base;
  const payload = {actions: clone(holder.actions || [])};
  if (base.hold_actions?.length) payload.hold_actions = clone(base.hold_actions);
  if (base.double_actions?.length) payload.double_actions = clone(base.double_actions);
  const result = await api('command/dryrun', payload);
  const box = $('#test-steps');
  box.replaceChildren();
  $('#test-title').textContent = `Test: ${resolveLabel(holder.label || base.label) || `key ${id}`}`;
  const section = (title, report) => {
    box.append(text('h3', title));
    if (!report.steps.length) box.append(text('p', 'No actions.', 'hint'));
    for (const step of report.steps) box.append(element('div', {class: `test-step ${step.ok ? 'ok' : 'bad'}`}, text('span', step.ok ? '✓' : '✕', 'test-mark'), text('span', `${step.index}. ${step.text}`)));
    if (report.wait_seconds) box.append(text('p', `Waits ${report.wait_seconds} s in total.`, 'hint'));
  };
  section('When pressed', result.actions || {steps: [], wait_seconds: 0});
  if (result.hold_actions) section('When held', result.hold_actions);
  if (result.double_actions) section('When double-pressed', result.double_actions);
  if (base.states) box.append(text('p', 'Run now presses the state the panel is showing, which may not be the one listed here.', 'hint'));
  $('#test-run').onclick = () => runKey(id, base).catch(showError);
  const panelHere = !!dashboard?.device?.connected;  // the host refuses run-key without the panel
  $('#test-run').disabled = !panelHere;
  $('#test-run').title = panelHere ? '' : 'Connect the panel first: Run now presses the key on it.';
  $('#test-dialog').showModal();
}
/* Run now: the host presses the key as the panel would, after a confirm for steps that act on this PC. */
async function runKey(id, base) {
  const risky = {shell: 'runs a command', script: 'runs a script', http: 'sends a web request', plugin: 'sends a plugin command', text: 'types text'};
  // The host presses whichever state the key is in, so every state counts, not only the one on screen.
  const actions = [base, ...(base.states || [])].flatMap(holder => holder.actions || []);
  const effects = [...new Set(actions.map(a => risky[a.type]).filter(Boolean))];
  if (effects.length && !await confirmDialog('Run this key now?', `This key ${effects.join(', ')} on this PC.`, {ok: 'Run now'})) return;
  // the host takes the key's slot on the panel, which shows the page in its own grid (docs/GRID.md)
  const g = workGrid(), placed = gridPlacePage(buttons(), g, config.profiles[profile].pinned || [], g, viewGrid);
  const slot = (isPinned(base) ? placed.pinned : placed.page).slots[id];
  if (!slot) return toast('The panel has no room for this key, so it cannot press it. A panel with more keys shows it.');
  await save();  // the host runs what is saved
  toast((await api('command/run-key', {profile, page, button: slot})).message);
}

/* Display: the panel's own settings. Brightness, dimming and quiet hours, then the big clock (and optional weather) when idle. */
function displaySettings() {
  const display = {brightness: 100, dim_after: 300, dim_level: 10, ...(config.display || {})};
  const ambient = {enabled: false, after: 120, ...(config.ambient || {})}, weather = ambient.weather;
  const afterChoices = [30, 60, 120, 300, 600].map(v => [String(v), v < 60 ? `${v} seconds` : `${v / 60} min`]);
  if (!afterChoices.some(([v]) => Number(v) === ambient.after)) afterChoices.push([String(ambient.after), `${ambient.after} seconds`]);
  const where = weather ? `Currently ${weather.name} in ${weather.unit === 'fahrenheit' ? 'Fahrenheit' : 'Celsius'}. ` : '';
  dialog('Display', [
    {name: 'brightness', label: 'Panel brightness', options: displayChoices(brightnessChoices, display.brightness, v => `${v}%`), value: String(display.brightness)},
    {name: 'dimAfter', label: 'Dim the panel after', options: displayChoices(dimAfterChoices, display.dim_after, v => `${Math.round(v / 60)} min`), value: String(display.dim_after), note: 'The first touch on a dimmed panel only wakes it; it does not press a key.'},
    {name: 'dimLevel', label: 'Brightness when dimmed', options: displayChoices(dimLevelChoices, display.dim_level, v => v ? `${v}%` : 'Off'), value: String(display.dim_level)},
    {name: 'nightOn', label: 'Quiet hours', type: 'checkbox', value: !!display.night, note: 'Between the times below the panel uses the lower brightness instead of the normal one. The window can run past midnight.'},
    {name: 'nightFrom', label: 'From', type: 'time', value: display.night?.from || '22:00'},
    {name: 'nightTo', label: 'To', type: 'time', value: display.night?.to || '07:00'},
    {name: 'nightLevel', label: 'Brightness during quiet hours', options: displayChoices(nightLevelChoices, display.night?.brightness || 10, v => `${v}%`), value: String(display.night?.brightness || 10)},
    {name: 'rotation', label: 'Screen rotation', options: [['auto', 'Panel default'], ['90', '90° (cable on left)'], ['270', '270° (cable on right)']], value: display.rotation === 90 || display.rotation === 270 ? String(display.rotation) : 'auto', note: 'Matches how the panel sits in its stand. Applies immediately.'},
    {name: 'clock', label: 'Clock format', options: [['auto', 'Same as Windows'], ['24h', '24-hour (14:32)'], ['12h', '12-hour (2:32 PM)']], value: display.clock || 'auto', note: 'For the idle clock and the clock on the rail.'},
    {name: 'enabled', label: 'Show a big clock when the panel has been idle', type: 'checkbox', value: ambient.enabled, note: 'Touch the panel to get your keys back. Needs the firmware that ships with this version.'},
    {name: 'after', label: 'Show it after', options: afterChoices, value: String(ambient.after)},
    {name: 'city', label: 'Weather for (city, optional)', value: weather?.name || '', note: `${where}Weather comes from open-meteo.com every 15 minutes. Leave the city empty for no weather and no internet use.`},
    {name: 'unit', label: 'Temperature unit', options: [['celsius', 'Celsius'], ['fahrenheit', 'Fahrenheit']], value: weather?.unit || 'celsius'}
  ], values => {
    const city = values.city.trim(), keep = weather && weather.name === city;
    const night = nightFromValues(values.nightOn, values.nightFrom, values.nightTo, values.nightLevel);
    mutate(() => {
      config.display = {brightness: Number(values.brightness), dim_after: Number(values.dimAfter), dim_level: Number(values.dimLevel)};
      if (values.rotation === '90' || values.rotation === '270') config.display.rotation = Number(values.rotation);
      if (values.clock !== 'auto') config.display.clock = values.clock;
      if (night) config.display.night = night;
      config.ambient = {enabled: values.enabled, after: Number(values.after)};
      // A new city keeps the old weather until the lookup succeeds (choose() replaces it); only an empty city drops it.
      if (city && weather) config.ambient.weather = {...weather, unit: values.unit};
    });
    if (city && !keep) lookupCity(city, values.unit).catch(showError);
  }, 'Apply');
}
async function lookupCity(city, unit) {
  const {places} = await api('command/weather-search', {query: city});
  if (!places.length) throw new Error(`No place called “${city}” was found.`);
  const describe = place => [place.name, place.region, place.country].filter(Boolean).join(', ');
  const choose = place => {
    mutate(() => { config.ambient = {...(config.ambient || {enabled: true, after: 120}), weather: {name: place.name, latitude: place.latitude, longitude: place.longitude, unit}}; });
    toast(`Weather for ${describe(place)}.`);
  };
  if (places.length === 1) return choose(places[0]);
  dialog('Which place?', [{name: 'place', label: `Several places match “${city}”`, options: places.map((place, index) => [String(index), describe(place)]), value: '0'}],
    values => choose(places[Number(values.place)]), 'Use this place');
}

/* Images: crop still pictures to the square the key shows; animations are sent as they are. */
async function chooseImage(file, id = selected) {
  if (!file) return;
  if (file.type === 'image/gif' || file.type === 'image/webp') return uploadImage(file, id);
  const bitmap = await createImageBitmap(file);
  const blob = await openCropper(bitmap);
  bitmap.close?.();
  if (!blob) return;
  await uploadImage(new File([blob], `${file.name.replace(/\.[^.]+$/, '')}.png`, {type: 'image/png'}), id);
}
function openCropper(bitmap) {
  return new Promise(resolve => {
    const view = $('#crop-dialog'), canvas = $('#crop-canvas'), context = canvas.getContext('2d'), zoom = $('#crop-zoom');
    const size = canvas.width, cover = Math.max(size / bitmap.width, size / bitmap.height), stop = new AbortController();
    let scale = 1, x = (size - bitmap.width * cover) / 2, y = (size - bitmap.height * cover) / 2, drag = null, answer = null;
    const clamp = () => {
      const w = bitmap.width * cover * scale, h = bitmap.height * cover * scale;
      x = Math.min(0, Math.max(size - w, x));
      y = Math.min(0, Math.max(size - h, y));
    };
    const draw = () => {
      clamp();
      context.fillStyle = '#091014';
      context.fillRect(0, 0, size, size);
      context.drawImage(bitmap, x, y, bitmap.width * cover * scale, bitmap.height * cover * scale);
    };
    const setZoom = value => {
      const w = bitmap.width * cover * scale, h = bitmap.height * cover * scale, cx = (size / 2 - x) / w, cy = (size / 2 - y) / h;
      scale = Math.min(4, Math.max(1, value));
      x = size / 2 - cx * bitmap.width * cover * scale;
      y = size / 2 - cy * bitmap.height * cover * scale;
      zoom.value = String(Math.round(scale * 100));
      draw();
    };
    const finish = blob => { answer = blob; view.close(); };
    canvas.addEventListener('pointerdown', event => { drag = {px: event.clientX, py: event.clientY, x, y}; canvas.setPointerCapture(event.pointerId); }, {signal: stop.signal});
    canvas.addEventListener('pointermove', event => { if (!drag) return; const k = size / canvas.getBoundingClientRect().width; x = drag.x + (event.clientX - drag.px) * k; y = drag.y + (event.clientY - drag.py) * k; draw(); }, {signal: stop.signal});
    canvas.addEventListener('pointerup', () => { drag = null; }, {signal: stop.signal});
    canvas.addEventListener('wheel', event => { event.preventDefault(); setZoom(scale + (event.deltaY < 0 ? .1 : -.1)); }, {signal: stop.signal, passive: false});
    zoom.addEventListener('input', () => setZoom(Number(zoom.value) / 100), {signal: stop.signal});
    $('#crop-cancel').addEventListener('click', () => finish(null), {signal: stop.signal});
    $('#crop-use').addEventListener('click', () => {
      const out = document.createElement('canvas'), k = 144 / size;
      out.width = out.height = 144;
      out.getContext('2d').drawImage(bitmap, x * k, y * k, bitmap.width * cover * scale * k, bitmap.height * cover * scale * k);
      out.toBlob(blob => finish(blob), 'image/png');
    }, {signal: stop.signal});
    view.addEventListener('close', () => { stop.abort(); resolve(answer); }, {once: true});
    zoom.value = '100';
    draw();
    view.showModal();
  });
}

/* Online icons (Iconify): searched and fetched by the host only when the user asks. */
let iconifyRun = 0;  // a newer search stops the older one's workers from adding icons
async function iconifySearch() {
  const run = ++iconifyRun;
  const query = $('#iconify-query').value.trim(), box = $('#iconify-results');
  $('#iconify-note').hidden = false;
  box.hidden = false;
  box.replaceChildren(text('p', 'Searching …', 'hint'));
  let icons;
  try { ({icons} = await api('command/iconify-search', {query})); }
  catch (error) { if (run === iconifyRun) box.replaceChildren(text('p', error.message, 'hint')); throw error; }  // the toast fades; the box must not stay on Searching
  if (run !== iconifyRun) return;
  box.replaceChildren();
  if (!icons.length) { box.append(text('p', 'Nothing found online.', 'hint')); return; }
  const queue = [...icons];
  const load = async () => {
    while (queue.length && run === iconifyRun) {
      const id = queue.shift(), item = button('', () => useOnlineIcon(id).catch(showError), 'icon-choice online', id);
      box.append(item);
      try {
        const {svg} = await api('command/iconify-svg', {id, color: '#FFFFFF'});
        if (run !== iconifyRun) return;
        item.replaceChildren(element('img', {src: `data:image/svg+xml;charset=utf-8,${encodeURIComponent(svg)}`, alt: id, width: '36', height: '36'}));
      } catch { item.textContent = '?'; }
    }
  };
  await Promise.all([load(), load(), load(), load()]);
}
async function useOnlineIcon(id) {
  // A rail shortcut takes only library icons (lc:…): the panel draws them from its font, and the host refuses an image there.
  if (iconPick) return toast('A rail shortcut can only use an icon from the library above.');
  const {svg} = await api('command/iconify-svg', {id, color: (appearance()?.color || '#FFFFFF').toUpperCase()});
  const image = new Image();
  image.src = `data:image/svg+xml;charset=utf-8,${encodeURIComponent(svg)}`;
  await image.decode();
  const canvas = document.createElement('canvas');
  canvas.width = canvas.height = 144;
  canvas.getContext('2d').drawImage(image, 0, 0, 144, 144);
  const blob = await new Promise(resolve => canvas.toBlob(resolve, 'image/png'));
  await uploadImage(new File([blob], `${id.replace(':', '-')}.png`, {type: 'image/png'}));
  $('#icon-dialog').close();
}
/* Theme: the default look of every key (a key's own colors still win). */
const THEMES = {
  midnight: {name: 'Midnight blue', bg: '#10243E', text_color: '#E6F1FF', border: '#3B82F6'},
  graphite: {name: 'Graphite', bg: '#22272B', text_color: '#EDEFF0', border: '#4A5258'},
  forest: {name: 'Forest', bg: '#14281E', text_color: '#E3F5EA', border: '#35A06B'},
  paper: {name: 'Paper', bg: '#E9EEF0', text_color: '#101820', border: '#8FA0A8'},
  ember: {name: 'Ember', bg: '#2A1A14', text_color: '#FFEDE0', border: '#E8793C'}
};
function themeSettings() {
  document.querySelectorAll('.more-menu').forEach(menu => { menu.hidden = true; });
  const theme = config.theme || {};
  const current = Object.entries(THEMES).find(([, preset]) => preset.bg === theme.bg && preset.text_color === theme.text_color && preset.border === theme.border)?.[0] || (Object.keys(theme).length ? 'custom' : 'default');
  dialog('Key colors', [
    {name: 'preset', label: 'Theme', options: [['default', 'Default'], ...Object.entries(THEMES).map(([id, preset]) => [id, preset.name]), ['custom', 'Custom']], value: current},
    {name: 'bg', label: 'Key background', type: 'color', value: theme.bg || '#172329'},
    {name: 'text_color', label: 'Label text', type: 'color', value: theme.text_color || '#E8F4EF'},
    {name: 'border', label: 'Key outline', type: 'color', value: theme.border || '#31444D', note: 'Keys with colors of their own keep them. Changing a color here switches the theme to Custom.'}
  ], values => mutate(() => {
    if (values.preset === 'default') delete config.theme;
    else if (values.preset === 'custom') config.theme = {bg: values.bg.toUpperCase(), text_color: values.text_color.toUpperCase(), border: values.border.toUpperCase()};
    else { const {bg, text_color, border} = THEMES[values.preset]; config.theme = {bg, text_color, border}; }
  }), 'Apply');
  // The swatches always show the chosen theme's colors; touching one makes the theme Custom.
  const form = $('#form-dialog form'), preset = form.elements.preset, defaults = {bg: '#172329', text_color: '#E8F4EF', border: '#31444D'};
  // Your own colors are kept while you look at presets, and come back when you choose Custom again.
  const own = {bg: theme.bg || defaults.bg, text_color: theme.text_color || defaults.text_color, border: theme.border || defaults.border};
  const show = () => { const colors = preset.value === 'custom' ? own : THEMES[preset.value] || defaults; for (const name of Object.keys(defaults)) form.elements[name].value = colors[name].toLowerCase(); };
  preset.addEventListener('change', show);
  for (const name of Object.keys(defaults)) form.elements[name].addEventListener('input', () => { preset.value = 'custom'; for (const key of Object.keys(defaults)) own[key] = form.elements[key].value; });
  show();
}
$('#theme-open').onclick = themeSettings;

/* Backups: the host keeps rotating copies of profiles.json; any of them can be put back. */
async function openBackups() {
  document.querySelectorAll('.more-menu').forEach(menu => { menu.hidden = true; });
  const {backups} = await api('command/backups', {}), list = $('#backup-list');
  list.replaceChildren();
  if (!backups.length) list.append(text('p', 'No backups yet. The first one is made when you change something.', 'hint empty-note'));
  for (const item of backups) {
    list.append(element('div', {class: 'backup-row'},
      element('div', {}, text('strong', item.saved), text('small', backupDetail(item))),
      button(item.kept ? 'Stop keeping' : 'Keep', () => keepBackup(item).catch(showError), 'outline keep-backup', 'A kept backup is not removed when newer ones come.'),
      button('Restore', () => restoreBackup(item).catch(showError), 'outline')));
  }
  $('#backup-dialog').showModal();
}
const backupDetail = item => `${item.profiles} profiles · ${item.buttons} keys · ${Math.max(1, Math.round(item.bytes / 1024))} KiB${item.kept ? ' · kept' : ''}`;
async function keepBackup(item) {
  const at = [...document.querySelectorAll('#backup-list .keep-backup')].indexOf(document.activeElement);
  await api('command/keep-backup', {name: item.name, keep: !item.kept});
  await openBackups();
  document.querySelectorAll('#backup-list .keep-backup')[at]?.focus();  // the list was redrawn
}
async function restoreBackup(item) {
  if (!await confirmDialog('Restore this backup?', `The current configuration is replaced by the backup from ${item.saved}. The current one is kept as a backup.`, {ok: 'Restore'})) return;
  const state = await api('command/restore-backup', {name: item.name});
  config = toEditing(state.config); revision = state.revision; savedBase = clone(state.config);  // edited in the panel's grid, like every load; a later merge compares against the restored file
  dirty = false; conflicted = false; configError = ''; history = []; future = [];
  renderStatusBar();
  $('#reload').hidden = true;
  $('#backup-dialog').close();
  renderAll();
  setSaveState('✓ Backup restored');
}
/* Updates and diagnostics: only when the user asks. */
async function checkUpdates() {
  const label = $('#firmware-latest');
  label.textContent = 'Checking GitHub …';
  const info = await api('command/update-check', {});
  $('#firmware-download').hidden = !(info.firmware && info.sums);  // also for a new panel on the latest version
  $('#host-update').hidden = !(info.newer && info.host && info.sums);
  $('#host-update').textContent = `Update Tessera to ${info.latest}`;
  label.textContent = info.newer
    ? `Version ${info.latest} is available (you have ${info.current}).${info.firmware ? '' : ' It has no firmware package.'}`
    : `You have the latest version (${info.current}).${info.firmware ? ' Its firmware can still be downloaded for the panel.' : ''}`;
  if (info.newer) label.append(' ', element('a', {href: info.page, target: '_blank', rel: 'noopener', text: 'Release notes'}));
  if (info.newer && info.notes) label.append(element('pre', {class: 'release-notes', text: info.notes}));  // what is new, before you download
}
async function downloadFirmware() {
  const result = await api('command/update-download-firmware', {});
  toast(result.message);
  $('#firmware-latest').textContent = result.message;  // the toast goes after a few seconds: keep what was fetched in view
  await refreshFirmware();
}
$('#firmware-check').onclick = () => checkUpdates().catch(error => { $('#firmware-latest').textContent = error.message; });
$('#firmware-download').onclick = () => downloadFirmware().catch(showError);
/* The program itself: the release's zip, checked like the firmware, unpacked over this folder. */
async function updateHost() {
  if (!await confirmDialog('Update Tessera now?', 'Your profiles, icons and backups stay. Tessera closes and starts again by itself when the new version is in place.', {ok: 'Update'})) return;
  const label = $('#firmware-latest'), button = $('#host-update');
  button.disabled = true; label.textContent = 'Downloading and checking the new version …';
  try { const result = await api('command/update-install-host', {}); label.textContent = result.message; button.hidden = true; }
  catch (error) { label.textContent = error.message; }
  finally { button.disabled = false; }
}
$('#host-update').onclick = updateHost;
$('#diagnostics-export').onclick = async () => { document.querySelectorAll('.more-menu').forEach(menu => { menu.hidden = true; }); try { await command('diagnostics'); } catch (error) { showError(error); } };
/* Host log: a live tail of the host's own log, like a serial monitor for the whole product. */
let logTimer = null;
async function refreshLog() {
  const view = $('#log-view'), atEnd = view.scrollHeight - view.scrollTop - view.clientHeight < 40;
  const log = (await api('command/host-log', {lines: 200})).log;
  if (view.textContent !== log) view.textContent = log;
  if (atEnd) view.scrollTop = view.scrollHeight;
}
async function openLog() {
  document.querySelectorAll('.more-menu').forEach(menu => { menu.hidden = true; });
  await refreshLog();
  $('#log-view').scrollTop = $('#log-view').scrollHeight;
  $('#log-dialog').showModal();
  clearInterval(logTimer);
  logTimer = setInterval(() => refreshLog().catch(() => {}), 2000);
}
$('#log-open').onclick = () => openLog().catch(showError);
$('#log-close').onclick = () => $('#log-dialog').close();
$('#log-dialog').addEventListener('close', () => clearInterval(logTimer));

/* Live tab: the key color follows a variable (status), which a script sets with deckctl var or the agent hooks set. */
function renderStatusColor(panel, base) {
  const status = base.status;
  let relabel = () => {};  // names a renamed variable in the rows below, which a rename does not redraw
  // A valid name is saved as it is typed. An empty field turns it off only when it is left empty: emptying it on
  // the way to another name keeps the colors.
  const variable = element('input', {type: 'text', maxlength: '64', placeholder: 'Off · for example claude',
    oninput: () => {
      const name = variable.value.trim();
      if (!name || !VARIABLE_NAME.test(name) || name === base.status?.var) return;
      mutate(() => { base.status = {...base.status, var: name, colors: base.status?.colors || {}}; }, !base.status, editKey('status-var'));
      relabel();
    },
    onchange: () => {
      const name = variable.value.trim();
      if (!name) { if (base.status) mutate(() => { delete base.status; }); }
      else if (!VARIABLE_NAME.test(name)) { variable.value = base.status?.var || ''; toast('A variable name has letters, digits, dots, dashes or underscores.'); }
    }});
  variable.value = status?.var || '';
  panel.append(element('label', {}, text('span', 'Color follows a variable'), variable));
  if (!status) return;
  const colors = status.colors || {}, swatches = [];
  for (const [value, color] of Object.entries(colors)) {
    const swatch = element('input', {type: 'color', value: color});
    swatches.push([swatch, value]);
    swatch.addEventListener('input', () => mutate(() => { base.status.colors[value] = swatch.value.toUpperCase(); }, false, editKey('status-color', value)));
    panel.append(element('div', {class: 'status-color'}, text('span', value || '(empty)'), swatch,
      element('button', {class: 'rail-remove', type: 'button', title: 'Remove', 'aria-label': `Remove the color for ${value}`, onclick: () => mutate(() => { delete base.status.colors[value]; })}, '✕')));
  }
  panel.append(button('＋ Value …', async () => {
    const value = (await promptDialog('Color for a value', `The value of ${base.status?.var} that gives this key a color, for example waiting`) ?? '').trim();
    if (!value || current() !== base || !base.status) return;
    if (Object.hasOwn(colors, value)) { toast(`${value} has a color already.`); return; }
    mutate(() => { base.status.colors = {...base.status.colors, [value]: '#FFB74D'}; });
  }, 'prop-field'));
  const hint = text('p', '', 'hint');
  relabel = () => {
    const name = base.status?.var, now = dashboard?.vars?.[name];
    for (const [swatch, value] of swatches) swatch.setAttribute('aria-label', `Color while ${name} is ${value}`);
    hint.textContent = `${name} is ${now === undefined ? 'not set yet' : `“${now}” now`}. Other values keep the key color.`;
  };
  relabel();
  panel.append(hint);
}

/* Plugins: turn integrations on and off and set their options; the host starts and stops them. */
async function openPlugins() {
  document.querySelectorAll('.more-menu').forEach(menu => { menu.hidden = true; });
  await renderPlugins();
  $('#plugins-dialog').showModal();
}
async function renderPlugins() {
  const {plugins, problems} = await api('command/plugins', {}), list = $('#plugins-list');
  setPluginChoices(plugins);  // the Plugin field of a plugin step shows the same list, on or off
  list.replaceChildren();
  if (!plugins.length) list.append(text('p', `No plugins installed. Put a plugin folder in the plugins folder next to Tessera.cmd.`, 'hint'));
  for (const plugin of plugins) {
    const box = element('div', {class: 'plugin-row'});
    const toggle = element('label', {class: 'check-option'}, element('input', {type: 'checkbox'}), element('span', {},
      text('strong', `${plugin.name} ${plugin.version}`),
      text('small', `${plugin.enabled ? String(plugin.state || 'on').replace(/^./, c => c.toUpperCase()) : 'Off'} · Needs: ${plugin.permissions.join(', ') || 'nothing'}`)));
    const check = toggle.querySelector('input');
    check.checked = plugin.enabled;
    check.onchange = async () => {
      if (check.checked && !await pluginConsent(plugin)) { check.checked = false; return; }
      setPlugin(plugin, {enabled: check.checked}); save().then(renderPlugins).catch(showError);  // the list shows the host's state, so save first
    };
    box.append(toggle);
    if (plugin.error) box.append(text('p', plugin.error, 'error'));
    // a plugin that is off shows only its switch: its settings open once it is turned on
    for (const [key, spec] of Object.entries(plugin.enabled ? plugin.settings || {} : {})) {
      const value = plugin.values[key] ?? spec.default ?? (spec.type === 'checkbox' ? false : '');
      if (spec.type === 'checkbox') {
        const option = element('label', {class: 'check-option'}, element('input', {type: 'checkbox'}), element('span', {}, text('strong', spec.label || key)));
        const input = option.querySelector('input');
        input.checked = !!value;
        input.onchange = () => setPlugin(plugin, {settings: {[key]: input.checked}});
        box.append(option);
      } else {
        // a secret comes back encrypted from the host: hide it, and typing a new one replaces it
        const type = spec.type === 'number' ? 'number' : SECRET_SETTING.test(key) ? 'password' : 'text';
        const row = field(spec.label || key, String(value), v => setPlugin(plugin, {settings: {[key]: spec.type === 'number' ? Number(v) : v}}), {type});
        // the stored form is not text to edit: the first key press clears it, or the new secret would be added to its end
        if (type === 'password') row.querySelector('input')?.addEventListener('beforeinput', event => { if (/^\$\((dpapi|keyring):/.test(event.target.value)) event.target.value = ''; });
        box.append(row);
      }
    }
    list.append(box);
  }
  for (const problem of problems) list.append(text('p', problem, 'error'));
}
const SECRET_SETTING = /token|secret|password|api.?key/i;  // as import_review.py
const PLUGIN_RIGHTS = {vars: 'set values shown on keys (names starting with the plugin id)', press: 'press keys',
  feedback: 'flash keys green or red', state: 'change the state of keys', notify: 'show short messages on the panel',
  events: 'read key presses, page changes and its commands',
  read: 'read the panel state and all values'};
/* Ask once per plugin id, version, command and permissions before it first runs: a changed manifest may ask for more under the same version. */
async function pluginConsent(plugin) {
  let given = {};
  try { given = JSON.parse(localStorage.getItem('tessera-plugin-consent') || '{}'); } catch {}
  const seal = JSON.stringify([plugin.version, plugin.permissions, plugin.command || []]);
  if (given[plugin.id] === seal) return true;
  const rights = plugin.permissions.map(name => `• ${PLUGIN_RIGHTS[name] || name}`).join('\n') || '• nothing in Tessera';
  if (!await confirmDialog(`Turn on ${plugin.name} ${plugin.version}?`, `In Tessera it may:\n${rights}\n\nIt runs this program: ${(plugin.command || []).join(' ')}\n\n`
    + 'The program runs with your own user rights: it can use the network and read your files. Only turn it on if you trust where it came from.',
    {ok: 'Turn on'})) return false;
  try { localStorage.setItem('tessera-plugin-consent', JSON.stringify({...given, [plugin.id]: seal})); } catch {}
  return true;
}
function setPlugin(plugin, change) {
  mutate(() => {
    config.plugins ??= {};
    const entry = config.plugins[plugin.id] ??= {enabled: false, settings: {}};
    if ('enabled' in change) entry.enabled = change.enabled;
    // the fields show the manifest defaults, and the plugin gets only what is stored, so the defaults are stored too
    const defaults = Object.entries(plugin.settings || {}).filter(([, spec]) => spec.default !== undefined).map(([key, spec]) => [key, spec.default]);
    entry.settings = {...Object.fromEntries(defaults), ...entry.settings, ...change.settings};
  }, false);
}
$('#plugins-open').onclick = () => openPlugins().catch(showError);
$('#plugins-close').onclick = () => $('#plugins-dialog').close();
$('#backups-open').onclick = () => openBackups().catch(showError);
$('#backup-close').onclick = () => $('#backup-dialog').close();
$('#display-open').onclick = displaySettings;
$('#test-close').onclick = () => $('#test-dialog').close();
$('#iconify-search').onclick = () => iconifySearch().catch(showError);
$('#iconify-query').addEventListener('keydown', event => { if (event.key === 'Enter') { event.preventDefault(); iconifySearch().catch(showError); } });


/* The readings the panel's status screen can show (chosen on that screen in the rail). */
const PANEL_STATS = [['cpu_load', 'CPU load'], ['cpu_temp', 'CPU temperature'], ['ram', 'RAM'], ['disk', 'Disk'], ['gpu_load', 'GPU load'], ['gpu_temp', 'GPU temperature'], ['vram', 'Video memory'], ['net_down', 'Download speed'],
  ['net_up', 'Upload speed'], ['uptime', 'Uptime'], ['cpu_clock', 'CPU clock'], ['cpu_power', 'CPU power'], ['gpu_power', 'GPU power'], ['gpu_clock', 'GPU clock'], ['gpu_fan', 'GPU fan'], ['fps', 'FPS'],
  ['cpu_core_max', 'Busiest CPU core'], ['cpu_volt', 'CPU voltage'], ['gpu_volt', 'GPU voltage'], ['gpu_hotspot', 'GPU hot spot']];
/* How many readings the panel shows (statsMax, up to the host's twelve). The host keeps the panel it last saw while it is
 * unplugged, and reports none until a panel has answered (a stopped host reports none either). Eight when unknown. */
function panelStatsKnown() {
  const most = dashboard.device?.stats_max;
  return Number.isInteger(most) && most > 0;
}
function panelStatsMax() {
  return panelStatsKnown() ? Math.min(dashboard.device.stats_max, 12) : 8;
}
/* Every 1.x editor saved its default eight whenever another panel setting changed, so that list in that order is no
 * choice, and neither is an empty list (cockpit.saved_stats has the same rules). A pick of exactly those eight is saved
 * in reverse order to stay a pick: the panel shows them in screen order whatever the order of the list. */
const LEGACY_DEFAULT_STATS = PANEL_STATS.slice(0, 8).map(s => s[0]);
function savedStats() {
  const stats = config?.panel?.stats;
  return Array.isArray(stats) && stats.length && stats.join() !== LEGACY_DEFAULT_STATS.join() ? stats : null;
}

/* Getting started: a live checklist on a first run. The host keeps the flags (setup-state), so a starter deck
   still counts as new; the status poll ticks the steps. More → Getting started opens it again. */
const WELCOME_CLOSED = 'tessera-welcome-closed';  // the older browser-only flag, read once to carry it over
let setup = {welcome_done: true}, welcomeOpen = false, welcomeSnapshot = '', welcomeShown = '', pressBaseline = null, pressedLabel = '';
function setupDone(changes) { Object.assign(setup, changes); api('command/setup-done', changes).catch(showError); }
function firmwareOlder(firmware, host) {
  const a = String(firmware || '').split('.').map(Number), b = String(host || '').split('.').map(Number);
  for (let i = 0; i < 3; i++) if ((a[i] || 0) !== (b[i] || 0)) return (a[i] || 0) < (b[i] || 0);
  return false;
}
/* [done, title, what to do or what happened, optional [label, action]] per step, in order. */
const WELCOME_SHORT = ['Host', 'Panel', 'Firmware', 'Add a key', 'Press it'];  // chip names; the step to do now shows its full name
function welcomeSteps() {
  const d = dashboard || {}, device = d.device || {}, firmware = () => openFirmware().catch(showError);
  const older = device.connected && device.firmware && firmwareOlder(device.firmware, d.host_version);
  return [
    [!!d.running, 'Host running', d.running ? 'The USB host is running on this PC.' : 'The USB host is not running, so the panel cannot connect.',
      ['Start host', () => $('#host-toggle').click()]],
    [!!device.connected, 'Panel connected', device.connected ? `Connected${device.port ? ' on ' + device.port : ''}.` : 'Plug in the panel. A new panel needs its firmware first.',
      ['Install firmware …', firmware]],
    [!!device.connected && !older, 'Firmware up to date', !device.connected ? 'Checked once the panel is connected.'
      : older ? `The panel has ${device.firmware}; Tessera is ${d.host_version}.` : `The panel runs firmware ${device.firmware || 'that fits this version'}.`,
      device.connected && ['Update firmware …', firmware]],
    [!!setup.key_edited, 'Put an action on a key', setup.key_edited ? 'You changed a key.' : 'Click an action in the list on the right: it makes a new key on the selected empty slot or the first free one. Drop it on a key to add a step.'],
    [!!setup.key_pressed, 'Press it on the panel', setup.key_pressed ? `${pressedLabel || 'Your key'} worked.` : 'Press a key on the panel. This ticks off when the PC gets the press.']];
}
/* The first press that reaches the PC is the moment it all works: say so and light up that key. */
function notePress() {
  const last = dashboard?.device?.last_action;
  if (pressBaseline === null) { pressBaseline = last?.at || 0; return; }
  if (!last || last.at <= pressBaseline) return;
  pressBaseline = last.at;
  if (!last.ok || setup.welcome_done && !welcomeOpen || setup.key_pressed) return;
  pressedLabel = last.label || '';
  setupDone({key_pressed: true});
  toast(`✓ It works: ${pressedLabel || 'the key'} ran on this PC.`);
  if (dashboard.device.profile === profile && dashboard.device.page === page) {
    const tile = $(`#deck-grid [data-slot="${last.id}"]`);
    if (tile) { tile.classList.add('first-press'); setTimeout(() => tile.classList.remove('first-press'), 4000); }
  }
}
function renderWelcome() {
  notePress();
  if (!welcomeOpen) return;
  if (!setup.key_edited && welcomeSnapshot && JSON.stringify(config.profiles) !== welcomeSnapshot) setupDone({key_edited: true});
  const steps = welcomeSteps(), active = steps.findIndex(step => !step[0]), shown = JSON.stringify(steps.map(step => step.slice(0, 3)));
  if (shown === welcomeShown) return;  // unchanged: keep the buttons, and the focus on them
  welcomeShown = shown;
  $('#welcome-intro').textContent = active < 0 ? 'You are all set. Close this card when you like; More → Getting started brings it back.'
    : 'Five steps get your panel working; each one ticks itself off.';
  // One row of numbered steps, then the step to do now with its button: the card stays short, so the deck stays in view.
  $('#welcome-steps').replaceChildren(...steps.map(([done, title, detail], index) => element('li',
    {class: done ? 'done' : index === active ? 'active' : '', 'aria-current': index === active ? 'step' : null, title: `${title}: ${detail}`},
    element('span', {class: 'welcome-mark', 'aria-hidden': 'true', text: done ? '✓' : String(index + 1)}),
    element('div', {class: 'welcome-step-text'}, text('b', index === active ? title : WELCOME_SHORT[index] || title)))));
  let now = $('#welcome-now');
  if (!now) { now = element('div', {id: 'welcome-now', class: 'welcome-now', 'aria-live': 'polite'}); $('#welcome-steps').after(now); }
  const [, , detail, action] = steps[active] || [];
  now.hidden = active < 0;
  now.replaceChildren(...(active < 0 ? [] : [text('span', detail), action ? button(action[0], action[1], 'primary') : null].filter(Boolean)));
}
async function showWelcome(force) {
  if (force !== true) {
    try { setup = await api('command/setup-state', {}); } catch { setup = {welcome_done: true}; }  // an older host: no card
    let closed = false;
    try { closed = localStorage.getItem(WELCOME_CLOSED) === '1'; } catch {}
    if (closed && !setup.welcome_done) setupDone({welcome_done: true});
  }
  welcomeOpen = force === true || !setup.welcome_done;
  $('#welcome').hidden = !welcomeOpen;
  if (!welcomeOpen) return;
  welcomeSnapshot = welcomeSnapshot || JSON.stringify(config.profiles);
  welcomeShown = '';
  renderWelcome();
  if (force === true) { $('#welcome').scrollIntoView({block: 'nearest'}); $('#welcome-close').focus(); }
}
$('#welcome-close').onclick = () => { $('#welcome').hidden = true; welcomeOpen = false; if (!setup.welcome_done) setupDone({welcome_done: true}); $(`[data-slot="${selected}"]`)?.focus(); };
$('#welcome-open').onclick = () => showWelcome(true);
$('#welcome-template').onclick = () => openGallery();
$('#welcome-test').onclick = () => testButton(selected).catch(showError);

// Everything is defined now: start the editor.
start().then(showWelcome).catch(error=>{setSaveState('The editor could not start',error.message);startError=error.message;renderStatusBar();});

/* Templates, shown as they will look on the panel, then added: a ready-made page (Meetings, Coding, Media, Browser, OBS,
   Farming Simulator), or in profile mode a whole profile (its first page is the preview). */
let galleryChoice = 0, galleryMode = 'page';
function galleryTemplates() {
  if (galleryMode === 'profile') return (actionCatalog.templates || []).map(template => {
    const made = editProfile(clone(template.profile), viewGrid), first = Object.keys(made.pages || {})[0];
    return {name: template.name, description: template.description, made, pages: Object.keys(made.pages || {}).length,
      page: first ? made.pages[first] : [], grid: made._grids?.work || viewGrid};
  });
  return [...(actionCatalog.page_templates || []), {name: 'Empty page', description: 'Start with nothing', page: []}].map(template =>
    ({...template, page: regrid(clone(template.page), GRID_DEFAULT, workGrid()) || clone(template.page), grid: workGrid()}));  // made for 6 x 3
}
let galleryShown = [];
function showGallery(index) {
  galleryChoice = index;
  const template = galleryShown[index], g = template.grid, placed = new Map(template.page.map(key => [key.id, key]));
  $('#gallery-name').textContent = template.name;
  $('#gallery-desc').textContent = template.description;
  $('#gallery-grid').style.setProperty('--cols', g[0]);
  const covered = new Set(template.page.flatMap(key => Array.from({length: (key.span || 1) - 1}, (_, n) => key.id + n + 1)));
  $('#gallery-grid').replaceChildren(...Array.from({length: gridKeys(g)}, (_, slot) => slot + 1).filter(slot => !covered.has(slot)).map(slot => {
    const key = placed.get(slot);
    return element('div', {class: 'gallery-key' + (key ? '' : ' empty'), style: (key ? `--c:${key.color};` : '') + (key?.span > 1 ? `grid-column:span ${key.span}` : '')}, ...(key ? [iconVisual(key.icon, key.color, 'gallery-icon'), text('span', key.label)] : []));
  }));
  const used = template.page.length;
  $('#gallery-info').textContent = (template.pages > 1 ? `${template.pages} pages. The first: ` : '') + (used ? `${used} keys, ${gridKeys(g) - used} free.` : `${gridKeys(g)} free keys.`);
  [...$('#gallery-list').children].forEach((item, i) => item.setAttribute('aria-selected', String(i === index)));
}
function openGallery(mode = 'page') {
  galleryMode = mode === 'profile' ? 'profile' : 'page';
  galleryShown = galleryTemplates();
  if (!galleryShown.length) return toast('No templates are available.');
  document.querySelectorAll('.more-menu').forEach(menu => { menu.hidden = true; });
  const profiles = galleryMode === 'profile';
  $('#gallery-title').textContent = profiles ? 'Profile from a template' : 'Page from a template';
  $('#gallery-add').textContent = profiles ? 'Add as new profile' : 'Add as new page';
  $('#gallery-dialog .hint').textContent = profiles ? 'Pick a template to see its first page, then add it. Your profiles are kept, and you can change every key afterwards.'
    : 'Pick a template to see the page, then add it. You can change every key afterwards.';
  $('#gallery-list').replaceChildren(...galleryShown.map((template, index) =>
    element('button', {class: 'gallery-item', role: 'option', type: 'button', onclick: () => showGallery(index)}, text('strong', template.name), text('small', template.description))));
  showGallery(0);
  $('#gallery-dialog').showModal();
}
function addGalleryPage() {
  const template = galleryShown[galleryChoice];
  if (galleryMode === 'profile') {
    let name = template.name, suffix = 2;
    while (config.profiles[name]) name = `${template.name} ${suffix++}`;
    mutate(() => { config.profiles[name] = template.made; profile = name; page = Object.keys(template.made.pages)[0]; selected = 1; editState = 0; });
    $('#gallery-dialog').close();
    renderAll();
    return toast(`Profile “${name}” was added.`);
  }
  const pages = config.profiles[profile].pages;
  let name = template.name, suffix = 2;
  while (pages[name]) name = `${template.name} ${suffix++}`;
  const keys = template.page;
  mutate(() => { pages[name] = keys; page = name; selected = keys[0]?.id || 1; });
  $('#gallery-dialog').close();
  renderAll();
  toast(`Page “${name}” was added.`);
}
$('#gallery-open').onclick = () => openGallery('page');
$('#gallery-close').onclick = () => $('#gallery-dialog').close();
$('#gallery-add').onclick = addGalleryPage;

/* The rail: the same four screens as the panel. Keys is the editor you know; the other three show what the panel
   shows, live, and let you choose what goes on them. */
const RAIL = [
  ['keys', 'Keys', '<rect width="7" height="7" x="3" y="3" rx="1"/><rect width="7" height="7" x="14" y="3" rx="1"/><rect width="7" height="7" x="14" y="14" rx="1"/><rect width="7" height="7" x="3" y="14" rx="1"/>'],
  ['t3', 'T3 Code', '<path d="M12 8V4H8"/><rect width="16" height="12" x="4" y="8" rx="2"/><path d="M2 14h2M20 14h2M15 13v2M9 13v2"/>'],
  ['mixer', 'Mixer', '<line x1="4" x2="4" y1="21" y2="14"/><line x1="4" x2="4" y1="10" y2="3"/><line x1="12" x2="12" y1="21" y2="12"/><line x1="12" x2="12" y1="8" y2="3"/><line x1="20" x2="20" y1="21" y2="16"/><line x1="20" x2="20" y1="12" y2="3"/><line x1="2" x2="6" y1="14" y2="14"/><line x1="10" x2="14" y1="8" y2="8"/><line x1="18" x2="22" y1="16" y2="16"/>'],
  ['status', 'Status', '<path d="M22 12h-4l-3 9L9 3l-3 9H2"/>'],
  ['discord', 'Discord', '<path d="M3 17v-5a9 9 0 0 1 18 0v5M3 13h4v7H3zM17 13h4v7h-4z"/>'],
  ['couch', 'Couch', '<path d="M5 12V6Q5 4 7 4H17Q19 4 19 6V12M5 14V12A2 2 0 0 0 1 12V18H23V12A2 2 0 0 0 19 12V14ZM5 18V20M19 18V20"/>'],
  ['spotify', 'Spotify', '<path d="M9 18V5l12-2v13"/><circle cx="6" cy="18" r="3"/><circle cx="18" cy="16" r="3"/>'],
  ['todo', 'To-do', '<rect x="3" y="5" width="6" height="6" rx="1"/><path d="m3 17 2 2 4-4"/><path d="M13 6h8"/><path d="M13 12h8"/><path d="M13 18h8"/>']
];
/* A rail nobody chose shows the first four screens; the to-do list joins when it is set up (cockpit.DEFAULT_SCREENS). */
const DEFAULT_SCREENS = ['keys', 't3', 'mixer', 'status'];
let editorView = 'keys';
/* The T3 Code page: what the user typed survives the status poll's redraws, and the sign-in waits for the pasted address. */
const t3Draft = {url: null, paste: '', address: '', busy: false};
/* One T3 Code command; `done(state)` runs before the page is drawn again, and the focus goes back to `focus`. */
async function t3Do(command, data = {}, done = () => {}, focus = '') {
  if (t3Draft.busy) return;
  const back = document.activeElement?.id || '';
  let failed = false;
  t3Draft.busy = true; renderScreen();
  try {
    const state = await api('command/' + command, data);
    dashboard.t3 = {...(dashboard.t3 || {}), ...state};
    done(state);
  } catch (error) { showError(error); failed = true; }
  finally {
    t3Draft.busy = false; lastScreenLive = ''; renderScreen();
    // After a refusal the field the user was in gets the focus back, to correct it; otherwise `focus`, if given
    const target = failed ? back : focus;
    if (target) document.getElementById(target)?.focus();
  }
}
$('#t3-open').onclick = () => { document.querySelectorAll('.more-menu').forEach(menu => { menu.hidden = true; }); setEditorView('t3'); };
$('#discord-open').onclick = () => { document.querySelectorAll('.more-menu').forEach(menu => { menu.hidden = true; }); setEditorView('discord'); };
$('#spotify-open').onclick = () => { document.querySelectorAll('.more-menu').forEach(menu => { menu.hidden = true; }); setEditorView('spotify'); };
$('#todo-open').onclick = () => { document.querySelectorAll('.more-menu').forEach(menu => { menu.hidden = true; }); setEditorView('todo'); };
const OLD_SCREENS = {agents: 't3'};  // the agents screen became the T3 screen (2026-12); cockpit.OLD_SCREENS on the host
function panelChoice() {
  const panel = config?.panel || {};
  const screens = Array.isArray(panel.screens) ? [...new Set(panel.screens.map(id => OLD_SCREENS[id] || id))] : undefined;
  return {apps: [], mic: true, ...panel, ...(screens ? {screens} : {}),
          stats: savedStats() ?? PANEL_STATS.slice(0, panelStatsMax()).map(s => s[0])};
}
function savePanel(change) {
  const label = document.activeElement?.getAttribute?.('aria-label');
  // The default readings follow the connected panel, so they are saved only once the user picks some.
  mutate(() => { const {stats, ...rest} = panelChoice(); config.panel = {...rest, ...(savedStats() ? {stats} : {}), ...change}; });
  renderScreen();
  if (typeof label === 'string') document.querySelector(`#screens-view [aria-label="${CSS.escape(label)}"]`)?.focus();  // the screen was redrawn under the control
}
/* Every screen but Keys can be hidden from the sidebar, here and on the panel, and put back. Its settings stay. */
const screensShown = () => { const ids = panelChoice().screens || DEFAULT_SCREENS; return ids.includes('keys') ? ids : ['keys', ...ids]; };
function showOnSidebar(id, on) {
  const shown = screensShown(), name = RAIL.find(r => r[0] === id)[1];
  if (on && shown.length + (panelChoice().shortcuts || []).length >= 7) { toast(`The sidebar has room for seven. Hide something to show ${name}.`); railSettings(); return; }
  savePanel({screens: on ? [...shown.filter(item => item !== id), id] : shown.filter(item => item !== id)});
  if (!on && editorView === id) setEditorView('keys');
  renderRail(); renderScreen();
  toast(on ? `${name} is on the sidebar.` : `${name} is hidden. Bring it back with + in the sidebar.`, true);
}
let railShown = '';
function renderRail() {
  const waiting = (dashboard.t3?.waiting || 0) > 0;
  const choice = panelChoice();
  const shortcuts = (choice.shortcuts || []).filter(s => s.type === 'actions' || config?.profiles?.[s.profile]?.pages?.[s.page]);
  const shown = JSON.stringify([waiting, editorView, choice.screens, shortcuts, packIcons.size]);  // the status poll calls this every 1.5 s
  if (shown === railShown) return;
  railShown = shown;
  $('#rail').replaceChildren(
    element('span', {class: 'rail-logo', 'aria-hidden': 'true'}),
    ...((ids => (ids.includes('keys') ? ids : ['keys', ...ids]).map(id => RAIL.find(r => r[0] === id)).filter(Boolean))(choice.screens || DEFAULT_SCREENS)).map(([id, name, path]) => {
      const item = element('button', {class: 'rail-item' + (editorView === id ? ' on' : ''), type: 'button', title: name, 'aria-label': name, 'aria-pressed': String(editorView === id), onclick: () => setEditorView(id)});
      item.innerHTML = `<svg viewBox="0 0 24 24" aria-hidden="true">${path}</svg>`;
      if (id === 't3' && waiting && editorView !== 't3') item.append(element('u', {class: 'rail-dot'}));
      if (id === 'keys') return item;
      return element('span', {class: 'rail-spot'}, item, element('button', {class: 'rail-hide', type: 'button', title: `Hide ${name} from the sidebar`, 'aria-label': `Hide ${name} from the sidebar`, onclick: () => showOnSidebar(id, false)}, '✕'));
    }),
    ...(shortcuts.length ? [element('span', {class: 'rail-sep'})] : []),
    ...shortcuts.map(shortcut => {
      const runs = shortcut.type === 'actions';
      const label = runs ? `${shortcut.label || 'Steps'}: runs on the panel` : `${shortcut.profile} › ${shortcut.page}`;
      const item = element('button', {class: 'rail-item', type: 'button', title: label, 'aria-label': label, onclick: () => {
        if (runs) return railSettings();  // steps run from the panel; here the shortcut opens its settings
        showPage(shortcut.profile, shortcut.page); setEditorView('keys'); renderAll(); syncPanel();  // like a page tab
      }}, shortcutIcon(shortcut.icon));
      return item;
    }),
    (() => {
      const add = element('button', {class: 'rail-item rail-add', type: 'button', title: 'Sidebar: show, hide and arrange screens, and add page shortcuts', 'aria-label': 'Customize the sidebar', onclick: () => railSettings()});
      add.innerHTML = '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M5 12h14"/><path d="M12 5v14"/></svg>';
      return add;
    })());
}
function setEditorView(id) {
  if (id === 'discord' && editorView !== 'discord' && !discordSaving && !discordPendingEdits) { discordDraft = null; discordPick = null; }
  editorView = id;
  $('#deck-view').hidden = id !== 'keys';
  $('#screens-view').hidden = id === 'keys';
  renderRail();
  renderScreen();
}
/* The lane states t3_link.STATES sends, in words and as the card's colour. */
const T3_STATE = {w: ['Waiting for you', 'waiting'], r: ['Working', 'working'], d: ['Done', 'done'], f: ['Failed', 'failed'], s: ['Stopped', 'stopped'], i: ['Idle', 'idle']};
function t3Screen(head) {
  const t3 = dashboard.t3 || {}, busy = t3Draft.busy, signedIn = Boolean(t3.signed_in), hostRunning = dashboard.running !== false;
  if (t3Draft.url === null && dashboard.t3) t3Draft.url = t3.url || '';
  const url = element('input', {type: 'text', id: 't3-url', value: t3Draft.url ?? '', placeholder: 'http://zima:3773', spellcheck: 'false', autocomplete: 'off', 'aria-label': 'T3 Code address', oninput: event => { t3Draft.url = event.target.value; },
    onkeydown: event => { if (event.key === 'Enter') { event.preventDefault(); saveUrl(); } }});
  const saveUrl = () => t3Do('t3-address', {url: t3Draft.url}, state => { t3Draft.url = state.url; toast(!state.url ? 'The T3 Code address was removed.' : state.signed_in ? 'Saved.' : 'Saved. Now sign in.'); });
  const address = element('div', {class: 'screen-card t3-card'},
    element('div', {}, text('strong', 'T3 Code address'), text('small', 'Where T3 Code runs, for example http://zima:3773. Another address signs you out.')),
    element('div', {class: 't3-row'}, url, element('button', {type: 'button', class: 'outline', text: 'Save', disabled: busy, onclick: saveUrl})));
  let status, actions;
  if (!t3.url) { status = 'Enter the address first.'; actions = []; }
  else if (t3.pending) {
    status = 'Waiting for your approval in the browser.';
    actions = [button('Cancel', () => t3Do('t3-cancel', {}, () => { t3Draft.paste = ''; t3Draft.address = ''; }), 'outline')];
  } else if (!signedIn) { status = 'Not signed in. The panel’s T3 screen asks you to sign in here.'; actions = [element('button', {type: 'button', class: 'primary', text: 'Sign in …', disabled: busy, onclick: () => t3Do('t3-sign-in', {}, state => { t3Draft.address = state.address || ''; t3Draft.paste = ''; }, 't3-paste')})]; }
  else {
    status = !hostRunning ? 'Signed in. Start the host to show your threads on the panel.' : t3.connected ? 'Signed in and connected.' : t3.problem ? 'Signed in, but: ' + t3.problem : 'Signed in. Connecting …';
    actions = [button('Sign out', () => askDialog('Sign out of T3 Code?', 'The panel’s T3 screen stops showing your threads until you sign in again.', {ok: 'Sign out', danger: true}).then(ok => ok && t3Do('t3-sign-out', {}, () => toast('Signed out of T3 Code.'))), 'outline')];
  }
  const sign = element('div', {class: 'screen-card t3-card lane-' + (!t3.url ? 'off' : t3.pending ? 'waiting' : signedIn && t3.problem ? 'failed' : signedIn && t3.connected ? 'working' : 'idle')},
    element('div', {}, text('strong', 'Sign-in'), element('small', {role: 'status', id: 't3-status', text: status})), element('div', {class: 't3-row'}, ...actions));
  const steps = [];
  if (t3.pending) {
    const paste = element('input', {type: 'text', id: 't3-paste', value: t3Draft.paste, placeholder: 'http://127.0.0.1:…/t3-callback?code=…', spellcheck: 'false', autocomplete: 'off', 'aria-label': 'The address the browser shows after approving', oninput: event => { t3Draft.paste = event.target.value; },
      onkeydown: event => { if (event.key === 'Enter') { event.preventDefault(); finish(); } }});
    const finish = () => t3Do('t3-finish', {address: t3Draft.paste.trim()}, () => { t3Draft.paste = ''; t3Draft.address = ''; toast('Signed in to T3 Code.'); });
    const again = t3Draft.address ? element('a', {href: t3Draft.address, target: '_blank', rel: 'noopener noreferrer', text: 'open the approval page'}) : null;
    steps.push(element('div', {class: 'screen-card t3-card t3-steps'},
      element('ol', {},
        element('li', {}, 'In the browser page that opened, approve Tessera. No page? ', again || 'Press Cancel and sign in again.'),
        element('li', {}, 'The browser then shows an address starting with http://127.0.0.1. Copy all of it.'),
        element('li', {}, 'Paste it here and press Finish.')),
      element('div', {class: 't3-row'}, paste, element('button', {type: 'button', class: 'primary', text: 'Finish', disabled: busy, onclick: finish}))));
  }
  const lanes = (t3.lanes || []).map(lane => {
    const [word, cls] = T3_STATE[lane.s] || ['', 'idle'];
    return element('div', {class: 'screen-card t3-lane lane-' + cls},
      element('div', {}, text('strong', lane.n || 'Untitled'), text('small', [lane.p, lane.x].filter(Boolean).join(' · '))),
      element('div', {class: 't3-when'}, text('b', word), lane.at ? text('small', lane.at) : null));
  });
  const threads = signedIn && t3.connected
    ? [text('h3', 'Threads on the panel'), ...(lanes.length ? lanes : [text('p', 'No thread is working, waiting or finished in the last few hours.', 'hint')]), text('p', 'Answer questions, send a quick reply or stop a thread on the panel.', 'hint')]
    : [];
  return [...head('T3 Code', 'The panel’s T3 screen shows your T3 Code threads: who works, who waits for you, and their questions.'), address, sign, ...steps, ...threads];
}
/* Up to three voice channels to join from the panel, picked from the user's servers (the host asks Discord desktop).
 * Saved as lines of a short name and the channel's id. */
let discordPick = null;  /* the open picker: {servers, server, channels, busy, problem} */
const DISCORD_NAME_MAX = 22;
const discordLines = () => discordDraft.channels.split('\n').map(line => line.trim()).filter(Boolean)
  .map(line => ({name: line.slice(0, line.lastIndexOf(' ')), id: line.slice(line.lastIndexOf(' ') + 1)}));
function setDiscordLines(rows) { discordDraft.channels = rows.map(row => row.name + ' ' + row.id).join('\n'); }
async function browseDiscord(server) {
  const pick = discordPick = {...(discordPick || {}), server: server || '', channels: null, busy: true, problem: ''};
  renderScreen();
  try {
    const answer = await api('command/discord-browse', server ? {server} : {});
    if (discordPick !== pick) return;
    if (server) pick.channels = answer.channels; else pick.servers = answer.servers;
  } catch (error) {
    if (discordPick !== pick) return;
    pick.problem = error.message;
  }
  pick.busy = false;
  renderScreen();
}
function discordShortcuts() {
  const rows = discordLines(), pick = discordPick;
  const rename = (index, name) => { const list = discordLines(); list[index].name = name; setDiscordLines(list); };
  const chosen = rows.map((row, index) => element('div', {class: 't3-row discord-channel'},
    element('input', {type: 'text', value: row.name, maxlength: DISCORD_NAME_MAX, 'aria-label': `Name on the panel for channel ${index + 1}`, autocomplete: 'off',
      oninput: event => rename(index, event.target.value.trim() || row.name),  /* at once: a save that ends draws the page again */
      onchange: event => { event.target.value = event.target.value.trim() || row.name; }}),
    button('Remove', () => { setDiscordLines(discordLines().filter((_, at) => at !== index)); renderScreen(); }, 'outline')));
  const select = (label, first, options, value, change) => element('select', {'aria-label': label, disabled: options ? null : '', onchange: change},
    element('option', {value: '', text: first}), ...(options || []).map(item => element('option', {value: item.id, text: item.name, ...(item.id === value ? {selected: ''} : {})})));
  let picker;
  if (rows.length >= 3) picker = text('small', 'The panel has room for three. Remove one to choose another.');
  else if (!pick) picker = button('Choose a voice channel …', () => browseDiscord(), 'outline');
  else picker = element('div', {class: 't3-row'},
    pick.servers ? select('Server', 'Choose a server', pick.servers, pick.server, event => event.target.value && browseDiscord(event.target.value)) : null,
    pick.channels ? select('Voice channel', pick.channels.length ? 'Choose a voice channel' : 'No voice channels here',
      pick.channels.filter(item => !rows.some(row => row.id === item.id)), '', event => {
        const item = pick.channels.find(channel => channel.id === event.target.value);
        if (!item) return;
        const name = [...item.name.replace(/\s+/g, ' ').trim()].slice(0, DISCORD_NAME_MAX).join('').trim() || 'Voice';
        setDiscordLines([...discordLines(), {name, id: item.id}]); discordPick = null; renderScreen();
      }) : null,
    pick.busy ? text('small', 'Asking Discord …') : null,
    pick.problem ? text('small', pick.problem, 'warn') : null,
    pick.problem ? button('Try again', () => browseDiscord(pick.server), 'outline') : null,
    button('Cancel', () => { discordPick = null; renderScreen(); }, 'outline'));
  return element('div', {class: 'screen-card t3-card'},
    element('div', {}, text('strong', 'Voice shortcuts'), text('small', 'Up to three voice channels to join from the panel. Connect to Discord first, choose them here, then press Save.')),
    element('div', {class: 'discord-channels'}, ...chosen, picker));
}
/* The Discord voice page: OAuth application, quick-join channels, and connection state. */
let discordDraft, discordSaving = false, discordPendingEdits = false;
/* What is typed while the save runs stays: only the fields that still hold what was sent take the saved value. */
async function saveDiscord(extra = {}) {
  if (discordSaving) return;
  const sent = {...discordDraft}, pick = discordPick;
  discordSaving = true; renderScreen();
  try {
    const saved = await api('command/discord-setup', {...sent, ...extra});
    const state = dashboard.discord = {...(dashboard.discord || {}), ...(extra.disconnect ? {client_id: '', channels: ''} : {}), ...saved};
    const stored = {client_id: state.client_id || '', secret: '', channels: state.channels || ''};
    for (const key of Object.keys(stored)) if (discordDraft[key] === sent[key]) discordDraft[key] = stored[key];
    discordPendingEdits = Object.keys(stored).some(key => discordDraft[key] !== stored[key]);
    if (discordPick === pick) discordPick = null;
    const choice = panelChoice(), screens = choice.screens || DEFAULT_SCREENS;
    if (!extra.disconnect && !screens.includes('discord')) {
      if (screens.length + (choice.shortcuts || []).length < 7) savePanel({screens: [...screens, 'discord']});
      else toast('Make room for Discord under Customize the sidebar.');
    }
  } catch (error) { discordPendingEdits = true; showError(error); }
  finally { discordSaving = false; if (editorView === 'discord') renderScreen(); }
}
function discordScreen(head) {
  if (!dashboard.discord && !discordDraft) return head('Discord voice', 'Waiting for Discord settings…');
  const state = dashboard.discord || {};
  discordDraft ??= {client_id: state.client_id || '', secret: '', channels: state.channels || ''};
  const field = (key, title, type = 'text') => element('input', {
    type, value: discordDraft[key], placeholder: title, 'aria-label': title, autocomplete: 'off',
    oninput: e => { discordDraft[key] = e.target.value; }
  });
  const action = (label, extra, style) => { const item = button(label, () => saveDiscord(extra), style); item.disabled = discordSaving; return item; };
  const card = (title, detail, ...controls) => element('div', {class: 'screen-card t3-card'},
    element('div', {}, text('strong', title), text('small', detail)), element('div', {class: 't3-row'}, ...controls));
  return [...head('Discord voice', 'Start the host and Discord desktop. Approve access in Discord when prompted.'),
    card('Discord Developer Portal', 'Create an application. Add http://localhost as an OAuth2 redirect. For an unapproved app, add your account as an RPC tester.',
      field('client_id', 'Application ID'), field('secret', state.client_id ? 'Saved secret' : 'Client secret', 'password')),
    discordShortcuts(),
    card('Connection', dashboard.running === false ? 'Start the host to connect.' : state.status || 'Save to connect.',
      action('Save', {}, 'primary'), ...(state.client_id ? [
        action('Reauthorize', {authorize: true}, 'outline'),
        action('Disconnect', {disconnect: true}, 'outline')] : []))];
}

/* The Spotify page: the user's own Client ID (there is no secret), and the sign-in in the browser. */
const spotifyDraft = {id: null, busy: false, address: '', addScreen: false};
async function spotifyDo(command, data = {}, done = () => {}) {
  if (spotifyDraft.busy) return;
  spotifyDraft.busy = true; renderScreen();
  try {
    const state = await api('command/' + command, data);
    dashboard.spotify = {...(dashboard.spotify || {}), ...state};
    done(state);
  } catch (error) { showError(error); }
  finally { spotifyDraft.busy = false; lastScreenLive = ''; renderScreen(); }
}
function addSpotifyScreen() {
  const choice = panelChoice(), screens = choice.screens || DEFAULT_SCREENS;
  if (screens.includes('spotify')) return;
  if (screens.length + (choice.shortcuts || []).length >= 7) { toast('Signed in. There is no room left beside the other screens: hide one to show Spotify.'); return; }
  savePanel({screens: [...screens, 'spotify']});
  toast('Signed in. The panel now has a Spotify button.');
}
function spotifyScreen(head) {
  const spotify = dashboard.spotify || {}, busy = spotifyDraft.busy, signedIn = Boolean(spotify.signed_in), hostRunning = dashboard.running !== false;
  if (spotifyDraft.id === null && dashboard.spotify) spotifyDraft.id = spotify.client_id || '';
  if (signedIn && spotifyDraft.addScreen) { spotifyDraft.addScreen = false; addSpotifyScreen(); }
  const redirect = spotify.redirect || 'http://127.0.0.1:8000/spotify-callback';
  const id = element('input', {type: 'text', id: 'spotify-client-id', value: spotifyDraft.id ?? '', placeholder: '32 letters and digits', spellcheck: 'false', autocomplete: 'off', 'aria-label': 'Spotify Client ID', oninput: event => { spotifyDraft.id = event.target.value; }});
  const client = element('div', {class: 'screen-card t3-card'},
    element('div', {}, text('strong', '1. Your Spotify app'), element('small', {}, 'In the ', element('a', {href: 'https://developer.spotify.com/dashboard', target: '_blank', rel: 'noopener noreferrer', text: 'Spotify dashboard'}),
      ', create an app with the Web API and this redirect address. Then paste its Client ID here. You need Spotify Premium.')),
    element('div', {class: 't3-row'}, text('code', redirect), button('Copy', () => navigator.clipboard.writeText(redirect).then(() => toast('Copied.'), () => toast('Select the address and copy it.')), 'outline')),
    element('div', {class: 't3-row'}, id, element('button', {type: 'button', class: 'outline', text: 'Save', disabled: busy, onclick: () => spotifyDo('spotify-client', {client_id: spotifyDraft.id}, state => toast(state.signed_in ? 'Saved.' : 'Saved. Now sign in.'))})));
  let status, actions;
  const start = label => element('button', {type: 'button', class: 'primary', text: label, disabled: busy, onclick: () => spotifyDo('spotify-sign-in', {}, state => { spotifyDraft.address = state.address || ''; spotifyDraft.addScreen = true; })});
  if (!spotify.client_id) { status = 'Save your Client ID first.'; actions = []; }
  else if (spotify.pending) {
    status = 'Finish in your browser: allow Tessera. This page updates when Spotify answers.';
    actions = [...(spotifyDraft.address ? [element('a', {href: spotifyDraft.address, target: '_blank', rel: 'noopener noreferrer', text: 'Open the Spotify page again'})] : []),
      button('Cancel', () => spotifyDo('spotify-cancel', {}, () => { spotifyDraft.address = ''; }), 'outline')];
  } else if (!signedIn) { status = 'Not signed in.'; actions = [start('Sign in with Spotify …')]; }
  else {
    status = !hostRunning ? 'Signed in. Start the host to show your music on the panel.' : spotify.problem ? spotify.problem : 'Signed in. Spotify asks you to sign in again every six months.';
    actions = [...(spotify.auth && hostRunning ? [start('Sign in again …')] : []),
      button('Sign out', () => askDialog('Sign out of Spotify?', 'The panel stops showing your music. To withdraw the access at Spotify too, remove the app on your Spotify account page.', {ok: 'Sign out', danger: true}).then(ok => ok && spotifyDo('spotify-sign-out', {}, () => toast('Signed out of Spotify.'))), 'outline')];
  }
  const sign = element('div', {class: 'screen-card t3-card lane-' + (!spotify.client_id ? 'off' : spotify.pending ? 'waiting' : signedIn && spotify.problem ? 'failed' : signedIn ? 'working' : 'idle')},
    element('div', {}, text('strong', '2. Sign-in'), element('small', {role: 'status', text: status})), element('div', {class: 't3-row'}, ...actions));
  return [...head('Spotify', 'Your playlists, albums, liked and recent songs, search and devices on the panel.'), client, sign];
}

/* The To-do page: the user's own Google client, the sign-in in the browser, and the list as the panel shows it. */

const todoDraft = {id: null, secret: '', busy: false, address: '', addScreen: false};
async function todoDo(command, data = {}, done = () => {}) {
  if (todoDraft.busy) return;
  todoDraft.busy = true; renderScreen();
  try {
    const state = await api('command/' + command, data);
    dashboard.todo = {...(dashboard.todo || {}), ...state};
    done(state);
  } catch (error) { showError(error); }
  finally { todoDraft.busy = false; lastScreenLive = ''; renderScreen(); }
}
/* Signing in turns the screen on, when the rail has room for it. */
function addTodoScreen() {
  const choice = panelChoice(), screens = choice.screens || DEFAULT_SCREENS;
  if (screens.includes('todo')) return;
  if (screens.length + (choice.shortcuts || []).length >= 7) { toast('Signed in. The sidebar is full: make room for To-do under Customize the sidebar.'); return; }
  savePanel({screens: [...screens, 'todo']});
  toast('Signed in. The panel’s rail now has a To-do button.');
}
const DAY = ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'], MONTH = ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'];
function todoDue(day) {
  if (!day) return '';
  const due = new Date(Math.floor(day / 10000), Math.floor(day / 100) % 100 - 1, day % 100), today = new Date(); today.setHours(0, 0, 0, 0);
  const diff = Math.round((due - today) / 86400000);
  return diff < -1 ? 'Late · ' + due.getDate() + ' ' + MONTH[due.getMonth()] : diff === -1 ? 'Yesterday' : diff === 0 ? 'Today' : diff === 1 ? 'Tomorrow' : diff < 7 ? DAY[due.getDay()] : due.getDate() + ' ' + MONTH[due.getMonth()];
}
function todoScreen(head) {
  const todo = dashboard.todo || {}, busy = todoDraft.busy, signedIn = Boolean(todo.signed_in), hostRunning = dashboard.running !== false;
  if (todoDraft.id === null && dashboard.todo) todoDraft.id = todo.client_id || '';
  if (signedIn && todoDraft.addScreen) { todoDraft.addScreen = false; addTodoScreen(); }
  const id = element('input', {type: 'text', id: 'todo-client-id', value: todoDraft.id ?? '', placeholder: '…apps.googleusercontent.com', spellcheck: 'false', autocomplete: 'off', 'aria-label': 'Google client ID', oninput: event => { todoDraft.id = event.target.value; }});
  const secret = element('input', {type: 'password', id: 'todo-client-secret', value: todoDraft.secret, placeholder: todo.client_id ? 'Saved; paste again to change it' : 'Client secret', autocomplete: 'off', 'aria-label': 'Google client secret', oninput: event => { todoDraft.secret = event.target.value; }});
  const saveClient = () => todoDo('todo-client', {client_id: todoDraft.id, client_secret: todoDraft.secret}, state => { todoDraft.secret = ''; toast(state.signed_in ? 'Saved.' : 'Saved. Now sign in.'); });
  const client = element('div', {class: 'screen-card t3-card'},
    element('div', {}, text('strong', 'Your Google client'), text('small', 'Tessera talks to Google with a client you make once in Google Cloud: a “Desktop app” OAuth client with the Google Tasks API turned on. The steps are in Using Tessera, under “The to-do screen”.')),
    element('div', {class: 't3-row'}, id, secret, element('button', {type: 'button', class: 'outline', text: 'Save', disabled: busy, onclick: saveClient})));
  let status, actions;
  if (!todo.client_id) { status = 'Save your client first.'; actions = []; }
  else if (todo.pending) {
    status = 'Finish in your browser: choose your Google account and allow Tessera. This page updates when Google answers.';
    actions = [...(todoDraft.address ? [element('a', {href: todoDraft.address, target: '_blank', rel: 'noopener noreferrer', text: 'Open the Google page again'})] : []),
      button('Cancel', () => todoDo('todo-cancel', {}, () => { todoDraft.address = ''; }), 'outline')];
  } else if (!signedIn) {
    status = 'Not signed in. The panel’s To-do screen asks you to sign in here.';
    actions = [element('button', {type: 'button', class: 'primary', text: 'Sign in with Google …', disabled: busy, onclick: () => todoDo('todo-sign-in', {}, state => { todoDraft.address = state.address || ''; todoDraft.addScreen = true; })})];
  } else {
    status = !hostRunning ? 'Signed in. Start the host to show your tasks on the panel.' : todo.problem ? 'Signed in, but: ' + todo.problem : todo.synced ? 'Signed in. Last read at ' + todo.synced + '.' : 'Signed in. Reading your tasks …';
    actions = [button('Sign out', () => askDialog('Sign out of Google Tasks?', 'The panel keeps the list it has, but ticks wait on it until you sign in again.', {ok: 'Sign out', danger: true}).then(ok => ok && todoDo('todo-sign-out', {}, () => toast('Signed out of Google Tasks.'))), 'outline')];
  }
  const sign = element('div', {class: 'screen-card t3-card lane-' + (!todo.client_id ? 'off' : todo.pending ? 'waiting' : signedIn && todo.problem ? 'failed' : signedIn ? 'working' : 'idle')},
    element('div', {}, text('strong', 'Sign-in'), element('small', {role: 'status', id: 'todo-status', text: status})), element('div', {class: 't3-row'}, ...actions));
  const items = (todo.items || []).map(item => element('div', {class: 'screen-card todo-item' + (item.x ? ' done' : '')},
    element('span', {class: 'todo-ring', 'aria-hidden': 'true'}, item.x ? '✓' : ''), item.s ? element('span', {class: 'todo-star', title: 'Important'}, '★') : null,
    text('span', item.t, 'todo-title'), text('small', item.x ? '' : todoDue(item.d), 'todo-due' + (item.d && !item.x && todoDue(item.d).match(/^(Late|Yesterday)/) ? ' late' : ''))));
  const list = signedIn && todo.synced
    ? [text('h3', 'On the panel'), ...(items.length ? items : [text('p', 'Nothing to do: tasks you add in Google Tasks show up here.', 'hint')]),
       text('p', 'Tick tasks off on the panel; it keeps the list and your ticks while the PC is off. Start a task’s name with ! or ★ in Google Tasks to pin it to the top.', 'hint')]
    : [];
  return [...head('To-do', 'The panel’s To-do screen shows your Google Tasks (“My Tasks”). Tick them off on the panel.'), client, sign, ...list];
}
function renderScreen() {
  const area = $('#screens-view');
  if (editorView === 'keys') return;
  const choice = panelChoice();
  const away = !screensShown().includes(editorView);
  const head = (title, note) => [text('h2', title), text('p', note, 'hint'), away ? element('div', {class: 'screen-card rail-away'},
    text('small', 'This screen is hidden from the sidebar.'), button('Show it', () => showOnSidebar(editorView, true), 'outline')) : null];
  let body;
  if (editorView === 't3') {
    body = t3Screen(head);
  } else if (editorView === 'discord') {
    body = discordScreen(head);
  } else if (editorView === 'couch') {
    body = head('Couch', 'On the panel, slide to move the pointer, tap to click, or open the keyboard to type into the active Windows app.');
  } else if (editorView === 'spotify') {
    body = spotifyScreen(head);
  } else if (editorView === 'todo') {
    body = todoScreen(head);
  } else if (editorView === 'mixer') {
    const faders = (dashboard.mixer || []).map(f => element('div', {class: 'screen-fader' + (f.muted ? ' muted' : '')},
      text('b', f.muted ? 'Muted' : f.level + ' %'), element('span', {class: 'fader-track'}, element('i', {style: `height:${f.level}%;background:${f.muted ? '#3a4950' : f.color}`})), text('small', f.name)));
    const apps = element('input', {type: 'text', value: choice.apps.join(', '), placeholder: 'e.g. spotify.exe, chrome.exe', 'aria-label': 'Programs in the mixer', onchange: event => {
      const list = event.target.value.split(',').map(item => item.trim()).filter(Boolean);
      if (list.length > 5 || list.some(item => !/^[A-Za-z0-9_.-]{1,35}\.exe$/.test(item))) { toast('Use up to five program names ending in .exe, like spotify.exe.'); event.target.value = choice.apps.join(', '); return; }
      savePanel({apps: list});
    }});
    const mic = element('input', {type: 'checkbox', 'aria-label': 'Show the microphone fader', onchange: event => savePanel({mic: event.target.checked})});
    mic.checked = choice.mic;
    const remote = choice.remote || {mode: 'off'};
    const remoteMode = remote.mode === 'device' ? remote.device : remote.mode;
    const remoteChoices = [['off', 'Not used'], ...remoteDeviceChoices(remote.mode === 'device' ? remote.device : '', true)];
    const remoteSelect = element('select', {'aria-label': 'Remote devices in the mixer', onchange: event => {
      const value = event.target.value;
      savePanel({remote: value === 'off' || value === 'first' || value === 'all' ? {mode: value} : {mode: 'device', device: value}});
    }}, ...remoteChoices.map(([value, name]) => element('option', {value, ...(value === remoteMode ? {selected: true} : {})}, name)));
    body = [...head('Mixer', 'The faders on the panel’s mixer screen, as the PC has them right now.'),
      element('div', {class: 'screen-faders'}, ...(faders.length ? faders : [text('p', 'The host has not read the sound yet.', 'hint')])),
      element('div', {class: 'screen-card'}, element('div', {}, text('strong', 'Programs'), text('small', 'Up to five. Leave empty to use the ones that are playing sound.')), apps),
      element('div', {class: 'screen-card'}, element('div', {}, text('strong', 'Microphone'), text('small', 'Include a microphone fader.')), element('label', {class: 'screen-check'}, mic, text('span', 'Show'))),
      element('div', {class: 'screen-card'}, element('div', {}, text('strong', 'Remote devices'), text('small', 'The volume of a device paired with KDE Connect, such as a phone, as a fader. It takes a place of the programs: the panel shows five faders.')), remoteSelect) ];
  } else {
    const stats = dashboard.stats || {};
    // The panel shows the first `most` of the list in screen order (cockpit.stats_payload), so only those are ticked.
    // With no panel known, the whole list stays, up to the host's twelve, so an edit drops nothing the user saved.
    const most = panelStatsKnown() ? panelStatsMax() : 12;
    const shown = PANEL_STATS.map(s => s[0]).filter(key => choice.stats.includes(key)).slice(0, most), full = shown.length >= most;
    const pick = (id, on) => {
      const next = PANEL_STATS.map(s => s[0]).filter(key => key === id ? on : shown.includes(key));
      return next.join() === LEGACY_DEFAULT_STATS.join() ? next.reverse() : next;
    };
    const cards = PANEL_STATS.map(([id, name]) => {
      const box = element('input', {type: 'checkbox', 'aria-label': `Show ${name}`, onchange: event => savePanel({stats: pick(id, event.target.checked)})});
      box.checked = shown.includes(id);
      box.disabled = box.checked ? shown.length === 1 : full;  // the host shows the defaults for an empty list
      return element('label', {class: 'screen-stat' + (box.checked ? '' : ' off')}, text('small', name), text('strong', stats[id] === undefined ? '--' : String(stats[id])), element('span', {class: 'screen-check'}, box, text('span', 'Show')));
    });
    body = [...head('Status', 'The readings on the panel’s status screen. Untick what you do not need.'), ...(full ? [text('p', `The panel shows ${most} readings. Untick one to choose another.`, 'hint')] : []), element('div', {class: 'screen-stats'}, ...cards)];
  }
  area.replaceChildren(element('div', {class: 'screens-inner'}, ...body));
}
/* Rail: which screens get a button, and up to three shortcuts to a page of any profile. */
const SHORTCUT_ICONS = [
  {name: 'Globe', code: 'lc:e0e8', path: '<circle cx="12" cy="12" r="10"/><path d="M2 12h20"/><path d="M12 2a14.5 14.5 0 0 0 0 20 14.5 14.5 0 0 0 0-20"/>'},
  {name: 'Code', code: 'lc:e093', path: '<polyline points="16 18 22 12 16 6"/><polyline points="8 6 2 12 8 18"/>'},
  {name: 'Video', code: 'lc:e1a5', path: '<path d="m16 13 5.2 3.5a.5.5 0 0 0 .8-.4V7.9a.5.5 0 0 0-.8-.4L16 11"/><rect x="2" y="6" width="14" height="12" rx="2"/>'},
  {name: 'Music', code: 'lc:e122', path: '<path d="M9 18V5l12-2v13"/><circle cx="6" cy="18" r="3"/><circle cx="18" cy="16" r="3"/>'},
  {name: 'Star', code: 'lc:e176', path: '<polygon points="12 2 15.09 8.26 22 9.27 17 14.14 18.18 21.02 12 17.77 5.82 21.02 7 14.14 2 9.27 8.91 8.26 12 2"/>'},
  {name: 'Bolt', code: 'lc:e1b4', path: '<polygon points="13 2 3 14 12 14 11 22 21 10 12 10 13 2"/>'},
  {name: 'Bookmark', code: 'lc:e060', path: '<path d="m19 21-7-5-7 5V5a2 2 0 0 1 2-2h10a2 2 0 0 1 2 2z"/>'},
  {name: 'Folder', code: 'lc:e0d7', path: '<path d="M20 20a2 2 0 0 0 2-2V8a2 2 0 0 0-2-2h-7.9a2 2 0 0 1-1.69-.9L9.6 3.9A2 2 0 0 0 7.93 3H4a2 2 0 0 0-2 2v13a2 2 0 0 0 2 2Z"/>'},
  {name: 'Home', code: 'lc:e0f5', path: '<path d="m3 9 9-7 9 7v11a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2z"/><polyline points="9 22 9 12 15 12 15 22"/>'},
  {name: 'Grid', code: 'lc:e0ff', path: '<rect width="7" height="7" x="3" y="3" rx="1"/><rect width="7" height="7" x="14" y="3" rx="1"/><rect width="7" height="7" x="14" y="14" rx="1"/><rect width="7" height="7" x="3" y="14" rx="1"/>'}
];
$('#rail-open').onclick = railSettings;
renderRail();

/* The rail dialog: a live preview of the rail beside the screens (on/off, order) and the shortcuts (page and icon). */
const SCREEN_INFO = {couch: ['Couch', 'Trackpad, keyboard and Windows shortcuts'], spotify: ['Spotify', 'Your playlists, search and devices'], discord: ['Discord', 'Voice controls and individual volumes'], keys: ['Keys', 'Your pages and keys'], t3: ['T3 Code', 'Your T3 Code threads, and answering their questions'], mixer: ['Mixer', 'Sound per program and the microphone'], status: ['Status', 'CPU, GPU, RAM, disk and network'], todo: ['To-do', 'Your Google Tasks, ticked off on the panel']};
let railDraft = null;
const railIcon = path => { const node = element('span', {class: 'rail-ic', 'aria-hidden': 'true'}); node.innerHTML = `<svg viewBox="0 0 24 24">${path}</svg>`; return node; };
/* A shortcut's icon: one of the quick icons, or any icon from the library. */
function shortcutIcon(code) { const quick = SHORTCUT_ICONS.find(icon => icon.code === code); return quick ? railIcon(quick.path) : iconVisual(code, 'currentColor', 'rail-ic'); }
function railTotal() { return railDraft.order.filter(id => railDraft.on.has(id)).length + railDraft.shortcuts.length; }
function railSettings() {
  document.querySelectorAll('.more-menu').forEach(menu => { menu.hidden = true; });
  const choice = panelChoice(), screens = choice.screens || DEFAULT_SCREENS;
  railDraft = {
    order: [...new Set([...screens.filter(id => SCREEN_INFO[id]), ...RAIL.map(r => r[0])])],
    on: new Set(['keys', ...screens]),
    shortcuts: (choice.shortcuts || []).filter(s => s.type === 'actions' || config.profiles[s.profile]?.pages[s.page]).map(s => clone(s))
  };
  drawRail();
  $('#rail-dialog').showModal();
}
function drawRail() {
  const d = railDraft, total = railTotal(), over = total > 7;
  // preview: the rail as the panel draws it
  const slot = (icon, name, cls = '') => element('span', {class: 'rail-slot ' + cls}, element('span', {class: 'rail-chip' + (cls.includes('home') ? ' on' : '')}, icon), text('small', name));
  $('#rail-preview').replaceChildren(
    element('span', {class: 'rail-logo'}),
    ...d.order.filter(id => d.on.has(id)).map(id => slot(railIcon(RAIL.find(r => r[0] === id)[2]), SCREEN_INFO[id][0], id === 'keys' ? 'home' : '')),
    ...(d.shortcuts.length ? [element('span', {class: 'rail-sep'})] : []),
    ...d.shortcuts.map(s => slot(shortcutIcon(s.icon), s.type === 'actions' ? (s.label || 'Steps') : s.page, 'shortcut')),
    ...Array.from({length: Math.max(0, 7 - total)}, () => slot(element('span'), 'Free', 'free')));
  // screens
  // Shown first, in their order, then what is hidden, each with one button that says what it does.
  const shown = d.order.filter(id => d.on.has(id)), hidden = d.order.filter(id => !d.on.has(id));
  d.order = [...shown, ...hidden];
  const screenRow = (id, index) => {
    const on = d.on.has(id), [name, note] = SCREEN_INFO[id];
    const move = (delta, label) => element('button', {class: 'rail-move', type: 'button', title: label, 'aria-label': `${label}: ${name}`, disabled: index + delta < 0 || index + delta >= shown.length, onclick: () => { [d.order[index], d.order[index + delta]] = [d.order[index + delta], d.order[index]]; drawRail(); }}, delta < 0 ? '▲' : '▼');
    const toggle = id === 'keys' ? text('small', 'Always shown', 'rail-always')
      : button(on ? 'Hide' : 'Show', () => { on ? d.on.delete(id) : d.on.add(id); drawRail(); $(`#rail-screens [data-screen="${id}"] .rail-toggle`)?.focus(); }, 'rail-toggle ' + (on ? 'outline' : 'primary'));
    if (id !== 'keys') { toggle.setAttribute('aria-label', `${on ? 'Hide' : 'Show'} ${name}`); if (!on && total >= 7) { toggle.disabled = true; toggle.title = 'The sidebar has room for seven: hide something first'; } }
    return element('div', {class: 'rail-row' + (on ? '' : ' off'), 'data-screen': id}, railIcon(RAIL.find(r => r[0] === id)[2]), element('div', {class: 'rail-text'}, text('strong', name), text('small', note)), ...(on ? [move(-1, 'Move up'), move(1, 'Move down')] : []), toggle);
  };
  $('#rail-screens').replaceChildren(...shown.map(screenRow), text('h4', 'Hidden'),
    ...(hidden.length ? hidden.map((id, index) => screenRow(id, shown.length + index)) : [text('p', 'Nothing is hidden.', 'hint')]));
  // shortcuts: open a page, or run steps like a key; any icon from the library
  const targets = Object.entries(config.profiles).map(([profileName, item]) => element('optgroup', {label: profileName}, ...Object.keys(item.pages).map(pageName => element('option', {value: profileName + '\u0001' + pageName}, `${profileName} › ${pageName}`))));
  const sources = Object.entries(config.profiles).flatMap(([profileName, item]) => Object.entries(item.pages).flatMap(([pageName, keys]) =>
    keys.filter(key => key.actions?.length && !key.actions.some(a => a.type === BETA_STEP))  // Home Assistant steps stay on their key
      .map(key => [`${profileName}\u0001${pageName}\u0001${key.id}`, `${profileName} › ${pageName} › ${key.label || 'Key ' + key.id}`, key])));
  $('#rail-shortcuts').replaceChildren(...d.shortcuts.map((s, index) => {
    const runs = s.type === 'actions';
    const kind = element('select', {'aria-label': `Shortcut ${index + 1}: what it does`, class: 'rail-kind', onchange: event => {
      if (event.target.value === 'actions') { const [, , key] = sources[0] || []; Object.assign(s, {type: 'actions', actions: clone(key?.actions || []), label: key?.label || 'Actions'}); delete s.profile; delete s.page; }
      else { const [firstProfile] = Object.keys(config.profiles); Object.assign(s, {profile: firstProfile, page: Object.keys(config.profiles[firstProfile].pages)[0]}); delete s.type; delete s.actions; delete s.label; }
      drawRail(); }}, element('option', {value: 'page'}, 'Opens a page'), element('option', {value: 'actions'}, 'Runs steps'));
    kind.value = runs ? 'actions' : 'page';
    let what;
    if (runs) {
      const copy = element('select', {'aria-label': `Shortcut ${index + 1}: copy the steps of a key`, onchange: event => {
        const found = sources.find(([value]) => value === event.target.value);
        if (found) { s.actions = clone(found[2].actions); s.label = found[2].label || s.label; }
        drawRail(); }}, element('option', {value: ''}, 'Copy the steps of a key …'), ...sources.map(([value, name]) => element('option', {value}, name)));
      const name = element('input', {type: 'text', maxlength: '40', value: s.label || '', placeholder: 'A name for this shortcut', 'aria-label': `Shortcut ${index + 1}: name`, oninput: event => { s.label = event.target.value; $('#rail-preview').querySelectorAll('.rail-slot.shortcut small')[index].textContent = s.label || 'Steps'; }});
      what = element('div', {class: 'rail-steps'}, name, copy, text('small', s.actions?.length ? stepSummary(s.actions) : 'No steps yet: copy them from a key', 'hint'));
    } else {
      what = element('select', {'aria-label': `Shortcut ${index + 1}: page`, onchange: event => { const [p, g] = event.target.value.split('\u0001'); s.profile = p; s.page = g; drawRail(); }}, ...targets.map(group => group.cloneNode(true)));
      what.value = s.profile + '\u0001' + s.page;
    }
    const quick = SHORTCUT_ICONS.some(icon => icon.code === s.icon) ? [] : [element('button', {class: 'rail-icon-pick on', type: 'button', role: 'radio', 'aria-checked': 'true', title: 'Chosen from the library'}, iconVisual(s.icon, '#58E09B', 'rail-ic'))];
    const icons = element('div', {class: 'rail-icons', role: 'radiogroup', 'aria-label': 'Icon'}, text('span', 'Icon', 'rail-icons-label'), ...quick, ...SHORTCUT_ICONS.map(icon =>
      element('button', {class: 'rail-icon-pick' + (icon.code === s.icon ? ' on' : ''), type: 'button', role: 'radio', 'aria-checked': String(icon.code === s.icon), title: icon.name, onclick: () => { s.icon = icon.code; drawRail(); }}, railIcon(icon.path))),
      element('button', {class: 'rail-more-icons', type: 'button', onclick: () => { iconPick = id => { s.icon = id; drawRail(); }; openIcons(); }}, 'All icons …'));
    const shift = (delta, label) => element('button', {class: 'rail-move', type: 'button', title: label, 'aria-label': `${label}: shortcut ${index + 1}`, disabled: index + delta < 0 || index + delta >= d.shortcuts.length,
      onclick: () => { [d.shortcuts[index], d.shortcuts[index + delta]] = [d.shortcuts[index + delta], d.shortcuts[index]]; drawRail(); }}, delta < 0 ? '▲' : '▼');
    return element('div', {class: 'rail-short'}, element('div', {class: 'rail-short-top'}, element('span', {class: 'rail-short-number'}, String(index + 1)), kind, shift(-1, 'Move up'), shift(1, 'Move down'),
      element('button', {class: 'rail-remove', type: 'button', title: 'Remove', 'aria-label': 'Remove shortcut', onclick: () => { d.shortcuts.splice(index, 1); drawRail(); }}, '✕')), what, icons);
  }), ...(d.shortcuts.length < 3 ? [element('button', {class: 'rail-add-short', type: 'button', onclick: () => {
    const [firstProfile] = Object.keys(config.profiles), firstPage = Object.keys(config.profiles[firstProfile].pages)[0];
    d.shortcuts.push({profile: firstProfile, page: firstPage, icon: SHORTCUT_ICONS[d.shortcuts.length % SHORTCUT_ICONS.length].code}); drawRail();
  }}, '+ Add a shortcut')] : []));
  $('#rail-count').textContent = over ? `${total} buttons: the panel fits 7. Hide something.` : `${total} of 7 places used`;
  $('#rail-count').classList.toggle('over', over);
  $('#rail-apply').disabled = over;
}
$('#rail-close').onclick = $('#rail-cancel').onclick = () => $('#rail-dialog').close();
$('#rail-apply').onclick = () => {
  const d = railDraft;
  if (d.shortcuts.some(s => s.type === 'actions' && !s.actions?.length)) { toast('A shortcut that runs steps needs steps: copy them from a key.'); return; }
  // The host refuses a configuration with an unfinished step, and nothing on a key points at this copy.
  const unfinished = d.shortcuts.flatMap((s, index) => (s.actions || []).map(a => stepProblem(a)).filter(Boolean).map(problem => `Shortcut ${index + 1} has a step that is not finished (${problem}): finish it on the key and copy the steps again.`))[0];
  if (unfinished) { toast(unfinished); return; }
  savePanel({screens: d.order.filter(id => d.on.has(id)), shortcuts: d.shortcuts.map(s => s.type === 'actions'
    ? {type: 'actions', actions: s.actions, label: (s.label || '').slice(0, 40), icon: s.icon}
    : {profile: s.profile, page: s.page, icon: s.icon})});
  renderRail();
  $('#rail-dialog').close();
  toast('The sidebar was updated.');
};

/* Automatic actions: config.triggers, which the host runs by itself in every profile. As for a rail shortcut, the
 * steps are copied from a key, so the key editor stays the one place where steps are built. */
const AUTO_KINDS = [['startup', 'When the host starts'], ['interval', 'Every …'], ['daily', 'Every day at …'], ['file', 'When a file changes'], ['variable', 'When a variable changes']];
const AUTO_DEFAULTS = {startup: {}, interval: {seconds: 300}, daily: {at: '08:00'}, file: {path: ''}, variable: {name: ''}};
const AUTO_DAYS = [['mon', 'Mon'], ['tue', 'Tue'], ['wed', 'Wed'], ['thu', 'Thu'], ['fri', 'Fri'], ['sat', 'Sat'], ['sun', 'Sun']];
// All seven or none means every day: no days key
function setAutoDays(when, ticked) {
  const days = AUTO_DAYS.map(day => day[0]).filter(day => ticked.includes(day));
  if (days.length && days.length < 7) when.days = days; else delete when.days;
}
const VARIABLE_NAME = /^[A-Za-z0-9_.-]{1,64}$/;  // as the host checks a variable name
let autoDraft = [];
function autoSettings() {
  document.querySelectorAll('.more-menu').forEach(menu => { menu.hidden = true; });
  autoDraft = clone(config.triggers || []);
  drawAuto();
  $('#auto-dialog').showModal();
}
// focus: the data-auto name of the control to focus after the redraw, so a keyboard user keeps their place
function drawAuto(focus = document.activeElement?.dataset?.auto) {
  // a key's pressed steps; a key with a Home Assistant step from the beta is left out, since the host allows those only on a key
  const sources = Object.entries(config.profiles).flatMap(([profileName, item]) => Object.entries(item.pages).flatMap(([pageName, keys]) =>
    keys.filter(key => key.actions?.length && !key.actions.some(a => a.type === BETA_STEP))
      .map(key => [`${profileName}\u0001${pageName}\u0001${key.id}`, `${profileName} › ${pageName} › ${key.label || 'Key ' + key.id}`, key])));
  $('#auto-list').replaceChildren(...autoDraft.map((rule, index) => {
    const when = rule.when, number = index + 1, name = what => `Automatic action ${number}: ${what}`;
    const kind = element('select', {'aria-label': name('when it runs'), class: 'rail-kind', 'data-auto': `${index}-kind`, onchange: event => {
      rule.when = {type: event.target.value, ...AUTO_DEFAULTS[event.target.value]}; drawAuto(); }}, ...AUTO_KINDS.map(([value, label]) => element('option', {value}, label)));
    kind.value = when.type;
    // read on change, which also fires when the focus moves to Save
    const input = (attributes, apply) => element('input', {type: 'text', ...attributes, onchange: event => apply(event.target.value.trim(), event.target)});
    const fields = {
      interval: () => [input({value: secondsToClock(when.seconds), placeholder: 'mm:ss or h:mm:ss', 'aria-label': name('how often, as mm:ss or h:mm:ss')}, (value, node) => {
        const seconds = clockToSeconds(value);
        if (Number.isInteger(seconds) && seconds <= 604800) when.seconds = seconds;
        else { node.value = secondsToClock(when.seconds); toast('Write how often as mm:ss or h:mm:ss, at most a week.'); } })],
      daily: () => [input({type: 'time', value: when.at, required: true, 'aria-label': name('time of day')}, value => { if (/^([01]\d|2[0-3]):[0-5]\d$/.test(value)) when.at = value; }),
        element('div', {class: 'auto-days', role: 'group', 'aria-label': name('only on these days')}, text('span', 'Only on'), ...AUTO_DAYS.map(([day, label]) => {
          const box = element('input', {type: 'checkbox', 'data-day': day, 'aria-label': name(label), onchange: event => setAutoDays(when, [...event.target.closest('.auto-days').querySelectorAll('input:checked')].map(item => item.dataset.day))});
          box.checked = !!when.days?.includes(day);
          return element('label', {}, box, label); }))],
      file: () => [input({value: when.path || '', placeholder: 'The file to watch, for example C:\\Notes\\todo.txt', 'aria-label': name('file to watch')}, value => { when.path = value; })],
      variable: () => [input({value: when.name || '', maxlength: '64', placeholder: 'Variable, for example claude', 'aria-label': name('variable')}, value => { when.name = value; }),
        input({value: when.value ?? '', placeholder: 'Only when it becomes … (empty: on every change)', 'aria-label': name('only when the variable becomes this value')}, value => { if (value) when.value = value; else delete when.value; })]
    }[when.type]?.() || [];
    const copy = element('select', {'aria-label': name('copy the steps of a key'), 'data-auto': `${index}-copy`, onchange: event => {
      const found = sources.find(([value]) => value === event.target.value);
      if (found) rule.actions = clone(found[2].actions);
      drawAuto(); }}, element('option', {value: ''}, 'Copy the steps of a key …'), ...sources.map(([value, label]) => element('option', {value}, label)));
    const shift = (delta, label, way = delta < 0 ? 'up' : 'down') => element('button', {class: 'rail-move', type: 'button', title: label, 'aria-label': `${label}: automatic action ${number}`, 'data-auto': `${index}-${way}`,
      disabled: index + delta < 0 || index + delta >= autoDraft.length,
      onclick: () => { [autoDraft[index], autoDraft[index + delta]] = [autoDraft[index + delta], autoDraft[index]]; drawAuto(`${index + delta}-${way}`); }}, delta < 0 ? '▲' : '▼');
    return element('div', {class: 'rail-short'}, element('div', {class: 'rail-short-top'}, element('span', {class: 'rail-short-number'}, String(number)), kind, shift(-1, 'Move up'), shift(1, 'Move down'),
      element('button', {class: 'rail-remove', type: 'button', title: 'Remove', 'aria-label': `Remove automatic action ${number}`, 'data-auto': `${index}-remove`,
        onclick: () => { autoDraft.splice(index, 1); drawAuto(index < autoDraft.length ? `${index}-remove` : 'add'); }}, '✕')),
      ...(fields.length ? [element('div', {class: 'auto-when'}, ...fields)] : []),
      element('div', {class: 'rail-steps'}, copy, text('small', rule.actions?.length ? stepSummary(rule.actions) : 'No steps yet: copy them from a key', 'hint')));
  }), ...(autoDraft.length ? [] : [text('p', 'No automatic actions yet. Add one to run steps at startup, on a schedule or when something changes.', 'hint empty-note')]),
  element('button', {class: 'rail-add-short', type: 'button', 'data-auto': 'add', onclick: () => { autoDraft.push({when: {type: 'startup'}, actions: []}); drawAuto(`${autoDraft.length - 1}-kind`); }}, '+ Add an automatic action'));
  if (!focus) return;
  const node = $(`#auto-list [data-auto="${focus}"]`);  // a moved row's arrow is disabled at the top or the bottom: then its kind
  (node && !node.disabled ? node : $(`#auto-list [data-auto="${focus.split('-')[0]}-kind"]`) || $('#auto-list [data-auto="add"]'))?.focus();
}
$('#auto-open').onclick = autoSettings;
$('#auto-close').onclick = $('#auto-cancel').onclick = () => $('#auto-dialog').close();
$('#auto-apply').onclick = () => {
  const problem = autoDraft.map((rule, index) => {
    const when = rule.when, at = `Automatic action ${index + 1}`;
    if (!rule.actions?.length) return `${at} needs steps: copy them from a key.`;
    const step = rule.actions.map(a => stepProblem(a)).find(Boolean);
    if (step) return `${at} has a step that is not finished (${step}): finish it on the key and copy the steps again.`;
    if (when.type === 'file' && !when.path) return `${at} needs the file to watch.`;
    if (when.type === 'variable' && !VARIABLE_NAME.test(when.name || '')) return `${at} needs a variable name of letters, digits, dots, dashes or underscores.`;
    return '';
  }).find(Boolean);
  if (problem) { toast(problem); return; }
  mutate(() => { if (autoDraft.length) config.triggers = clone(autoDraft); else delete config.triggers; });
  $('#auto-dialog').close();
  toast(autoDraft.length ? 'The automatic actions were saved. The host runs them while it runs.' : 'The automatic actions were removed.');
};

/* Wi-Fi and devices (docs/WIFI.md): pair this computer over USB, see the panel's network, forget devices. The running
 * host owns the panel, so every call goes through it; a stopped host or an old firmware is said plainly. */
const WIFI_STATES = {off: 'Off', connecting: 'Connecting …', connected: 'Connected', failed: 'Could not connect'};
let wifiRun = 0, wifiState = null, wifiBusy = false;  // wifiRun: only the newest answer is shown
function signalWords(rssi) { return typeof rssi !== 'number' || !rssi ? '' : ` · signal ${rssi >= -60 ? 'strong' : rssi >= -72 ? 'good' : 'weak'}`; }
async function openWifi() {
  document.querySelectorAll('.more-menu').forEach(menu => { menu.hidden = true; });
  $('#wifi-setup').hidden = true;
  $('#wifi-setup-line').value = '';
  $('#wifi-password').value = '';
  $('#wifi-networks').hidden = true;
  delete $('#wifi-address').dataset.edited;
  wifiState = null;
  wifiButtons();
  $('#wifi-dialog').showModal();
  await renderWifi();
}
/* What can be done now: pairing and the panel's own settings need a connected panel with Wi-Fi firmware. */
function wifiButtons() {
  const ready = !!(wifiState?.connected && wifiState?.supported) && !wifiBusy;
  for (const id of ['#wifi-pair', '#wifi-server-add', '#wifi-clear']) $(id).disabled = !ready;
  $('#wifi-scan').hidden = !!wifiState?.connected && !wifiState.scan;  // an older firmware: only typing
  $('#wifi-scan').disabled = !ready || !wifiState.scan;
  $('#wifi-address-save').disabled = !wifiState || !!wifiState.problem || wifiBusy;  // kept by the host, panel or not
}
async function renderWifi(state) {
  const run = ++wifiRun, box = $('#wifi-state'), list = $('#wifi-devices');
  if (!state) {
    if (!wifiState) box.replaceChildren(text('dt', 'Panel'), text('dd', 'Asking the panel …', 'hint'));
    try { state = await api('command/wifi', {}); }
    catch (error) {
      if (run !== wifiRun) return;
      wifiState = {problem: error.message};
      box.replaceChildren(text('dt', 'Problem'), text('dd', error.message, 'warn'));
      list.replaceChildren(text('p', 'Start Tessera and connect the panel to see its devices.', 'hint'));
      wifiButtons();
      return;
    }
  }
  if (run !== wifiRun) return;  // a newer answer is already shown
  wifiState = state;
  const panel = state.panel || {}, rows = [];
  const add = (label, value, cls) => rows.push(text('dt', label), text('dd', value, cls));
  if (state.connected) add('Panel', state.link === 'wifi' ? 'Connected over Wi-Fi' : 'Connected by USB cable', 'good');
  else add('Panel', 'Not connected', 'warn');
  if (!state.supported && state.connected) add('Wi-Fi', 'This panel firmware has no Wi-Fi yet. Update the firmware first.', 'warn');
  if (state.panel) {
    const where = panel.state === 'connected' ? ` to ${panel.ssid} · ${panel.ip}${panel.channel ? panel.channel > 14 ? ' · 5 GHz' : ' · 2.4 GHz' : ''}${signalWords(panel.rssi)}` : panel.ssid ? ` (${panel.ssid})` : '';
    add('Panel Wi-Fi', (WIFI_STATES[panel.state] || panel.state) + where, panel.state === 'connected' ? 'good' : panel.state === 'failed' ? 'warn' : '');
  }
  add('This computer', state.paired ? 'Paired' : 'Not paired yet', state.paired ? 'good' : '');
  if (state.error) add('Problem', state.error, 'warn');
  box.replaceChildren(...rows);
  $('#wifi-name').placeholder = state.name || '';
  if (!$('#wifi-ssid').value && panel.ssid) $('#wifi-ssid').value = panel.ssid;
  const address = $('#wifi-address');
  if (!address.dataset.edited && document.activeElement !== address) address.value = state.manual || '';
  $('#wifi-pair').textContent = state.link === 'wifi' ? 'Pair again' : 'Pair over USB';
  wifiButtons();
  list.replaceChildren();
  const devices = state.devices || [];
  if (!devices.length) list.append(text('p', state.connected ? 'No devices yet. Pair this computer above.' : 'Connect the panel to see its devices.', 'hint'));
  for (const device of devices) {
    const role = device.role === 'server' ? 'Server, T3 screen only' : 'Computer';
    const about = [role, device.online ? 'online' : 'offline', device.this ? 'this computer' : ''].filter(Boolean).join(' · ');
    const forget = button('Forget', async () => {
      const yours = device.this ? ' This computer then needs the USB cable again to pair.' : '';
      if (!await confirmDialog(`Forget ${device.name}?`, `The panel drops its key and ends its connection.${yours}`, {ok: 'Forget', danger: true})) return;
      await wifiCall('wifi-forget', {id: device.id}, `${device.name} was forgotten.`, forget);
      $('#wifi-devices-title').focus();  // the row and its button are gone
    }, 'outline danger');
    forget.setAttribute('aria-label', `Forget ${device.name}`);
    list.append(element('div', {class: 'wifi-device'}, element('span', {}, text('strong', device.name), text('small', about, device.online ? 'online' : '')), forget));
  }
}
async function wifiCall(command, data, done, buttonNode) {
  if (wifiBusy) return;
  wifiBusy = true;
  wifiButtons();
  if (buttonNode) buttonNode.disabled = true;
  try {
    const state = await api('command/' + command, data);
    if (done) toast(done);
    if (command === 'wifi-server' || command === 'wifi-scan') return state;
    await renderWifi(state.paired !== undefined ? state : undefined);
    return state;
  } catch (error) { showError(error); }
  finally {
    wifiBusy = false;
    if (buttonNode && buttonNode.isConnected) buttonNode.disabled = false;
    wifiButtons();  // from the newest state, after the button's own
  }
}
/* The networks the panel itself can see. One click fills in the name; the password stays to be typed. */
function signalBars(rssi) { return rssi >= -55 ? 4 : rssi >= -67 ? 3 : rssi >= -78 ? 2 : 1; }
async function scanWifi(node) {
  const box = $('#wifi-networks');
  box.hidden = false;
  box.replaceChildren(text('p', 'The panel is looking for networks. This takes a few seconds …', 'hint'));
  const result = await wifiCall('wifi-scan', {}, '', node);
  if (!result) { box.hidden = true; return; }
  if (!result.networks.length) { box.replaceChildren(text('p', 'The panel found no networks. Move it closer to the router, or type the name.', 'hint')); return; }
  box.replaceChildren(...result.networks.map(network => {
    const bars = signalBars(network.rssi), about = [network.locked ? '' : 'open', network.ghz5 ? '5 GHz' : '2.4 GHz'].filter(Boolean).join(' · ');
    const row = button('', () => {
      $('#wifi-ssid').value = network.ssid;
      box.hidden = true;
      $('#wifi-password').focus();
    }, 'wifi-network');
    row.setAttribute('aria-label', `${network.ssid}, signal ${bars} of 4, ${about}`);
    row.append(text('strong', network.ssid), text('small', about),
      element('span', {class: 'wifi-bars', 'aria-hidden': 'true'}, ...[1, 2, 3, 4].map(n => element('i', n <= bars ? {class: 'on'} : {}))));
    return row;
  }));
  if (document.activeElement === document.body || document.activeElement === node) box.querySelector('button').focus();
}
$('#wifi-scan').onclick = event => scanWifi(event.currentTarget).catch(showError);
$('#wifi-open').onclick = () => openWifi().catch(showError);
$('#wifi-close').onclick = () => $('#wifi-dialog').close();
$('#wifi-dialog').addEventListener('close', () => { $('#wifi-password').value = ''; $('#wifi-setup-line').value = ''; $('#wifi-setup').hidden = true; });
$('#wifi-address').addEventListener('input', event => { event.target.dataset.edited = '1'; });
$('#wifi-pair-form').onsubmit = async event => {
  event.preventDefault();
  const ssid = $('#wifi-ssid').value.trim(), password = $('#wifi-password').value, name = $('#wifi-name').value.trim();
  if (password && password.length < 8) { toast('A Wi-Fi password has at least 8 characters.'); return; }
  await wifiCall('wifi-pair', {ssid, password, ...(name ? {name} : {})}, 'Paired. The panel joins the network in a few seconds.', $('#wifi-pair'));
};
$('#wifi-address-save').onclick = async event => {
  if (await wifiCall('wifi-address', {address: $('#wifi-address').value.trim()}, 'Address saved.', event.currentTarget))
    delete $('#wifi-address').dataset.edited;
};
$('#wifi-server-add').onclick = async event => {
  const result = await wifiCall('wifi-server', {name: $('#wifi-server-name').value.trim() || 'Zima server'}, '', event.currentTarget);
  if (!result?.setup) return;
  $('#wifi-setup-line').value = result.setup;
  $('#wifi-setup').hidden = false;
  renderWifi().catch(showError);
};
$('#wifi-setup-copy').onclick = async () => {
  try { await navigator.clipboard.writeText($('#wifi-setup-line').value); toast('Setup line copied.'); }
  catch { $('#wifi-setup-line').select(); toast('Select the line and copy it with Ctrl+C.'); }
};
$('#wifi-clear').onclick = async event => {
  if (!await confirmDialog('Forget the Wi-Fi network?', 'The panel leaves the network. Over Wi-Fi this ends the connection: use the USB cable to set a network again.', {ok: 'Forget the network', danger: true})) return;
  wifiCall('wifi-clear', {}, 'The panel forgot the network.', event.currentTarget);
};
