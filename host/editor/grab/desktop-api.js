/* The real GrabBackend: talks to host/tessera_app.py. The demo page loads its own instead. */
const GrabBackend = (() => {
  const GRID = [7, 4], OLD_GRID = [6, 3];  // a page without a grid of its own is numbered 6 x 3 (key_grid.py)
  const copy = value => JSON.parse(JSON.stringify(value));
  const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);
  let session = '', base = null, shot = null, opening = null;
  try { session = sessionStorage.getItem('deck-session') || ''; } catch {}

  /* The one-time code in the address is traded once for this page's session key. */
  function open() {
    return opening ||= (async () => {
      const code = location.hash.slice(1);
      if (!code) return;
      history.replaceState(null, '', location.pathname);
      const response = await fetch('/api/session', {method: 'POST', body: '{}',
        headers: {'Content-Type': 'application/json', 'X-Deck-Launch': code}});
      if (!response.ok) throw new Error('Open this again from the Tessera icon by the clock.');
      session = (await response.json()).session;
      try { sessionStorage.setItem('deck-session', session); } catch {}
    })();
  }
  async function api(path, data) {
    await open();
    const response = await fetch('/api/' + path, {method: data === undefined ? 'GET' : 'POST', credentials: 'same-origin',
      headers: {'Content-Type': 'application/json', 'X-Deck-Request': '1', 'X-Deck-Session': session},
      body: data === undefined ? undefined : JSON.stringify(data)});
    const result = await response.json();
    if (!response.ok) throw Object.assign(new Error(result.error || 'That did not work.'), {status: response.status});
    return result;
  }
  const command = (name, data = {}) => api('command/' + name, data);

  /* Key numbers count along the rows, so a page made for a smaller grid gets new numbers for the same places. */
  function toGrid(keys, from) {
    const [cols, rows] = typeof from === 'string' ? from.split('x').map(Number) : from || OLD_GRID;
    if (cols === GRID[0]) return keys;
    if (cols > GRID[0] || rows > GRID[1]) throw new Error('This page is larger than the panel. Change it in the full editor.');
    const move = id => Number.isInteger(id) && id > 0 && id <= cols * rows
      ? Math.floor((id - 1) / cols) * GRID[0] + (id - 1) % cols + 1 : id;
    const moved = copy(keys);
    for (const key of moved) {
      key.id = move(key.id);
      for (const holder of [key, ...(key.states || [])])
        for (const list of [holder.actions, holder.hold_actions, holder.double_actions])
          for (const step of list || []) {
            if (step.type === 'press') step.id = move(step.id);
            if (step.type === 'state') step.button = move(step.button);
          }
    }
    return moved;
  }
  function forPanel(stored) {
    const config = copy(stored), profile = config.profiles[config.default_profile];
    for (const [name, keys] of Object.entries(profile.pages)) profile.pages[name] = toGrid(keys, profile.grids?.[name]);
    if (profile.pinned) profile.pinned = toGrid(profile.pinned, profile.pinned_grid);
    return withGrids(config);
  }
  /* Every page says it is 7 x 4, also one that was just added. */
  function withGrids(config) {
    const out = copy(config), profile = out.profiles[out.default_profile];
    profile.grids = Object.fromEntries(Object.keys(profile.pages).map(name => [name, [...GRID]]));
    if (profile.pinned) profile.pinned_grid = [...GRID];
    return out;
  }

  async function status() {
    const device = (await api('status')).device || {};
    return !device.connected ? 'off' : String(device.port || '').startsWith('wifi:') ? 'wifi' : 'usb';
  }
  async function load() {
    await open();
    const [state, icons, programs, link] = await Promise.all([api('config'), api('icons'), api('programs'), status()]);
    if (state.error) throw new Error(state.error);
    const config = forPanel(state.config);
    base = copy(config);
    return {config, revision: state.revision, programs: programs.programs, link,
      icons: Object.fromEntries(icons.icons.map(icon => [icon.id, icon.svg]))};
  }
  /* The file was changed elsewhere: keep both changes, unless both touched the same part. */
  async function merge(mine) {
    const disk = await api('config'), theirs = forPanel(disk.config), merged = {};
    for (const part of new Set([...Object.keys(theirs), ...Object.keys(mine)])) {
      const value = same(mine[part], base?.[part]) ? theirs[part] : mine[part];
      if (value !== theirs[part] && !same(theirs[part], base?.[part]) && !same(theirs[part], mine[part]))
        throw new Error('Your keys were changed in another window. Close this one and open it again.');
      if (value !== undefined) merged[part] = value;
    }
    return {config: merged, revision: disk.revision};
  }
  async function save(config, revision) {
    let sent = {config: withGrids(config), revision}, saved;
    for (let tries = 0; !saved; tries++) {
      try { saved = await api('config', sent); }
      catch (error) {
        if (error.status !== 409 || !base || tries > 2) throw error;
        sent = await merge(withGrids(config));
      }
    }
    const now = forPanel(saved.config);
    base = copy(now);
    return {config: now, revision: saved.revision};
  }

  function draw(element, scan) {
    shot = scan;
    Object.assign(element.style, {backgroundImage: scan.picture ? `url("${scan.picture}")` : '',
      backgroundSize: '100% 100%', backgroundRepeat: 'no-repeat'});
    return scan.things;
  }
  /* The piece of the desktop picture under the thing, scaled to fill the element. */
  function picture(thing, element) {
    const {x, y, w, h} = thing.rect, along = (start, size) => size < 1 ? start / (1 - size) * 100 : 0;
    if (!shot?.picture || !w || !h) return;
    Object.assign(element.style, {backgroundImage: `url("${shot.picture}")`, backgroundRepeat: 'no-repeat',
      backgroundSize: `${100 / w}% ${100 / h}%`, backgroundPosition: `${along(x, w)}% ${along(y, h)}%`});
  }

  const opens = found => ({label: found.name, icon: found.icon || 'folder', color: '#64B5F6',
    actions: [{type: 'open', target: found.target, process: found.process || '', reuse: found.reuse !== false}]});
  async function pickFile() {
    const found = await command('grab-pick');
    if (found.target) return opens(found);
    if (!found.path) return null;
    const name = found.path.split(/[\\/]/).pop().replace(/\.[^.]+$/, '');
    return {label: name, icon: 'folder', color: '#64B5F6', actions: [{type: 'open', target: found.path}]};
  }

  return {load, save, status, picture, pickFile,
    mountDesktop: async element => draw(element, await api('grab')),
    rescan: async element => draw(element, await command('grab-scan')),
    run: key => command('grab-run', {key}),
    programKey: async target => opens(await command('program', {target})),
    problems: async () => (await command('grab-problems')).problems,  // of the saved keys
    close: () => command('grab-close'),
    openEditor: () => command('grab-editor')};
})();
