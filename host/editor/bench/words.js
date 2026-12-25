/* Turns typed words into suggestions, the best one first. */
import { BLUE, CYAN, GREEN, RED, audio, catalogue, open, timerKey } from './catalogue.js';
import { describe } from './describe.js';
import { at, screens } from './model.js';
import { shortcutKey, typedShortcut } from './shortcuts.js';

const MOST = 8;
const FALLBACK = [
  { title: 'Open a file or program…', detail: 'Choose it on this PC', do: { kind: 'file' } },
  { title: 'Record a shortcut…', detail: 'Press the keys you want', do: { kind: 'shortcut' } },
];

const plain = (text) =>
  String(text ?? '')
    .toLowerCase()
    .replace(/[^\p{L}\p{N}+]+/gu, ' ')
    .trim();
const tight = (text) => plain(text).replace(/ /g, '');
const trim = (text) =>
  text
    .trim()
    .replace(/^(?:the|my|a|an)\s+/i, '')
    .replace(/\s+(?:key|button|please)$/i, '')
    .trim();

const FILLER = new Set(['my', 'the', 'a', 'an', 'please', 'turn', 'take', 'pc', 'computer']);
const VAGUE = new Set(['on', 'off', 'up', 'down', 'away', 'it']); // these say nothing without another word
/* The words that matter: "turn the volume up" is "volume up". Empty when nothing useful is left. */
function core(text) {
  const words = plain(text)
    .split(' ')
    .filter((word) => !FILLER.has(word));
  return words.every((word) => VAGUE.has(word)) ? '' : words.join(' ');
}

/* 0 = no match; higher is better. */
function score(query, name, extra = '') {
  const wanted = plain(query),
    own = plain(name),
    all = `${own} ${plain(extra)}`;
  if (!wanted) return 0;
  if (own === wanted || tight(name) === tight(query)) return 100;
  if (own.startsWith(wanted)) return 80;
  if (own.split(' ').some((word) => word.startsWith(wanted))) return 65;
  if (wanted.split(' ').every((word) => all.split(' ').some((other) => other.startsWith(word)))) return 50;
  return wanted.length > 2 && own.includes(wanted) ? 30 : 0;
}

const best = (list, rate) =>
  list
    .map((item) => ({ item, points: rate(item) }))
    .filter((entry) => entry.points)
    .sort((a, b) => b.points - a.points)
    .map((entry) => entry.item);

function placed(context, name) {
  if (!context.config || !context.page) return null;
  const places = at(context.config, context.page).filter((place) => place && !place.covered);
  return best(places, (place) => score(name, place.key.label))[0] || null;
}

const address = (text) => {
  const url = /^https?:\/\//i.test(text) ? text : `https://${text}`;
  if (
    /\s/.test(text) ||
    !/^(?:https?:\/\/)?(?:localhost|[\w-]+(?:\.[\w-]+)*\.[a-z]{2,})(?::\d+)?(?:[/?#]\S*)?$/i.test(text)
  )
    return null;
  if (!URL.canParse(url)) return null;
  return /\.(?:exe|lnk|bat|cmd|ps1|txt|pdf|docx?|xlsx?|png|jpe?g|zip)$/i.test(text) && !/^https?:/i.test(text)
    ? null
    : url;
};
function linkKey(url) {
  const host = new URL(url).hostname.replace(/^www\./, ''),
    name = host.split('.')[0];
  return open(name.charAt(0).toUpperCase() + name.slice(1), 'lc:e0e8', BLUE, url);
}

const add = (key, title = `Add ${key.label}`) => ({ title, detail: describe(key), do: { kind: 'add', key } });

/* "mute discord": a key for that program's own sound. Only an .exe name says which program it is. */
function muteProgram(text, context) {
  const wanted = core(/^(?:un)?mute (.+)$/.exec(core(text))?.[1]);
  const listed = (context.programs || []).map(({ name, target }) => ({
    name,
    file: String(target).split(/[\\/]/).pop(),
  }));
  const usable = listed.filter(({ file }) => /^[\w.-]{1,64}\.exe$/i.test(file) && !/^update\.exe$/i.test(file)); // Update.exe only starts another program
  const program = best(usable, (item) => score(wanted, item.name))[0];
  return program
    ? [{ points: 50, answer: add(audio(`Mute ${program.name}`, 'lc:e1ac', RED, `app:${program.file}`, 'toggle')) }]
    : [];
}

function named(text, context) {
  const found = muteProgram(text, context),
    short = core(text);
  const rate = (name, extra) => Math.max(score(text, name, extra), score(short, name, extra) * 0.9);
  for (const { key, words } of catalogue()) found.push({ points: rate(key.label, words), answer: add(key) });
  for (const { name, target } of context.programs || []) {
    found.push({
      points: rate(name) * 1.01,
      answer: { title: `Add ${name}`, detail: `Opens ${name}`, do: { kind: 'program', target, name } },
    });
  }
  const seen = new Set();
  return found
    .filter((entry) => entry.points)
    .sort((a, b) => b.points - a.points)
    .map((entry) => entry.answer)
    .filter((answer) => !seen.has(answer.title) && seen.add(answer.title));
}

/* Without the end of a sentence. */
const withoutEnd = (text) => text.replace(/[.!?]+$/, '');

const UNITS = { s: 1, m: 60, h: 3600 };
/* Each rule gets the match and the context, and returns its suggestions (none when it does not fit after all). */
const RULES = [
  [
    /^(?:swap|switch|exchange)\s+(.+?)\s+(?:and|with|for)\s+(.+)$/i,
    ([, a, b], context) => {
      const from = placed(context, trim(a)),
        to = placed(context, trim(b));
      if (!from || !to || from.id === to.id) return [];
      return [
        {
          title: `Swap ${from.key.label} and ${to.key.label}`,
          detail: '',
          do: { kind: 'swap', page: context.page, from: from.id, to: to.id },
        },
      ];
    },
  ],
  [
    /^(hide|show|remove|add|turn off|turn on)\s+(.+?)(?:\s+(?:screen|tab))?$/i,
    ([, verb, name], context) => {
      if (!context.config) return [];
      const shown = /show|add|on$/i.test(verb),
        wanted = tight(trim(name));
      return screens(context.config)
        .filter((screen) => !screen.fixed && tight(screen.name) === wanted)
        .map((screen) => ({
          title: `${shown ? 'Show' : 'Hide'} the ${screen.name} screen`,
          detail: screen.shown === shown ? `It is ${shown ? 'shown' : 'hidden'} already` : '',
          do: { kind: 'screen', id: screen.id, shown },
        }));
    },
  ],
  [
    /^(?:remove|delete|take away|take off|get rid of|clear)\s+(.+)$/i,
    ([, name], context) => {
      const place = placed(context, trim(name));
      return place
        ? [
            {
              title: `Remove ${place.key.label}`,
              detail: place.pinned ? 'It goes from every page' : '',
              do: { kind: 'remove', page: context.page, id: place.id },
            },
          ]
        : [];
    },
  ],
  [
    /^(?:(?:add|set|start)\s+)?(?:an?\s+)?(?:timer\s+(?:for\s+|of\s+)?)?(\d+(?:\.\d+)?)[\s-]*(s|m|h)(?:ec(?:ond)?s?|in(?:ute)?s?|(?:ou)?rs?)?(?:\s+timer)?$/i,
    ([, amount, unit]) => {
      const seconds = Math.round(amount * UNITS[unit.toLowerCase()]);
      return seconds >= 1 && seconds <= 604800
        ? [add(timerKey(seconds), `Add a ${timerKey(seconds).label.replace(/ timer$/, '')} timer`)]
        : [];
    },
  ],
];
/* Rules for words that are used as they are, so these get the text with the . ! or ? at its end. */
const LITERAL_RULES = [
  [
    /^(?:rename|call|name)\s+(.+?)\s+(?:to|as|into)\s+(.+)$/i,
    ([, name, wanted], context) => {
      const place = placed(context, trim(name)),
        label = wanted.replace(/\.$/, '').trim();
      return place
        ? [
            {
              title: `Rename ${place.key.label} to ${label}`,
              detail: '',
              do: { kind: 'rename', page: context.page, id: place.id, label },
            },
          ]
        : [];
    },
  ],
  [
    /^(?:make|let|change|have)\s+(.+?)\s+(?:to\s+)?(?:open|go to|start|run|do|press|type)\s+(.+)$/i,
    (match, context) => {
      const place = placed(context, trim(match[1])),
        goal = match[2].trim();
      const typed = /\stype\s/i.test(match[0]) && textKey(goal);
      const key =
        typed ||
        direct(goal) ||
        direct(withoutEnd(goal)) ||
        named(trim(goal), context).find((answer) => answer.do.kind === 'add')?.do.key ||
        programKey(goal, context);
      return place && key
        ? [
            {
              title: `Make ${place.key.label} do this instead`,
              detail: describe(key),
              do: { kind: 'replace', page: context.page, id: place.id, key },
            },
          ]
        : [];
    },
  ],
  [/^(?:type|write)\s+(.+)$/is, ([, text]) => [add(textKey(text), `Type “${text}”`)]],
];

const textKey = (text) => ({
  label: text.trim().slice(0, 16),
  icon: 'lc:e198',
  color: CYAN,
  actions: [{ type: 'text', text }],
});
/* A web address or a shortcut, which say exactly what the key does. */
function direct(text) {
  const url = address(text),
    keys = typedShortcut(text);
  return url ? linkKey(url) : keys ? shortcutKey(keys) : null;
}
function programKey(text, context) {
  const program = best(context.programs || [], (item) => score(trim(text), item.name))[0];
  return program ? open(program.name, 'app', GREEN, program.target) : null;
}

/* `context` holds the config, the page and the installed programs. Each answer has a title, a detail and what to `do`. */
export function read(text, context = {}) {
  const typed = String(text ?? '').trim(),
    said = withoutEnd(typed);
  if (!said) return structuredClone(FALLBACK);
  const follow = (rules, words) =>
    rules.flatMap(([pattern, answer]) => {
      const match = pattern.exec(words);
      return match ? answer(match, context) : [];
    });
  const answers = [...follow(RULES, said), ...follow(LITERAL_RULES, typed)];
  const nameIn = (words) => trim(words.replace(/^(?:please\s+)?(?:add|open|launch|start|put|press|i want)\s+/i, '')),
    name = nameIn(said),
    exact = direct(nameIn(typed)) || direct(name); // "ctrl+." needs its dot
  if (exact) answers.push(add(exact));
  if (!answers.length || /^add\s/i.test(said)) answers.push(...named(name, context));
  return structuredClone([...answers.slice(0, MOST - FALLBACK.length), ...FALLBACK]);
}
