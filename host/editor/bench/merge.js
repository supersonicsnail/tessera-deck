/* Two windows changed the same config: puts both changes together, key by key. */
import { overlaps } from './model.js';
import { same } from './same.js';

function clash() {
  throw new Error(
    'This was changed in another window too. You see that change now. Make yours again if you still want it.',
  );
}

/* What to keep of one thing that both may have changed; undefined means that it is gone. When both changed it,
   `within` looks at the parts of it. */
function choose(base, mine, theirs, within) {
  if (same(mine, base)) return theirs;
  if (same(theirs, base) || same(mine, theirs)) return mine;
  if (!base || !mine || !theirs) clash();
  return within(base, mine, theirs);
}

/* `within` says for each field how to look inside it; a field that is not in there is kept whole. */
function mergeFields(base, mine, theirs, within) {
  const merged = {};
  for (const name of Object.keys({ ...theirs, ...mine })) {
    const value = choose(base[name], mine[name], theirs[name], within(name) || clash);
    if (value !== undefined) merged[name] = value;
  }
  return merged;
}
const each = (within) => (base, mine, theirs) => mergeFields(base, mine, theirs, () => within);

const byId = (keys) => Object.fromEntries(keys.map((key) => [key.id, key]));
function mergeKeys(base, mine, theirs) {
  const lists = [base, mine, theirs].map(byId);
  // Both took the same key away. They may have moved it to two places, and then there would be two of it.
  if (base.some(({ id }) => !lists[1][id] && !lists[2][id])) clash();
  return Object.values(mergeFields(...lists, () => null));
}

/* The keys of a profile that one side added or changed, and whether it took any away or moved it. */
function changesOf(base, profile) {
  const keysOf = ({ pages, pinned }) =>
    Object.entries({ ...pages, '': pinned }).flatMap(([page, keys]) => keys.map((key) => ({ page, key })));
  const isIn = (list, { page, key }) => list.some((other) => other.page === page && same(other.key, key));
  const before = keysOf(base),
    after = keysOf(profile),
    changed = after.filter((one) => !isIn(before, one));
  return {
    changed,
    isAny: changed.length > 0 || before.some((one) => !isIn(after, one)),
    // A step that presses or changes another key names it by its place, and the other side may have put something else there.
    namesPlaces: /"type":"(press|state)"/.test(JSON.stringify(changed)),
  };
}

function mergeProfiles(base, mine, theirs) {
  const [ours, other] = [mine, theirs].map((profile) => changesOf(base, profile));
  if ((ours.namesPlaces && other.isAny) || (other.namesPlaces && ours.isAny)) clash();
  const isOnSamePage = (a, b) => a.page === b.page || !a.page || !b.page; // a pinned key is on every page
  if (ours.changed.some((a) => other.changed.some((b) => isOnSamePage(a, b) && overlaps(a.key, b.key)))) clash();
  const within = { pages: each(mergeKeys), pinned: mergeKeys, grids: each(clash) };
  return mergeFields(base, mine, theirs, (name) => within[name]);
}

/* `mine` with what `theirs` changed since `base`. Throws when both changed the same key or setting. The configs come from forPanel(). */
export const merge = (base, mine, theirs) =>
  mergeFields(base, mine, theirs, (name) => name === 'profiles' && each(mergeProfiles));
