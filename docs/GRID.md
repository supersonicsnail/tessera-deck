# Key grids

[Back to the README](../README.md)

Every panel before the 10.1-inch board shows its keys in a grid of 6 columns and 3 rows. A larger panel can show
7 × 4 or 8 × 4 keys instead, and the user can switch between the grids it offers. This page is the spec for how
the panel reports its grid, how keys are numbered, and how a page made on one grid is shown on another. The host,
the editor and the firmware all follow it. The rules are implemented in `host/key_grid.py`, and the worked
examples in `tests/fixtures/grid_cases.json` check every implementation against the same cases.

Panels with a 6 × 3 grid don't change: they keep protocol 4 and every message they exchange stays the same.

## Terms

| Term | Meaning |
|---|---|
| Grid | `cols` × `rows`, written `[cols, rows]` in JSON and `7x4` in text. |
| Slot | A key's number in a grid: from 1, left to right, then top to bottom. `slot = row × cols + col + 1`. |
| Cell | `(row, col)`, both from 0. A cell means the same place on every grid; a slot does not (slot 7 is row 1, column 0 on 6 × 3 but row 0, column 6 on 7 × 4). |
| Stored grid | The grid a page was made on. Its keys' `id`s are slots in that grid. |
| Panel grid | The grid the connected panel shows now. |

## Limits

- 1 to 8 columns, 1 to 4 rows, at most 32 keys. A panel that reports anything else is refused with a message.
- The grids a board offers: every board before the 10.1-inch one offers 6 × 3 only. The 10.1-inch board
  (`tessera-p4-ws10`) offers 6 × 3, 7 × 4 and 8 × 4.
- A wide key covers 1 to 3 slots on one row, on every grid. Keys two rows tall are not part of this spec.
- Firmware keeps room for as many keys as its largest grid has (`DECK_MAX_BUTTONS`: 18, or 32 on a board that
  offers a larger grid).

## Protocol 5

A board that offers a grid other than 6 × 3 reports protocol 5. A host that only speaks protocols 1 to 4 refuses
such a panel with "update the host", instead of sending it 6-wide slot numbers that would put keys in the wrong
places. Boards that offer only 6 × 3 keep reporting protocol 4, so an older host keeps working with them.

### Handshake fields

Protocol 5 adds these fields to the `get_info` answer:

| Field | Meaning |
|---|---|
| `cols`, `rows` | The panel grid. A panel without them is 6 × 3. A panel that sends only one of them, or a grid outside the limits, is refused. |
| `grids` | Every grid the panel can switch to, as `[[6,3],[7,4],[8,4]]`, the current one included. Without it the panel offers only its current grid. |

These capability fields come with the same firmware on every board, whatever its protocol. A host treats a missing
field as the value in brackets:

| Field | Meaning |
|---|---|
| `layoutMax` | The largest layout `AD_CFG` takes, in bytes: 16,384 on the P4 boards, 8,192 on the S3 boards (8,192). |
| `imgSize` | The size of a key image in pixels (72). |
| `railMax` | Buttons on the rail (7). |
| `fadersMax` | Faders on the mixer screen (5). |
| `agentsMax` | Lanes on the agents screen (3). |

The values stay as they are until the 1280 × 800 layout raises them on the 10.1-inch board.

### Switching the grid

| Message | Answer | What it does |
|---|---|---|
| `AD_GRID <cols>x<rows>` | `AD_GRID OK <cols>x<rows>` or `AD_GRID INVALID` | Switches the panel to one of its `grids` and stores the choice on the panel, so it survives a restart. The panel rearranges its saved offline layout by the rules below and redraws it. |

After `AD_GRID OK` the host takes the grid from the answer and pushes the current page for the new grid. A panel on
protocol 4 does not know `AD_GRID`; the host never sends it there.

### Layout

On protocol 5 the layout names the grid its slot numbers belong to:

```json
{"grid":[7,4],"buttons":[{"id":8,"label":"Mute"}]}
```

- `id` runs from 1 to `cols × rows`. A wide key that runs past the end of its row is cut there, as panels always did.
- `live` is `true` on music, a timer or a widget, so the panel keeps such a key at least 2 slots wide when it
  rearranges its saved layout.
- A layout for another grid than the panel's is answered `AD_CFG_END GRID <cols>x<rows>`, with the panel's grid.
  The host takes the grid from the answer and pushes the page again, placed for that grid. This catches a grid
  switched from elsewhere.
- A layout without `grid` is a 6 × 3 layout.
- The panel saves the layout with its `grid`. A saved layout for another grid than the panel's (after `AD_GRID`, or
  a saved file from older firmware, which is 6 × 3) is rearranged by the rules below before the panel shows it.

### Key numbers on the wire

Every key number that crosses USB is a slot in the panel grid: `id` in the layout, `button` in `deck_event`,
`AD_FEEDBACK` and `AD_PRESS`. The host translates between the panel's slots and its stored pages (see
[Numbers in actions](#numbers-in-actions)).

## Pages in profiles.json

A stored page is never rewritten to suit a panel. Each page keeps the grid it was made on, and the host converts it
on the way to the panel. Unplugging a 7 × 4 panel and plugging in a 6 × 3 one changes nothing in the file, and going
back shows every key where it was.

- A profile may carry `"grids": {"<page name>": [cols, rows]}` for its pages and `"pinned_grid": [cols, rows]` for
  its pinned keys. A page or pinned list without an entry is 6 × 3, as is everything in an older file and an
  imported bundle without stamps.
- Renaming, copying or moving a page takes its stamp along; deleting a page deletes its stamp.
- A new page gets the panel grid. Without a panel it gets the grid of the last panel seen, which the host keeps
  on disk; on a fresh install that is 6 × 3.
- Putting a key outside the page's grid in the editor (a key in column 7 of a 6 × 3 page on a 7 × 4 panel) first
  restamps the page to the panel's larger grid. Every key keeps its row and column, so nothing moves; only the
  `id`s are renumbered, together with the numbers in the page's actions. A page is never restamped to a smaller grid.
- `profiles.json` keeps config version 2 while every stamp is 6 × 3, so a 6 × 3 user can still go back to an older
  Tessera. A file with any other stamp is written as version 3, which older Tessera refuses as a newer file.

## Showing a page on another grid

The panel shows the page's keys and the profile's pinned keys, converted from their stored grids to the panel grid:

1. A key keeps its cell, counted from the top left. On a larger grid the new columns and rows start empty; going
   back to the smaller grid gives back exactly the same page.
2. A key whose first cell is outside the panel grid is hidden, never deleted.
3. A wide key that runs past the right edge slides left just far enough to fit, if those slots are free. Otherwise it
   shrinks to the free slots after its first one, but a live key (a widget, music or a timer) stays at least 2 slots
   wide. If neither works, it is hidden. Keys that keep their place are placed before the wide keys that have to move.
4. Pinned keys are placed first, by the same rules. A page key whose first slot a pinned key uses is hidden, as a
   pinned key has always won its slot. A wide page key that runs into a pinned key shrinks or is hidden by rule 3,
   and never slides or shrinks onto one.

The editor shows the panel grid, with a note when keys are hidden ("2 keys are not on this panel"). It never deletes
or moves a hidden key; editing on a smaller panel leaves them as they are. A page made for a larger grid than the
panel's shows its whole grid, with the cells the panel does not have dimmed, so a hidden key can still be seen and
edited. The firmware applies rules 1 to 3 to its saved offline layout, which holds pinned and page keys together.

The editor edits a profile in one grid, the largest of its pages, its pinned keys and the panel, so pinned keys and
every page share one numbering while it edits. On saving, each page and the pinned keys go back to their own grid
whenever their keys and press targets still fit it; only a page with a key outside its grid is saved with a larger
one. The numbers in the editor's Move to slot and in press and state steps are slots of that grid, and Run now sends
the key's slot on the panel.

## Numbers in actions

A `press` action's `id` and a `state` action's `button` are slots in the grid of the list that holds the key with the
action (the page's grid, or the pinned grid for a pinned key). The host reads such a number as a cell and runs the key
stored at that cell: the pinned key that starts there, else the page key that starts there, as a pinned key has
always won its slot. Because a cell means the same place on every grid, an action targets the same key whatever
panel is connected, and a key the panel hides still runs when another key presses it.

Numbers people type are slots in the panel grid, the numbers the editor shows: `deckctl press 8`, the control API's
`button`, and the terminal app. They also take `row:col` from 1, such as `2:7`. Without a panel they count in the
grid of the last panel seen.

## Layout size

The host checks a page against the panel's `layoutMax` before it pushes it. A page that is still too big is
refused with an error in the editor that names the page, as today.

## Where it is implemented

| Part | Code | Checked against `grid_cases.json` |
|---|---|---|
| Host | `host/key_grid.py` | `tests/test_key_grid.py` |
| Editor | a JavaScript twin of `key_grid.py` (for instant drag and drop) | the editor tests |
| Firmware | the grid in `esp/main/deck_model.c`, used by the offline layout | the native tests in `tests/native` |
