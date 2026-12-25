/* Turns typed words and pressed shortcuts into suggestions, and lists useful keys that no desktop picture can show. */
(() => {
  'use strict';
  const BLUE = '#64B5F6', CYAN = '#4DD0E1', GREEN = '#35D07F', PURPLE = '#B388FF', ORANGE = '#FFB74D', RED = '#FF8A80', GREY = '#90A4AE';
  const MOST = 8;
  const FALLBACK = [{title: 'Open a file or program…', detail: 'Choose it on this PC', do: {kind: 'file'}},
    {title: 'Record a shortcut…', detail: 'Press the keys you want', do: {kind: 'shortcut'}}];

  const hot = (label, icon, color, keys) => ({label, icon, color, actions: [{type: 'hotkey', keys}]});
  const open = (label, icon, color, target) => ({label, icon, color, actions: [{type: 'open', target}]});
  const audio = (label, icon, color, target, op) => ({label, icon, color, actions: [{type: 'audio', target, op, ...(op === 'toggle' ? {} : {step: 5})}]});
  const widget = (label, icon, live) => ({label, icon, color: CYAN, span: 2, live, actions: []});
  const win = (label, icon, op) => ({label, icon, color: GREY, actions: [{type: 'window', op}]});

  function timer(seconds) {
    const label = seconds % 60 ? `${seconds} sec` : seconds % 3600 ? `${seconds / 60} min` : `${seconds / 3600} hour`;
    const name = `timer-${seconds}`, full = `${label} timer`;
    return {label: full.length <= 14 ? full : label, icon: 'lc:e1e0', color: ORANGE, span: 2, live: `timer:${name}`,
      actions: [{type: 'timer', name, op: 'toggle', seconds, notify: `${full} finished`, sound: true}],
      hold_actions: [{type: 'timer', name, op: 'stop'}]};
  }

  const LIST = [
    ['This PC', 'lock computer away', hot('Lock PC', 'lc:e10b', GREY, 'win+l')],
    ['This PC', 'sleep suspend standby', {label: 'Sleep', icon: 'lc:e11e', color: PURPLE, confirm: true,
      actions: [{type: 'shell', command: 'rundll32.exe powrprof.dll,SetSuspendState 0,1,0'}]}],
    ['This PC', 'screen capture snip picture snipping', hot('Screenshot', 'lc:e064', GREEN, 'win+shift+s')],
    ['This PC', 'record screen video game bar', hot('Record screen', 'lc:e1a5', RED, 'win+alt+r')],
    ['This PC', 'show desktop hide windows', hot('Show desktop', 'lc:e11d', BLUE, 'win+d')],
    ['This PC', 'task manager processes', hot('Task Manager', 'lc:e038', GREY, 'ctrl+shift+esc')],
    ['This PC', 'search find', hot('Search', 'lc:e151', BLUE, 'win+s')],
    ['This PC', 'project second screen monitor display', hot('Displays', 'lc:e066', BLUE, 'win+p')],
    ['This PC', 'notifications centre alerts', hot('Notifications', 'lc:e059', ORANGE, 'win+n')],
    ['Sound', 'louder sound up', audio('Volume up', 'lc:e1ab', GREEN, 'speaker', 'up')],
    ['Sound', 'quieter sound down', audio('Volume down', 'lc:e1aa', GREEN, 'speaker', 'down')],
    ['Sound', 'mute sound silence speaker volume', audio('Mute sound', 'lc:e1ac', RED, 'speaker', 'toggle')],
    ['Sound', 'mic mute microphone', audio('Mute mic', 'lc:e119', RED, 'mic', 'toggle')],
    ['Music', 'play pause music media', hot('Play or pause', 'lc:e13c', PURPLE, 'playpause')],
    ['Music', 'next track song skip', hot('Next track', 'lc:e160', PURPLE, 'medianext')],
    ['Music', 'previous track song back', hot('Previous track', 'lc:e15f', PURPLE, 'mediaprev')],
    ['Live', 'timer countdown pomodoro focus', timer(1500)],
    ['Live', 'timer countdown tea', timer(300)],
    ['Live', 'time clock', widget('Clock', 'lc:e087', 'clock')],
    ['Live', 'cpu processor load usage', widget('Processor', 'lc:e0a9', 'cpu')],
    ['Live', 'ram memory usage', widget('Memory', 'lc:e445', 'ram')],
    ['Live', 'gpu graphics card usage', widget('Graphics card', 'lc:e1bf', 'gpu')],
    ['Live', 'date day today', widget('Date', 'lc:e063', 'date')],
    ['Editing', 'copy', hot('Copy', 'lc:e09e', BLUE, 'ctrl+c')],
    ['Editing', 'cut', hot('Cut', 'lc:e14e', BLUE, 'ctrl+x')],
    ['Editing', 'paste', hot('Paste', 'lc:e3e8', BLUE, 'ctrl+v')],
    ['Editing', 'undo', hot('Undo', 'lc:e2a1', BLUE, 'ctrl+z')],
    ['Editing', 'redo', hot('Redo', 'lc:e2a0', BLUE, 'ctrl+y')],
    ['Editing', 'save', hot('Save', 'lc:e14d', BLUE, 'ctrl+s')],
    ['Editing', 'clipboard history', hot('Clipboard history', 'lc:e086', BLUE, 'win+v')],
    ['Editing', 'emoji smiley symbols', hot('Emoji', 'lc:e164', ORANGE, 'win+period')],
    ['Windows', 'minimise minimize window', win('Minimise window', 'lc:e11b', 'minimize')],
    ['Windows', 'maximise maximize window', win('Maximise window', 'lc:e113', 'maximize')],
    ['Windows', 'close window quit', win('Close window', 'lc:e1b2', 'close')],
    ['Windows', 'next monitor move window', win('Other monitor', 'lc:e049', 'next_monitor')],
    ['Open', 'settings options', open('Settings', 'lc:e154', GREY, 'ms-settings:')],
    ['Open', 'night light blue warm', open('Night light', 'lc:e299', ORANGE, 'ms-settings:nightlight')],
    ['Open', 'bluetooth headphones', open('Bluetooth', 'lc:e05c', BLUE, 'ms-settings:bluetooth')],
    ['Open', 'wifi wi-fi internet network', open('Wi-Fi', 'lc:e1ae', BLUE, 'ms-settings:network-wifi')],
    ['Open', 'recycle bin rubbish trash deleted', open('Recycle Bin', 'lc:e18e', GREY, 'shell:RecycleBinFolder')],
    ['Open', 'downloads folder', open('Downloads', 'lc:e0b2', GREEN, 'shell:Downloads')],
    ['Open', 'calculator sums', open('Calculator', 'lc:e1bc', GREY, 'calc.exe')]
  ];
  const catalogue = () => LIST.map(([group, words, key]) => ({group, words, key: structuredClone(key)}));

  /* Shortcuts */
  const NAMED = {Enter: 'enter', Tab: 'tab', Escape: 'esc', Backspace: 'backspace', Delete: 'delete', Home: 'home', End: 'end', PageUp: 'pageup', PageDown: 'pagedown',
    ArrowLeft: 'left', ArrowRight: 'right', ArrowUp: 'up', ArrowDown: 'down', Insert: 'insert', PrintScreen: 'printscreen', ContextMenu: 'apps', CapsLock: 'capslock',
    AudioVolumeMute: 'volumemute', AudioVolumeDown: 'volumedown', AudioVolumeUp: 'volumeup', MediaPlayPause: 'playpause', MediaTrackNext: 'medianext', MediaTrackPrevious: 'mediaprev', MediaStop: 'mediastop'};
  const CODES = {Space: 'space', Comma: 'comma', Period: 'period', Slash: 'slash', Backquote: 'grave', BracketLeft: 'lbracket', BracketRight: 'rbracket',
    Minus: 'minus', Equal: 'equals', Semicolon: 'semicolon', Quote: 'quote', Backslash: 'backslash', NumpadEnter: 'enter'};
  const TYPED = {control: 'ctrl', windows: 'win', meta: 'win', escape: 'esc', return: 'enter', del: 'delete', '.': 'period', ',': 'comma', '/': 'slash', '-': 'minus', '=': 'equals', ';': 'semicolon'};
  const MODIFIERS = ['ctrl', 'shift', 'alt', 'win'];
  const PLAIN = new Set([...Object.values(NAMED), ...Object.values(CODES)]);
  const isKey = name => PLAIN.has(name) || /^([a-z0-9]|numpad\d|f([1-9]|1\d|2[0-4]))$/.test(name);

  /* The place of the key counts, not the letter it makes: Shift+1 is "shift+1", not "!". */
  function keyOf(event) {
    const code = event.code || '', plain = /^(?:Key([A-Z])|Digit(\d)|Numpad(\d)|(F\d+))$/.exec(code);
    if (plain) return (plain[1] || plain[2] || (plain[3] && `numpad${plain[3]}`) || plain[4]).toLowerCase();
    return CODES[code] || NAMED[event.key] || (event.key || '').toLowerCase();
  }

  function shortcut(event) {
    const key = keyOf(event);
    if (!isKey(key)) return null; // only Ctrl, Shift… so far, or a key the panel cannot press
    const held = [event.ctrlKey, event.shiftKey, event.altKey, event.metaKey];
    return [...MODIFIERS.filter((_, i) => held[i]), key].join('+');
  }

  function typedShortcut(text) {
    const parts = text.toLowerCase().split('+').map(part => TYPED[part.trim()] || part.trim()), key = parts.pop();
    if (!isKey(key) || !parts.every(part => MODIFIERS.includes(part)) || (!parts.length && !/^f\d+$/.test(key))) return null;
    return [...MODIFIERS.filter(name => parts.includes(name)), key].join('+');
  }

  /* Matching names */
  const plain = text => String(text ?? '').toLowerCase().replace(/[^\p{L}\p{N}+]+/gu, ' ').trim();
  const tight = text => plain(text).replace(/ /g, '');
  const trim = text => text.trim().replace(/^(?:the|my|a|an)\s+/i, '').replace(/\s+(?:key|button|please)$/i, '').trim();

  const FILLER = new Set(['my', 'the', 'a', 'an', 'please', 'turn', 'take', 'pc', 'computer']);
  const VAGUE = new Set(['on', 'off', 'up', 'down', 'away', 'it']); // these say nothing without another word
  /* The words that matter: "turn the volume up" is "volume up". Empty when nothing useful is left. */
  function core(text) {
    const words = plain(text).split(' ').filter(word => !FILLER.has(word));
    return words.every(word => VAGUE.has(word)) ? '' : words.join(' ');
  }

  /* 0 = no match; higher is better. */
  function score(query, name, extra = '') {
    const wanted = plain(query), own = plain(name), all = `${own} ${plain(extra)}`;
    if (!wanted) return 0;
    if (own === wanted || tight(name) === tight(query)) return 100;
    if (own.startsWith(wanted)) return 80;
    if (own.split(' ').some(word => word.startsWith(wanted))) return 65;
    if (wanted.split(' ').every(word => all.split(' ').some(other => other.startsWith(word)))) return 50;
    return wanted.length > 2 && own.includes(wanted) ? 30 : 0;
  }

  const best = (list, rate) => list.map(item => ({item, points: rate(item)})).filter(entry => entry.points).sort((a, b) => b.points - a.points).map(entry => entry.item);

  function placed(context, name) {
    if (!context.config || !context.page) return null;
    const places = GrabModel.at(context.config, context.page).filter(place => place && !place.covered);
    return best(places, place => score(name, place.key.label))[0] || null;
  }

  const address = text => {
    const url = /^https?:\/\//i.test(text) ? text : `https://${text}`;
    if (/\s/.test(text) || !/^(?:https?:\/\/)?(?:localhost|[\w-]+(?:\.[\w-]+)*\.[a-z]{2,})(?::\d+)?(?:[/?#]\S*)?$/i.test(text)) return null;
    return /\.(?:exe|lnk|bat|cmd|ps1|txt|pdf|docx?|xlsx?|png|jpe?g|zip)$/i.test(text) && !/^https?:/i.test(text) ? null : url;
  };
  function linkKey(url) {
    const host = new URL(url).hostname.replace(/^www\./, ''), name = host.split('.')[0];
    return open(name.charAt(0).toUpperCase() + name.slice(1), 'lc:e0e8', BLUE, url);
  }

  const add = (key, title = `Add ${key.label}`) => ({title, detail: GrabModel.describe(key), do: {kind: 'add', key}});

  /* "mute discord": a key for that program's own sound. Only an .exe name says which program it is. */
  function muteProgram(text, context) {
    const wanted = core(/^(?:un)?mute (.+)$/.exec(core(text))?.[1]);
    const running = (context.things || []).map(thing => ({name: thing.app, file: thing.key.actions?.[0]?.process}));
    const listed = (context.programs || []).map(({name, target}) => ({name, file: String(target).split(/[\\/]/).pop()}));
    const usable = [...running, ...listed].filter(({file}) => /^[\w.-]{1,64}\.exe$/i.test(file) && !/^update\.exe$/i.test(file)); // Update.exe only starts another program
    const program = best(usable, item => score(wanted, item.name))[0];
    return program ? [{points: 50, answer: add(audio(`Mute ${program.name}`, 'lc:e1ac', RED, `app:${program.file}`, 'toggle'))}] : [];
  }

  function named(text, context) {
    const found = muteProgram(text, context), short = core(text);
    const rate = (name, extra) => Math.max(score(text, name, extra), score(short, name, extra) * .9);
    for (const {key, words} of catalogue()) found.push({points: rate(key.label, words), answer: add(key)});
    for (const thing of context.things || []) found.push({points: rate(thing.name, thing.app) * 1.02, answer: add(thing.key, `Add ${thing.name}`)});
    for (const {name, target} of context.programs || []) {
      found.push({points: rate(name) * 1.01, answer: {title: `Add ${name}`, detail: `Opens ${name}`, do: {kind: 'program', target, name}}});
    }
    const seen = new Set();
    return found.filter(entry => entry.points).sort((a, b) => b.points - a.points).map(entry => entry.answer)
      .filter(answer => !seen.has(answer.title) && seen.add(answer.title));
  }

  const UNITS = {s: 1, m: 60, h: 3600};
  /* Each rule gets the match and the context, and returns its suggestions (none when it does not fit after all). */
  const RULES = [
    [/^(?:swap|switch|exchange)\s+(.+?)\s+(?:and|with|for)\s+(.+)$/i, ([, a, b], context) => {
      const from = placed(context, trim(a)), to = placed(context, trim(b));
      if (!from || !to || from.id === to.id) return [];
      return [{title: `Swap ${from.key.label} and ${to.key.label}`, detail: '', do: {kind: 'swap', page: context.page, from: from.id, to: to.id}}];
    }],
    [/^(hide|show|remove|add|turn off|turn on)\s+(.+?)(?:\s+(?:screen|tab))?$/i, ([, verb, name], context) => {
      if (!context.config) return [];
      const shown = /show|add|on$/i.test(verb), wanted = tight(trim(name));
      return GrabModel.screens(context.config).filter(screen => !screen.fixed && tight(screen.name) === wanted).map(screen =>
        ({title: `${shown ? 'Show' : 'Hide'} the ${screen.name} screen`, detail: screen.shown === shown ? `It is ${shown ? 'shown' : 'hidden'} already` : '', do: {kind: 'screen', id: screen.id, shown}}));
    }],
    [/^(?:remove|delete|take away|take off|get rid of|clear)\s+(.+)$/i, ([, name], context) => {
      const place = placed(context, trim(name));
      return place ? [{title: `Remove ${place.key.label}`, detail: place.pinned ? 'It goes from every page' : '', do: {kind: 'remove', page: context.page, id: place.id}}] : [];
    }],
    [/^(?:rename|call|name)\s+(.+?)\s+(?:to|as|into)\s+(.+)$/i, ([, name, label], context) => {
      const place = placed(context, trim(name));
      return place ? [{title: `Rename ${place.key.label} to ${label.trim()}`, detail: '', do: {kind: 'rename', page: context.page, id: place.id, label: label.trim()}}] : [];
    }],
    [/^(?:make|let|change|have)\s+(.+?)\s+(?:to\s+)?(?:open|go to|start|run|do|press|type)\s+(.+)$/i, (match, context) => {
      const place = placed(context, trim(match[1])), goal = match[2].trim();
      const typed = /\stype\s/i.test(match[0]) && textKey(goal);
      const key = typed || direct(goal) || named(trim(goal), context).find(answer => answer.do.kind === 'add')?.do.key || programKey(goal, context);
      return place && key ? [{title: `Make ${place.key.label} do this instead`, detail: GrabModel.describe(key), do: {kind: 'replace', page: context.page, id: place.id, key}}] : [];
    }],
    [/^(?:(?:add|set|start)\s+)?(?:an?\s+)?(?:timer\s+(?:for\s+|of\s+)?)?(\d+(?:\.\d+)?)[\s-]*(s|m|h)(?:ec(?:ond)?s?|in(?:ute)?s?|(?:ou)?rs?)?(?:\s+timer)?$/i, ([, amount, unit]) => {
      const seconds = Math.round(amount * UNITS[unit.toLowerCase()]);
      return seconds >= 1 && seconds <= 604800 ? [add(timer(seconds), `Add a ${timer(seconds).label.replace(/ timer$/, '')} timer`)] : [];
    }],
    [/^(?:type|write)\s+(.+)$/is, ([, text]) => [add(textKey(text), `Type “${text}”`)]]
  ];

  const textKey = text => ({label: text.trim().slice(0, 16), icon: 'lc:e198', color: CYAN, actions: [{type: 'text', text}]});
  const shortcutKey = keys => hot(keys.split('+').map(part => part[0].toUpperCase() + part.slice(1)).join('+'), 'lc:e284', CYAN, keys);
  /* A web address or a shortcut, which say exactly what the key does. */
  function direct(text) {
    const url = address(text), keys = typedShortcut(text);
    return url ? linkKey(url) : keys ? shortcutKey(keys) : null;
  }
  function programKey(text, context) {
    const program = best(context.programs || [], item => score(trim(text), item.name))[0];
    return program ? open(program.name, 'app', GREEN, program.target) : null;
  }

  function read(text, context = {}) {
    const said = String(text ?? '').trim().replace(/[.!?]+$/, '');
    if (!said) return structuredClone(FALLBACK);
    const answers = RULES.flatMap(([pattern, answer]) => { const match = pattern.exec(said); return match ? answer(match, context) : []; });
    const name = trim(said.replace(/^(?:please\s+)?(?:add|open|launch|start|put|press|i want)\s+/i, ''));
    const exact = direct(name);
    if (exact) answers.push(add(exact));
    if (!answers.length || /^add\s/i.test(said)) answers.push(...named(name, context));
    return structuredClone([...answers.slice(0, MOST - FALLBACK.length), ...FALLBACK]);
  }

  globalThis.GrabWords = {catalogue, read, shortcut};
})();
