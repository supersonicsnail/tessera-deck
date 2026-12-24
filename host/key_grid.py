"""The key grid: where a key sits on the panel, and how a page moves to a panel with another grid.

A panel shows its keys in a grid of `cols` x `rows` slots. Older panels are 6 x 3; a larger panel can
offer 7 x 4 or 8 x 4. A key's `id` is its slot number in a grid: 1-based, left to right, then top to
bottom, so slot = row * cols + col + 1. The same id therefore means a different place on another grid:
slot 7 is row 2, column 1 on 6 x 3 but row 1, column 7 on 7 x 4.

A stored page is never rewritten. Each page keeps the grid it was made on, and is converted only on the
way to the panel (`convert` and `place_page`). The rules:

1. A key keeps its row and column, counted from the top left. On a larger grid the new columns and
   rows start empty; going back to the smaller grid gives back exactly the same page.
2. A key whose first slot is outside the panel's grid is hidden, never deleted.
3. A wide key that runs past the right edge slides left just far enough to fit, if those slots are
   free. Otherwise it shrinks to the free slots after its first one, but a live key (a widget, music
   or a timer) stays at least 2 slots wide. If neither works, it is hidden. Keys that keep their
   place are placed before the wide keys that have to move.
4. Pinned keys are placed first, by the same rules. A page key whose first slot a pinned key uses is
   hidden, as the panel has always shown the pinned key there; a wide page key that runs into a
   pinned key shrinks or is hidden by rule 3, and never slides or shrinks onto one.

Actions such as `press` and `state` keep the stored numbers. Only the numbers that cross the panel
boundary are translated, with the slot map a placement returns (`Placement.slots` and `Placement.stored`).

The spec is docs/GRID.md; tests/fixtures/grid_cases.json holds its worked examples.
"""
from __future__ import annotations

import contextlib
import copy
import json
import re
from typing import Iterable, NamedTuple

MAX_COLS = 8
MAX_ROWS = 4
MAX_KEYS = 32
ACTION_LISTS = ('actions', 'hold_actions', 'double_actions')  # the step lists a key can have

# Why a key is hidden on the panel.
OUTSIDE = 'outside'    # its first slot is past the panel's last column or row
NO_ROOM = 'no-room'    # a wide key that could neither slide left nor shrink
COVERED = 'covered'    # a pinned key uses its slot


class Grid(NamedTuple):
    cols: int
    rows: int

    @property
    def keys(self) -> int:
        return self.cols * self.rows

    def __str__(self) -> str:
        return f'{self.cols}x{self.rows}'


def make_grid(cols, rows) -> Grid:
    """A checked grid. A panel reporting anything else is refused."""
    if type(cols) is not int or type(rows) is not int:
        raise ValueError('A key grid needs whole numbers of columns and rows')
    if not 1 <= cols <= MAX_COLS or not 1 <= rows <= MAX_ROWS or cols * rows > MAX_KEYS:
        raise ValueError(f'A key grid has 1-{MAX_COLS} columns, 1-{MAX_ROWS} rows and at most {MAX_KEYS} keys, not {cols}x{rows}')
    return Grid(cols, rows)


DEFAULT = Grid(6, 3)  # a page or a panel that names no grid
# The grid the one supported panel (the 10.1" board) starts on: what the editor and new pages use before a panel was seen.
PANEL_DEFAULT = Grid(7, 4)
GRID_TEXT = re.compile(r'\s*(\d{1,2})\s*[x×X]\s*(\d{1,2})\s*')


def parse_grid(value) -> Grid:
    """A grid from a page's stamp `[cols, rows]`, or from text such as `7x4` (an environment variable, the command line)."""
    if isinstance(value, str):
        match = GRID_TEXT.fullmatch(value)
        if not match:
            raise ValueError(f'Write a key grid as columns x rows, such as 7x4, not {value!r}')
        return make_grid(int(match[1]), int(match[2]))
    if isinstance(value, (list, tuple)) and len(value) == 2:
        return make_grid(value[0], value[1])
    raise ValueError('A key grid is [columns, rows]')


def stamp(grid: Grid) -> list:
    """How a page records its grid in profiles.json."""
    return [grid.cols, grid.rows]


def page_grid(value) -> Grid:
    """The grid of a stored page: a page without a stamp (older files, imported bundles) is 6 x 3."""
    return DEFAULT if value is None else parse_grid(value)


def grid_from_info(info: dict) -> Grid:
    """The panel's grid from its `get_info` reply. Firmware without the fields is 6 x 3; half a grid is refused."""
    if 'cols' not in info and 'rows' not in info:
        return DEFAULT
    return make_grid(info.get('cols'), info.get('rows'))


def grids_from_info(info: dict) -> list:
    """The grids the panel can switch between; a panel without a `grids` list offers only the one it reports."""
    current = grid_from_info(info)
    if 'grids' not in info:
        return [current]
    offered = info['grids']
    if not isinstance(offered, list) or not offered:
        raise ValueError('The panel reported an empty list of key grids')
    grids = [parse_grid(value) for value in offered]
    if len(set(grids)) != len(grids) or current not in grids:
        raise ValueError(f'The panel reported grids {", ".join(map(str, grids))} and uses {current}')
    return grids


def cell(slot: int, grid: Grid) -> tuple:
    """(row, col) of a slot, both from 0."""
    if type(slot) is not int or not 1 <= slot <= grid.keys:
        raise ValueError(f'Choose a key from 1 to {grid.keys}')
    return divmod(slot - 1, grid.cols)


def slot_at(row: int, col: int, grid: Grid) -> int:
    if not (0 <= row < grid.rows and 0 <= col < grid.cols):
        raise ValueError(f'Row {row + 1}, column {col + 1} is outside the {grid} grid')
    return row * grid.cols + col + 1


def parse_key(value, grid: Grid) -> int:
    """A key someone typed: its number (`8`), or its row and column from 1 (`2:1`)."""
    text = str(value).strip() if type(value) is not bool else ''
    if re.fullmatch(r'\d{1,3}', text):
        cell(int(text), grid)  # refuses a number outside the grid
        return int(text)
    match = re.fullmatch(r'(\d{1,2})\s*:\s*(\d{1,2})', text)
    if not match:
        raise ValueError(f'Choose a key from 1 to {grid.keys}, or a row:column such as 2:1')
    row, col = int(match[1]), int(match[2])
    if not (1 <= row <= grid.rows and 1 <= col <= grid.cols):
        raise ValueError(f'The {grid} grid has rows 1-{grid.rows} and columns 1-{grid.cols}')
    return slot_at(row - 1, col - 1, grid)


def span_of(button: dict) -> int:
    return button.get('span', 1)


def min_span(button: dict) -> int:
    """A live key needs room for its text, so it never shrinks below 2 slots."""
    return 2 if button.get('live') else 1


def span_fits(slot: int, span: int, grid: Grid) -> bool:
    """A key `span` slots wide starting at `slot` stays inside the grid and on one row."""
    if type(slot) is not int or not 1 <= slot <= grid.keys:
        return False
    return (slot - 1) % grid.cols + span <= grid.cols


def cells_of(buttons: Iterable, grid: Grid) -> set:
    """Every (row, col) the keys cover, wide keys included."""
    covered = set()
    for button in buttons:
        row, col = cell(button['id'], grid)
        covered.update((row, col + extra) for extra in range(span_of(button)))
    return covered


class Placement(NamedTuple):
    """Keys as the panel shows them, the hidden ones with a reason, and stored id -> panel slot (None when hidden)."""
    buttons: list
    hidden: list
    slots: dict

    def stored(self, shown: int):
        """The stored id of the key the panel shows at `shown`, which may be any slot a wide key covers; None if empty."""
        for button in self.buttons:
            if button['id'] <= shown < button['id'] + span_of(button):
                return next(stored for stored, slot in self.slots.items() if slot == button['id'])
        return None


def _moved(button: dict, slot: int, span: int, deep: bool) -> dict:
    out = copy.deepcopy(button) if deep else dict(button)
    out['id'] = slot
    if span > 1:
        out['span'] = span
    else:
        out.pop('span', None)
    return out


def convert(buttons: list, source: Grid, target: Grid, taken: Iterable = (), deep: bool = True) -> Placement:
    """Place a page made on `source` on a panel with the `target` grid; `taken` holds (row, col) cells in use already.

    The input is not changed; the keys returned are deep copies, or shallow ones with deep=False (the host, which builds
    the panel's entries from them and never changes them).
    """
    used = set(taken)
    shown, hidden, slots, overflow = [], [], {}, []

    def free(row, col, span):
        return all((row, col + extra) not in used for extra in range(span))

    def place(button, row, col, span):
        used.update((row, col + extra) for extra in range(span))
        moved = _moved(button, slot_at(row, col, target), span, deep)
        shown.append(moved)
        slots[button['id']] = moved['id']

    def hide(button, reason):
        hidden.append((button, reason))
        slots[button['id']] = None

    for button in sorted(buttons, key=lambda b: b['id']):
        row, col = cell(button['id'], source)
        span = span_of(button)
        if row >= target.rows or col >= target.cols:
            hide(button, OUTSIDE)
        elif (row, col) in used:
            hide(button, COVERED)
        elif col + span <= target.cols and free(row, col, span):
            place(button, row, col, span)
        else:
            overflow.append((button, row, col, span))  # a wide key that needs to move: after the keys that keep their place
    for button, row, col, span in overflow:
        start = target.cols - span
        if 0 <= start < col and free(row, start, span):
            place(button, row, start, span)
            continue
        room = next((width for width in range(min(span, target.cols - col), min_span(button) - 1, -1) if free(row, col, width)), 0)
        if room:
            place(button, row, col, room)
        else:
            hide(button, NO_ROOM)
    shown.sort(key=lambda b: b['id'])
    return Placement(shown, hidden, slots)


class PagePlacement(NamedTuple):
    """A page and its profile's pinned keys on one panel: what the panel shows, and both slot maps."""
    buttons: list
    page: Placement
    pinned: Placement

    @property
    def hidden(self) -> list:
        return self.page.hidden + self.pinned.hidden

    def stored(self, shown: int):
        """('pinned' or 'page', stored id) of the key at a panel slot, or None for an empty slot."""
        for kind, placement in (('pinned', self.pinned), ('page', self.page)):
            found = placement.stored(shown)
            if found is not None:
                return kind, found
        return None


def place_page(page: list, grid: Grid, pinned: list, pinned_grid: Grid, panel: Grid, deep: bool = True) -> PagePlacement:
    """The panel's view of a page with the profile's pinned keys on top: pinned keys first, then the page around them."""
    on_top = convert(pinned, pinned_grid, panel, deep=deep)
    below = convert(page, grid, panel, cells_of(on_top.buttons, panel), deep=deep)
    return PagePlacement(sorted(below.buttons + on_top.buttons, key=lambda b: b['id']), below, on_top)


# ---- Grid stamps in profiles.json: "grids": {page: [cols, rows]} and "pinned_grid" on a profile; none is 6 x 3 ----
DEFAULT_STAMP = [DEFAULT.cols, DEFAULT.rows]


def grid_of_page(profile: dict, page: str) -> Grid:
    return page_grid((profile.get('grids') or {}).get(page))


def grid_of_pinned(profile: dict) -> Grid:
    return page_grid(profile.get('pinned_grid'))


def action_targets(actions):
    """Yield each action and the field naming a slot, including delayed steps inside timers."""
    for action in actions:
        kind = action.get('type')
        if kind == 'press':
            yield action, 'id'
        elif kind == 'state':
            yield action, 'button'
        elif kind == 'timer':
            yield from action_targets(action.get('actions', []))


def shared_row(profile: dict) -> dict:
    """Runtime view of legacy 7x4 profiles, matching shareBottomRow in the editor.

    Don't edit the stored file or guess which key wins a conflict. Moving old pinned
    keys into the larger grid also moves their numeric press/state references.
    """
    pages = profile['pages']
    grids = {name: grid_of_page(profile, name) for name in pages}
    pinned_grid = grid_of_pinned(profile)
    if any(grid not in (DEFAULT, PANEL_DEFAULT) for grid in (*grids.values(), pinned_grid)):
        return profile
    candidates = [b for name, keys in pages.items() if grids[name] == PANEL_DEFAULT for b in keys if b['id'] > 21]
    if not candidates:
        return profile
    taken = cells_of(profile.get('pinned', []), pinned_grid)
    slots = [cells_of([b], PANEL_DEFAULT) for b in candidates]
    shared = [b for b, cells in zip(candidates, slots, strict=True)
              if cells.isdisjoint(taken) and all(cells.isdisjoint(other) for other in slots if other is not cells)]
    if not shared:
        return profile
    pins = copy.deepcopy(profile.get('pinned', []))
    if pinned_grid == DEFAULT:
        def move(number):
            return slot_at(*cell(number, DEFAULT), PANEL_DEFAULT) if type(number) is int and 1 <= number <= DEFAULT.keys else number
        for key in pins:
            key['id'] = move(key['id'])
            for holder in [key, *key.get('states', [])]:
                for field in ACTION_LISTS:
                    for action, target in action_targets(holder.get(field, [])):
                        if target in action:
                            action[target] = move(action[target])
    return dict(profile, pinned=pins + shared, pinned_grid=stamp(PANEL_DEFAULT),
                pages={name: [b for b in keys if b not in shared] for name, keys in pages.items()})


def place_profile_page(profile: dict, page: str, panel: Grid, deep: bool = True) -> PagePlacement:
    """A page of a profile and its pinned keys, each from its own grid, as the panel with grid `panel` shows them."""
    return place_page(profile['pages'][page], grid_of_page(profile, page), profile.get('pinned', []),
                      grid_of_pinned(profile), panel, deep)


def uses_other_grids(config: dict) -> bool:
    """Whether any page or pinned list is stamped with a grid other than 6 x 3 (profiles.json then needs version 3)."""
    for profile in (config.get('profiles') or {}).values():
        if not isinstance(profile, dict):
            continue
        stamps = list((profile.get('grids') or {}).values()) + [profile.get('pinned_grid')]
        if any(stamp is not None and stamp != DEFAULT_STAMP for stamp in stamps):
            return True
    return False


def drop_default_stamps(config: dict) -> None:
    """Remove 6 x 3 stamps, which say nothing a missing stamp does not, so a 6 x 3 file stays readable by older Tessera."""
    for profile in (config.get('profiles') or {}).values():
        if not isinstance(profile, dict):
            continue
        grids = profile.get('grids')
        if isinstance(grids, dict):
            for page in [page for page, stamp in grids.items() if stamp == DEFAULT_STAMP]:
                del grids[page]
            if not grids:
                del profile['grids']
        if profile.get('pinned_grid') == DEFAULT_STAMP:
            del profile['pinned_grid']


def key_at(buttons: list, grid: Grid, row: int, col: int):
    """The key of `buttons` (made on `grid`) whose first slot is at (row, col), or None."""
    if not (0 <= row < grid.rows and 0 <= col < grid.cols):
        return None
    slot = slot_at(row, col, grid)
    return next((button for button in buttons if button.get('id') == slot), None)


def rename_page_stamp(profile: dict, old: str, new: str) -> None:
    """A renamed page takes its grid along."""
    grids = profile.get('grids')
    if isinstance(grids, dict) and old in grids:
        profile['grids'] = {(new if page == old else page): value for page, value in grids.items()}


def drop_page_stamp(profile: dict, page: str) -> None:
    """A deleted page takes its grid along."""
    grids = profile.get('grids')
    if isinstance(grids, dict) and page in grids:
        del grids[page]
        if not grids:
            del profile['grids']


def stamp_new_page(profile: dict, page: str, grid: Grid) -> None:
    """A new page is made on `grid` (the panel's, or the last panel's): stamped unless that is 6 x 3."""
    if grid != DEFAULT:
        profile.setdefault('grids', {})[page] = stamp(grid)


LAST_GRID_FILE = 'deck-grid.local.json'


def load_last_grid(path) -> Grid:
    """The grid of the last panel seen, kept beside profiles.json; the panel's own 7 x 4 on a fresh install or an
    unreadable file."""
    try:
        with open(path, encoding='utf-8') as handle:
            return parse_grid(json.load(handle)['grid'])
    except (OSError, ValueError, TypeError, KeyError):
        return PANEL_DEFAULT


def save_last_grid(path, grid: Grid) -> None:
    """Remember the panel grid for the editor, the CLI and new pages while no panel is connected."""
    from config_store import write_atomic  # config_store imports this module
    if load_last_grid(path) != grid:
        with contextlib.suppress(OSError):
            write_atomic(path, json.dumps({'grid': stamp(grid)}).encode('utf-8'))
