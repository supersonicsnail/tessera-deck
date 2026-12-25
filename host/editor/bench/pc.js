/* Talks to host/tessera_app.py: the saved keys, the programs on this PC, and trying a key. */
import { forPanel, same } from './model.js';

let session = '';
let lastSeen = null; // the config as it was last read or saved, to tell which side changed a part
let opening = null;
try {
  session = sessionStorage.getItem('deck-session') || '';
} catch {} // storage is off: the session lasts until the page is loaded again

/* The one-time code in the address is traded once for this page's session key. */
function open() {
  return (opening ??= (async () => {
    const code = location.hash.slice(1);
    if (!code) return;
    history.replaceState(null, '', location.pathname);
    const response = await fetch('/api/session', {
      method: 'POST',
      body: '{}',
      headers: { 'Content-Type': 'application/json', 'X-Deck-Launch': code },
    });
    if (!response.ok) throw new Error('Open this again from the Tessera icon by the clock.');
    session = (await response.json()).session;
    try {
      sessionStorage.setItem('deck-session', session);
    } catch {}
  })());
}

async function api(path, data) {
  await open();
  const response = await fetch('/api/' + path, {
    method: data === undefined ? 'GET' : 'POST',
    credentials: 'same-origin',
    headers: { 'Content-Type': 'application/json', 'X-Deck-Request': '1', 'X-Deck-Session': session },
    body: data === undefined ? undefined : JSON.stringify(data),
  });
  const result = await response.json();
  if (!response.ok) throw Object.assign(new Error(result.error || 'That did not work.'), { status: response.status });
  return result;
}
const command = (name, data = {}) => api('command/' + name, data);

/* How the panel is connected: 'usb', 'wifi' or 'off'. */
export async function status() {
  const device = (await api('status')).device || {};
  if (!device.connected) return 'off';
  return String(device.port || '').startsWith('wifi:') ? 'wifi' : 'usb';
}

export async function load() {
  await open();
  const [state, icons, installed, link] = await Promise.all([api('config'), api('icons'), api('programs'), status()]);
  if (state.error) throw new Error(state.error);
  lastSeen = forPanel(state.config);
  return {
    config: lastSeen,
    revision: state.revision,
    programs: installed.programs,
    link,
    icons: Object.fromEntries(icons.icons.map((icon) => [icon.id, icon.svg])),
  };
}

/* The file was changed elsewhere: keep both changes, unless both touched the same part. */
async function merge(mine) {
  const disk = await api('config'),
    theirs = forPanel(disk.config),
    merged = {};
  for (const part of new Set([...Object.keys(theirs), ...Object.keys(mine)])) {
    const iChanged = !same(mine[part], lastSeen[part]),
      theyChanged = !same(theirs[part], lastSeen[part]);
    if (iChanged && theyChanged && !same(mine[part], theirs[part]))
      throw new Error('Your keys were changed in another window. Close this one and open it again.');
    const value = iChanged ? mine[part] : theirs[part];
    if (value !== undefined) merged[part] = value;
  }
  return { config: merged, revision: disk.revision };
}

/* Saves the keys. `merged` is only there when another window had changed something: the keys with both changes. */
export async function save(config, revision) {
  let sent = { config, revision },
    merged = null;
  for (let tries = 0; ; tries++) {
    try {
      const saved = await api('config', sent);
      lastSeen = forPanel(saved.config);
      return { revision: saved.revision, merged };
    } catch (error) {
      if (error.status !== 409 || tries > 2) throw error;
      sent = await merge(config);
      merged = sent.config;
    }
  }
}

const opens = (program) => ({
  label: program.name,
  icon: program.icon || 'folder',
  color: '#64B5F6',
  actions: [{ type: 'open', target: program.target, process: program.process || '', reuse: program.reuse !== false }],
});
export const programKey = async (target) => opens(await command('program', { target }));

/* Asks for a file or program: a key that opens it, or null when nothing was chosen. */
export async function pickFile() {
  const found = await command('pick-to-open');
  if (found.target) return opens(found);
  if (!found.path) return null;
  const name = found.path
    .split(/[\\/]/)
    .pop()
    .replace(/\.[^.]+$/, '');
  return { label: name, icon: 'folder', color: '#64B5F6', actions: [{ type: 'open', target: found.path }] };
}

/* Runs a key once on this PC, saved or not. */
export const tryKey = (key) => command('try-key', { key });
