/* The panel's keys as plain data. Nothing here touches the page: every change returns a new config. */
(() => {
  'use strict';
  const COLUMNS = 7, ROWS = 4, COUNT = COLUMNS * ROWS;
  const SMALL_GRID = [5, 3]; // what profiles.json means when a page has no grid written down
  const SCREENS = [['keys', 'Keys', 'lc:e0ff'], ['t3', 'T3', 'lc:e1bb'], ['mixer', 'Mixer', 'lc:e162'], ['spotify', 'Spotify', 'lc:e038'],
    ['discord', 'Discord', 'lc:e116'], ['todo', 'To-do', 'lc:e1d0'], ['status', 'PC', 'lc:e038']];
  const DEFAULT_SCREENS = ['keys', 't3', 'mixer', 'status'];
  const NO_ROOM = 'There is no room on this page.';

  const copy = value => JSON.parse(JSON.stringify(value));
  const spanOf = key => key.span || 1;
  const columnOf = id => (id - 1) % COLUMNS;
  const covers = (key, id) => key.id <= id && id < key.id + spanOf(key);
  const overlaps = (a, b) => a.id < b.id + spanOf(b) && b.id < a.id + spanOf(a);
  const profileOf = config => config.profiles[config.default_profile];

  /* "Press key 5" and "change key 5" steps name a key by its place, so they follow it when it moves. */
  function renumber(value, newId) {
    if (Array.isArray(value)) return value.forEach(item => renumber(item, newId));
    if (!value || typeof value !== 'object') return;
    if (value.type === 'press') value.id = newId(value.id);
    if (value.type === 'state') value.button = newId(value.button);
    Object.values(value).forEach(item => renumber(item, newId));
  }

  function widen(list, grid) {
    const [columns] = grid || SMALL_GRID;
    if (columns >= COLUMNS) return;
    const newId = id => Math.floor((id - 1) / columns) * COLUMNS + (id - 1) % columns + 1;
    for (const key of list) { key.id = newId(key.id); renumber(key, newId); }
  }

  /* A copy whose main profile uses the 7 x 4 grid everywhere. */
  function draft(config) {
    const next = copy(config), profile = profileOf(next);
    profile.grids ??= {};
    for (const [name, list] of Object.entries(profile.pages)) {
      widen(list, profile.grids[name]);
      profile.grids[name] = [COLUMNS, ROWS];
    }
    profile.pinned ??= [];
    widen(profile.pinned, profile.pinned_grid);
    profile.pinned_grid = [COLUMNS, ROWS];
    return next;
  }

  function listsOf(config, page) {
    const profile = profileOf(config);
    if (!Object.hasOwn(profile.pages, page)) throw new Error('That page is not there any more.');
    return {own: profile.pages[page], pinned: profile.pinned};
  }

  function checkPlace(id) {
    if (!Number.isInteger(id) || id < 1 || id > COUNT) throw new Error('That place is not on the panel.');
  }

  function placesOf(own, pinned) {
    const places = Array(COUNT).fill(null);
    const show = (key, isPinned) => {
      for (let x = 0; x < spanOf(key) && key.id + x <= COUNT; x++) {
        places[key.id + x - 1] = {key, id: key.id, pinned: isPinned, covered: x > 0};
      }
    };
    own.filter(key => !pinned.some(pin => overlaps(pin, key))).forEach(key => show(key, false));
    pinned.forEach(key => show(key, true));
    return places;
  }

  function pages(config) { return Object.keys(profileOf(config).pages); }

  function at(config, page) {
    const {own, pinned} = listsOf(draft(config), page);
    return placesOf(own, pinned);
  }

  function firstFree(places, span) {
    for (let id = 1; id <= COUNT; id++) {
      if (columnOf(id) + span <= COLUMNS && places.slice(id - 1, id - 1 + span).every(place => !place)) return id;
    }
    return null;
  }

  function firstEmpty(config, page, span = 1) { return firstFree(at(config, page), span); }

  /* Puts a key on a place. What was there is replaced; its neighbours stay, so a wide key may become narrower. */
  function put(config, page, id, key) {
    checkPlace(id);
    const next = draft(config), {own, pinned} = listsOf(next, page), places = placesOf(own, pinned);
    const old = places[id - 1], isPinned = !!old?.pinned, start = old ? old.id : id;
    const wanted = spanOf(key), smallest = key.live ? 2 : 1;
    // A pinned key shows on every page, so no page may have a key where it grows.
    const used = isPinned ? pages(next).map(name => placesOf(next.profiles[next.default_profile].pages[name], pinned)) : [places];
    const free = place => !place || place.key === old?.key;
    let span = 1;
    while (span < wanted && columnOf(start) + span < COLUMNS && used.every(list => free(list[start - 1 + span]))) span++;
    if (span < smallest) throw new Error('This key needs two places next to each other.');
    const placed = {...copy(key), id: start};
    if (span > 1) placed.span = span; else delete placed.span;
    const list = isPinned ? pinned : own;
    // Page keys hidden under the new one go too, or they would clash with it.
    const kept = list.filter(other => other !== old?.key && !overlaps(other, placed));
    list.splice(0, list.length, ...kept, placed);
    return next;
  }

  /* Swaps two places. A pinned key moves on every page, so each page's own key makes way for it. */
  function move(config, page, from, to) {
    checkPlace(from); checkPlace(to);
    const next = draft(config), profile = profileOf(next), {own, pinned} = listsOf(next, page), places = placesOf(own, pinned);
    const first = places[from - 1], second = places[to - 1];
    if (!first) throw new Error('There is no key there to move.');
    if (second?.key === first.key) return next;
    const start = first.id, end = second ? second.id : Math.min(to, to - columnOf(to) + COLUMNS - spanOf(first.key));
    const touchesPinned = first.pinned || second?.pinned;
    const moved = new Map([[start, end]]);
    first.key.id = end;
    if (second) { second.key.id = columnOf(start) + spanOf(second.key) > COLUMNS ? start - columnOf(start) + COLUMNS - spanOf(second.key) : start; moved.set(end, second.key.id); }
    const fixed = new Set([first.key, second?.key]);
    if (pinned.some((a, i) => pinned.some((b, j) => i < j && overlaps(a, b)))) throw new Error('A key that stays on every page is in the way.');
    for (const name of touchesPinned ? pages(next) : [page]) {
      const list = profile.pages[name], numbers = new Map(moved);
      const wasHidden = name === page ? key => !places.some(place => place?.key === key) : () => false;
      for (const key of [...list].sort((a, b) => fixed.has(b) - fixed.has(a))) {
        const others = [...pinned, ...list.filter(other => other !== key && !wasHidden(other))];
        const clash = others.find(other => overlaps(other, key));
        if (!clash || wasHidden(key)) continue;
        if (fixed.has(key) && !pinned.includes(clash) && !fixed.has(clash)) continue; // the neighbour makes way instead
        const taken = placesOf(others.filter(other => !pinned.includes(other)), pinned);
        const wide = spanOf(key);
        const old = [start, firstFree(taken, wide)].find(id => id && columnOf(id) + wide <= COLUMNS && taken.slice(id - 1, id - 1 + wide).every(place => !place));
        if (!old) throw new Error(NO_ROOM);
        numbers.set(key.id, old);
        key.id = old;
      }
      const newId = id => numbers.get(id) ?? id;
      list.forEach(key => renumber(key, newId));
    }
    pinned.forEach(key => renumber(key, id => moved.get(id) ?? id));
    return next;
  }

  function remove(config, page, id) {
    checkPlace(id);
    const next = draft(config), {own, pinned} = listsOf(next, page), place = placesOf(own, pinned)[id - 1];
    if (!place) return next;
    const list = place.pinned ? pinned : own;
    list.splice(list.indexOf(place.key), 1);
    return next;
  }

  /* Changes some fields of a key; a field set to undefined or null is taken away. */
  function edit(config, page, id, changes) {
    checkPlace(id);
    const place = at(config, page)[id - 1];
    if (!place) throw new Error('There is no key there to change.');
    const key = {...place.key, ...changes};
    for (const name of Object.keys(key)) if (key[name] === undefined || key[name] === null) delete key[name];
    return put(config, page, place.id, key);
  }

  function addPage(config) {
    const next = draft(config), profile = profileOf(next);
    let number = pages(next).length + 1;
    while (Object.hasOwn(profile.pages, `page${number}`)) number++;
    const page = `page${number}`;
    profile.pages[page] = [];
    profile.grids[page] = [COLUMNS, ROWS];
    return {config: next, page};
  }

  /* Text that is equal for equal values, whatever order their fields were written in. */
  function stable(value) {
    if (Array.isArray(value)) return `[${value.map(stable).join()}]`;
    if (!value || typeof value !== 'object') return JSON.stringify(value) ?? 'null';
    return `{${Object.keys(value).sort().filter(name => value[name] !== undefined).map(name => `${name}:${stable(value[name])}`).join()}}`;
  }

  const same = (a, b) => stable(a) === stable(b);
  /* What a key does. A widget has no actions, so what it shows is what makes it the same. */
  const purpose = key => key.actions?.length ? {actions: key.actions} : {live: key.live, gauge: key.gauge, label: key.live || key.gauge ? undefined : key.label};

  function find(config, key) {
    const wanted = stable(purpose(key));
    for (const page of pages(config)) {
      const place = at(config, page).find(item => item && !item.covered && stable(purpose(item.key)) === wanted);
      if (place) return {page, id: place.id};
    }
    return null;
  }

  function chosenScreens(config) {
    const chosen = (config.panel?.screens || DEFAULT_SCREENS).map(id => id === 'agents' ? 't3' : id);
    return chosen.includes('keys') ? chosen : ['keys', ...chosen];
  }

  function screens(config) {
    const chosen = chosenScreens(config);
    return SCREENS.map(([id, name, icon]) => ({id, name, icon, shown: chosen.includes(id), fixed: id === 'keys'}));
  }

  function setScreen(config, id, shown) {
    if (!SCREENS.some(screen => screen[0] === id)) throw new Error('The panel has no screen like that.');
    const next = copy(config), chosen = chosenScreens(config).filter(name => name !== id);
    if (shown || id === 'keys') chosen.splice(chosenScreens(config).includes(id) ? chosenScreens(config).indexOf(id) : chosen.length, 0, id);
    next.panel = {...next.panel, screens: chosen};
    return next;
  }

  const KEY_WORDS = {ctrl: 'Ctrl', win: 'Windows', esc: 'Esc', printscreen: 'Print Screen', pageup: 'Page Up', pagedown: 'Page Down', comma: ',', period: '.', slash: '/', minus: '-', equals: '='};
  const MEDIA_KEYS = {volumeup: 'Turns the volume up', volumedown: 'Turns the volume down', volumemute: 'Mutes or unmutes the sound',
    playpause: 'Plays or pauses music', medianext: 'Goes to the next track', mediaprev: 'Goes to the previous track', mediastop: 'Stops music'};
  const WINDOW_WORDS = {minimize: 'Minimises', maximize: 'Maximises', restore: 'Restores', close: 'Closes', topmost: 'Keeps on top', next_monitor: 'Moves to the next monitor', focus: 'Brings forward'};
  const nameKeys = keys => keys.split('+').map(key => KEY_WORDS[key] || key[0].toUpperCase() + key.slice(1)).join(' + ');
  const short = value => { const text = String(value ?? '').replace(/\s+/g, ' '); return text.length > 40 ? text.slice(0, 39) + '…' : text; };

  const PROGRAM_NAMES = {'explorer.exe': 'Files', 'wt.exe': 'Terminal', 'code.exe': 'VS Code', 'calc.exe': 'Calculator', 'taskmgr.exe': 'Task Manager', 'msedge.exe': 'Edge'};
  function targetName(target, label) {
    if (/^https?:/i.test(target)) return target.replace(/^https?:\/\/(www\.)?/i, '').replace(/\/$/, '');
    if (label) return label;
    if (/^ms-settings:/i.test(target)) return 'Windows Settings';
    const known = PROGRAM_NAMES[target.toLowerCase()];
    if (known) return known;
    const file = target.split(/[\\/]/).filter(Boolean).pop() || target, name = file.replace(/\.(exe|lnk)$/i, '');
    return name.charAt(0).toUpperCase() + name.slice(1);
  }

  function length(seconds) {
    if (!seconds) return '';
    if (seconds % 3600 === 0) return `${seconds / 3600} hour `;
    return seconds % 60 ? `${seconds} second ` : `${seconds / 60} minute `;
  }

  function describeAudio(action) {
    const what = action.target === 'mic' ? 'the microphone' : action.target === 'speaker' ? 'the sound' : targetName(action.target.slice(4));
    return {mute: `Mutes ${what}`, unmute: `Unmutes ${what}`, volume: `Sets ${what} to ${action.value}%`, up: `Turns ${what} up`, down: `Turns ${what} down`}[action.op]
      || `Mutes or unmutes ${what}`;
  }

  const SENTENCES = {
    hotkey: a => MEDIA_KEYS[a.keys] || `Presses ${nameKeys(a.keys)}`, text: a => `Types “${short(a.text)}”`, open: (a, label) => `Opens ${short(targetName(a.target, label))}`,
    button: a => `Presses ${a.name || 'a button'} in ${targetName(a.process || 'the program')}`, audio: describeAudio,
    window: a => a.op === 'focus' ? `Brings ${targetName(a.process || '')} forward` : `${WINDOW_WORDS[a.op] || 'Changes'} the window`,
    timer: a => `Starts or pauses a ${length(a.seconds)}timer`, counter: () => 'Changes a counter', clipboard: a => `${a.paste ? 'Pastes' : 'Copies'} “${short(a.text)}”`,
    page: a => `Goes to the page ${a.page}`, folder: a => `Opens the folder ${a.page}`, back: () => 'Goes back', home: () => 'Goes to the first page',
    profile: a => `Switches to ${a.profile}`, profile_lock: () => 'Keeps these keys while you switch programs', panel_lock: () => 'Locks the panel',
    delay: a => `Waits ${(a.ms ?? 100) / 1000} seconds`, script: a => `Runs ${targetName(a.path)}`, shell: () => 'Runs a command', http: a => `Calls ${short(targetName(a.url))}`,
    media: a => a.op === 'repeat' ? 'Turns repeat on or off' : 'Turns shuffle on or off', mouse: () => 'Uses the mouse', screen: () => 'Changes what the panel shows',
    press: () => 'Presses another key', state: () => 'Changes how a key looks', plugin: () => 'Uses a plug-in', remote_media: () => 'Controls music on another device',
    set: () => 'Remembers a value', toggle: () => 'Turns something on or off', homeassistant: () => 'Controls your home'};

  function describeAction(action, label) { return SENTENCES[action.type]?.(action, label) || 'Does something this version does not know'; }

  function describe(key) {
    const actions = key.actions || [];
    if (!actions.length) return key.live || key.gauge ? `Shows ${key.label || 'live information'}` : 'Does nothing yet';
    const parts = actions.map((action, i) => describeAction(action, actions.length === 1 ? key.label : ''));
    return parts.map((part, i) => i ? part[0].toLowerCase() + part.slice(1) : part).join(', then ');
  }

  globalThis.GrabModel = {pages, at, firstEmpty, put, move, remove, edit, addPage, find, screens, setScreen, same, describe, describeAction};
})();
