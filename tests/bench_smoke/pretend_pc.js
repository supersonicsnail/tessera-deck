/* Stands in for host/tessera_app.py: gives the browser the real page, and answers it like a PC with a few programs. */
import { readFileSync } from 'node:fs';
import { extname, join } from 'node:path';

const ROOT = join(import.meta.dirname, '../..');
const readJson = (path) => JSON.parse(readFileSync(join(ROOT, path), 'utf8'));
const ICONS = readJson('vendor/lucide/catalog.json').icons;
export const defaultKeys = readJson('host/profiles.default.json');

const TYPES = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css', '.woff2': 'font/woff2' };
export const ADDRESS = 'http://localhost/bench/'; // never reached: PretendPc answers for it

const PROGRAMS = [
  { name: 'Blender', target: 'C:\\Apps\\blender.exe', process: 'blender.exe', icon: 'im:0123456789ab' },
  { name: 'Discord', target: 'C:\\Apps\\discord.exe', process: 'discord.exe' },
  { name: 'Spotify', target: 'C:\\Apps\\spotify.exe', process: 'spotify.exe' },
];

/* One red pixel: Blender's own icon. */
const RED_DOT = Buffer.from(
  'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8DwHwAFBQIAX8jx0gAAAABJRU5ErkJggg==',
  'base64',
);

/* ---- keys to start with: one full row and a bit, so that there are empty places ---- */
const program = (label) => ({
  label,
  icon: 'lc:e0d7',
  color: '#64B5F6',
  actions: [{ type: 'open', target: `${label}.exe` }],
});
const micSteps = [{ type: 'audio', target: 'mic', op: 'toggle' }];
const mic = {
  label: 'Mic',
  icon: 'lc:e118',
  color: '#FFB74D',
  bind: 'mic_muted',
  states: [
    { label: 'Mic live', actions: micSteps },
    { label: 'Mic muted', actions: micSteps },
  ],
};
const home = { label: 'Home', icon: 'lc:e0f5', color: '#64B5F6', actions: [{ type: 'home' }] };
const inPlaces = (keys, first = 1) => keys.map((key, index) => ({ id: first + index, ...key }));

export const FIRST_EMPTY = 9; // the place, counted from 0, on the first page of fewKeys
export const fewKeys = {
  default_profile: 'main',
  auto_profiles: false,
  profiles: {
    main: {
      match: [],
      pinned: inPlaces([home, program('Focus')], 22),
      pinned_grid: [7, 4],
      grids: { main: [7, 4], page2: [7, 4] },
      pages: {
        main: inPlaces(
          ['Files', 'Terminal', 'Chrome', 'Paint', 'Word', 'Excel', 'Outlook', 'Steam', 'Edge'].map(program),
        ),
        page2: inPlaces([program('Notes'), mic]),
      },
    },
  },
};

export class PretendPc {
  constructor(config) {
    this.disk = { config: structuredClone(config), revision: 1 };
    this.device = { connected: true, port: 'wifi:panel' };
    this.tried = []; // the keys that were tried
    this.delays = {}; // of a command, in milliseconds
  }

  /* The keys of a page as they were saved, by place. */
  saved(page) {
    return Object.fromEntries(this.disk.config.profiles.main.pages[page].map((key) => [key.id - 1, key]));
  }

  async connect(page) {
    await page.route('**/*', async (route) => {
      const { pathname } = new URL(route.request().url());
      if (pathname.startsWith('/bench/')) return this.sendFile(route, pathname.slice('/bench/'.length) || 'index.html');
      if (pathname === '/api/image/im:0123456789ab') return route.fulfill({ body: RED_DOT, contentType: 'image/png' });
      if (!pathname.startsWith('/api/')) return route.abort();
      const { status = 200, ...json } = await this.answer(
        pathname.slice('/api/'.length),
        route.request().postDataJSON(),
      );
      return route.fulfill({ status, json });
    });
  }

  sendFile(route, name) {
    const body = readFileSync(join(ROOT, 'host/editor/bench', name));
    return route.fulfill({ body, contentType: TYPES[extname(name)] });
  }

  async answer(name, data) {
    if (this.delays[name]) await new Promise((done) => setTimeout(done, this.delays[name]));
    switch (name) {
      case 'config':
        return data ? this.save(data) : this.disk;
      case 'icons':
        return { icons: ICONS };
      case 'programs':
        return { programs: PROGRAMS.map(({ name, target }) => ({ name, target })) };
      case 'status':
        return { device: this.device };
      case 'command/program':
        return PROGRAMS.find(({ target }) => target === data.target) ?? { name: data.target, target: data.target };
      case 'command/pick-to-open':
        return { path: 'C:\\Users\\Sam\\Documents\\Science project.docx' };
      case 'command/try-key':
        this.tried.push(data.key);
        return { message: `${data.key.label} done` };
      default:
        return { status: 404, error: `The pretend PC does not know ${name}` };
    }
  }

  save({ config, revision }) {
    if (revision !== this.disk.revision) return { status: 409, error: 'The keys were changed elsewhere' };
    this.disk = { config, revision: revision + 1 };
    return this.disk;
  }
}
