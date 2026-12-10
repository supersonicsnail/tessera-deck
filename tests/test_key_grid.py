"""The key grid: slot numbers, the grids a panel may report, and how a page moves to a panel with another grid.

The worked examples live in fixtures/grid_cases.json, which the editor and the firmware are checked against too.
"""
import copy
import json
from pathlib import Path
import random
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'host'))
import key_grid as grid  # noqa: E402

CASES = json.loads((ROOT / 'tests/fixtures/grid_cases.json').read_text(encoding='utf-8'))
GRIDS = [grid.Grid(6, 3), grid.Grid(7, 4), grid.Grid(8, 4)]
ODD_GRIDS = [grid.Grid(1, 1), grid.Grid(1, 4), grid.Grid(2, 2), grid.Grid(3, 1), grid.Grid(5, 4), grid.Grid(8, 1)]


def short(buttons):
    """What the examples compare: the id, and the span when wider than one slot."""
    return [{'id': b['id'], **({'span': b['span']} if b.get('span', 1) > 1 else {})} for b in buttons]


def slot_map(slots):
    return {str(stored): shown for stored, shown in slots.items()}


def random_page(rng, g, fill=0.7):
    """A valid page for grid `g`: keys on free slots, wide keys inside their row, live keys at least 2 wide."""
    taken, page = set(), []
    for slot in range(1, g.keys + 1):
        row, col = grid.cell(slot, g)
        if (row, col) in taken or rng.random() > fill:
            continue
        span = rng.choice([1, 1, 1, 2, 3])
        while span > 1 and not (grid.span_fits(slot, span, g) and all((row, col + i) not in taken for i in range(span))):
            span -= 1
        button = {'id': slot, 'label': f'K{slot}', 'actions': [{'type': 'press', 'id': slot}]}
        if span > 1:
            button['span'] = span
            if rng.random() < 0.5:
                button['live'] = rng.choice(['media', 'timer:tea', 'clock'])
        taken.update((row, col + i) for i in range(span))
        page.append(button)
    rng.shuffle(page)  # stored pages are not always in slot order
    return page


class GridTests(unittest.TestCase):
    def test_the_grids_a_panel_may_have(self):
        for value in CASES['grids']['valid']:
            self.assertEqual(grid.parse_grid(value), tuple(value))
            self.assertEqual(grid.stamp(grid.parse_grid(value)), value)
        for value in CASES['grids']['invalid']:
            with self.assertRaises(ValueError, msg=value):
                grid.parse_grid(value)

    def test_a_grid_written_as_text(self):
        for case in CASES['text']:
            if case.get('error'):
                with self.assertRaises(ValueError, msg=case['text']):
                    grid.parse_grid(case['text'])
            else:
                self.assertEqual(grid.parse_grid(case['text']), tuple(case['grid']), case['text'])
        self.assertEqual(str(grid.Grid(7, 4)), '7x4')
        self.assertEqual(grid.parse_grid(str(grid.Grid(8, 4))), (8, 4))

    def test_a_page_without_a_stamp_is_six_by_three(self):
        self.assertEqual(grid.page_grid(None), grid.DEFAULT)
        self.assertEqual(grid.DEFAULT, (6, 3))
        self.assertEqual(grid.page_grid([7, 4]), (7, 4))
        with self.assertRaises(ValueError):
            grid.page_grid([0, 4])

    def test_the_grid_a_panel_reports(self):
        for case in CASES['info']:
            with self.subTest(case['name']):
                if case.get('error'):
                    with self.assertRaises(ValueError):
                        grid.grids_from_info(case['info'])
                    continue
                self.assertEqual(grid.grid_from_info(case['info']), tuple(case['grid']))
                self.assertEqual(grid.grids_from_info(case['info']), [tuple(g) for g in case['grids']])

    def test_the_largest_grid_fits_the_key_limit(self):
        self.assertEqual(grid.make_grid(grid.MAX_COLS, grid.MAX_ROWS).keys, grid.MAX_KEYS)


class SlotTests(unittest.TestCase):
    def test_slots_and_cells(self):
        for case in CASES['slots']:
            g = grid.parse_grid(case['grid'])
            if case.get('error'):
                with self.assertRaises(ValueError, msg=case):
                    grid.cell(case['slot'], g)
                continue
            self.assertEqual(grid.cell(case['slot'], g), tuple(case['cell']), case)
            self.assertEqual(grid.slot_at(*case['cell'], g), case['slot'], case)

    def test_every_slot_of_every_grid_goes_there_and_back(self):
        for g in GRIDS + ODD_GRIDS:
            cells = [grid.cell(slot, g) for slot in range(1, g.keys + 1)]
            self.assertEqual(cells, [(r, c) for r in range(g.rows) for c in range(g.cols)], g)
            self.assertEqual([grid.slot_at(r, c, g) for r, c in cells], list(range(1, g.keys + 1)))

    def test_a_cell_outside_the_grid_has_no_slot(self):
        for row, col in ((-1, 0), (0, -1), (3, 0), (0, 6)):
            with self.assertRaises(ValueError):
                grid.slot_at(row, col, grid.DEFAULT)

    def test_a_key_someone_typed(self):
        for case in CASES['typed']:
            g = grid.parse_grid(case['grid'])
            if case.get('error'):
                with self.assertRaises(ValueError, msg=case):
                    grid.parse_key(case['text'], g)
            else:
                self.assertEqual(grid.parse_key(case['text'], g), case['slot'], case)

    def test_a_typed_key_may_be_a_number_but_not_true(self):
        self.assertEqual(grid.parse_key(8, grid.Grid(7, 4)), 8)
        with self.assertRaises(ValueError):
            grid.parse_key(True, grid.Grid(7, 4))
        with self.assertRaises(ValueError):
            grid.cell(True, grid.Grid(7, 4))

    def test_a_wide_key_stays_on_its_row(self):
        g = grid.Grid(7, 4)
        self.assertTrue(grid.span_fits(5, 3, g))
        self.assertFalse(grid.span_fits(6, 3, g))
        self.assertTrue(grid.span_fits(26, 3, g))
        self.assertFalse(grid.span_fits(27, 3, g))
        self.assertFalse(grid.span_fits(0, 1, g))
        self.assertFalse(grid.span_fits(29, 1, g))

    def test_the_six_by_three_rule_matches_the_old_formula(self):
        """config_check.py and the editor used `(id - 1) % 6 + span <= 6` and `id + span - 1 <= 18`."""
        for slot in range(1, 19):
            for span in (1, 2, 3):
                old = (slot - 1) % 6 + span <= 6 and slot + span - 1 <= 18
                self.assertEqual(grid.span_fits(slot, span, grid.DEFAULT), old, (slot, span))


class ConvertExampleTests(unittest.TestCase):
    def test_the_worked_examples(self):
        for case in CASES['convert']:
            with self.subTest(case['name']):
                placed = grid.convert(case['page'], grid.parse_grid(case['from']), grid.parse_grid(case['to']))
                self.assertEqual(short(placed.buttons), case['shown'])
                self.assertEqual([{'id': b['id'], 'reason': why} for b, why in placed.hidden], case['hidden'])
                self.assertEqual(slot_map(placed.slots), case['slots'])

    def test_the_worked_examples_with_pinned_keys(self):
        for case in CASES['place']:
            with self.subTest(case['name']):
                pinned = [dict(b, pinned=True) for b in case['pinned']]
                placed = grid.place_page(case['page'], grid.parse_grid(case['page_grid']), pinned,
                                         grid.parse_grid(case['pinned_grid']), grid.parse_grid(case['panel']))
                shown = [dict(s, **({'pinned': True} if b.get('pinned') else {})) for s, b in zip(short(placed.buttons), placed.buttons, strict=True)]
                self.assertEqual(shown, case['shown'])
                self.assertEqual([{'id': b['id'], 'reason': why} for b, why in placed.hidden], case['hidden'])
                self.assertEqual(slot_map(placed.page.slots), case['page_slots'])
                self.assertEqual(slot_map(placed.pinned.slots), case['pinned_slots'])

    def test_the_examples_are_valid_pages(self):
        """Every example page is one the editor could have saved, so the examples test real situations."""
        for case in CASES['convert']:
            self.assert_valid(case['page'], grid.parse_grid(case['from']), case['name'])
        for case in CASES['place']:
            self.assert_valid(case['page'], grid.parse_grid(case['page_grid']), case['name'])
            self.assert_valid(case['pinned'], grid.parse_grid(case['pinned_grid']), case['name'])

    def assert_valid(self, page, g, name):
        cells = []
        for b in page:
            self.assertTrue(grid.span_fits(b['id'], b.get('span', 1), g), name)
            self.assertGreaterEqual(b.get('span', 1), grid.min_span(b), name)
            row, col = grid.cell(b['id'], g)
            cells += [(row, col + i) for i in range(b.get('span', 1))]
        self.assertEqual(len(cells), len(set(cells)), name)


class ConvertRuleTests(unittest.TestCase):
    """The rules hold for any page, not only the examples: thousands of random pages between every pair of grids."""

    def pages(self, g, count=150, seed=0):
        rng = random.Random(f'{g}-{seed}')
        return [random_page(rng, g, fill=rng.choice([0.3, 0.7, 1.0])) for _ in range(count)]

    def assert_on_panel(self, buttons, panel, msg):
        cells = []
        for b in buttons:
            self.assertTrue(grid.span_fits(b['id'], b.get('span', 1), panel), msg)
            self.assertNotEqual(b.get('span'), 1, msg)  # a key one slot wide has no span field
            row, col = grid.cell(b['id'], panel)
            cells += [(row, col + i) for i in range(b.get('span', 1))]
        self.assertEqual(len(cells), len(set(cells)), f'{msg}: keys overlap')
        self.assertEqual([b['id'] for b in buttons], sorted(b['id'] for b in buttons), msg)

    def test_every_key_is_shown_or_hidden_once_and_shown_keys_fit_the_panel(self):
        for source in GRIDS + ODD_GRIDS:
            for target in GRIDS + ODD_GRIDS:
                for page in self.pages(source, 40):
                    msg = f'{source} -> {target}: {short(sorted(page, key=lambda b: b["id"]))}'
                    placed = grid.convert(page, source, target)
                    self.assert_on_panel(placed.buttons, target, msg)
                    self.assertEqual(len(placed.buttons) + len(placed.hidden), len(page), msg)
                    self.assertEqual(sorted(placed.slots), sorted(b['id'] for b in page), msg)
                    self.assertEqual(sorted(s for s in placed.slots.values() if s), [b['id'] for b in placed.buttons], msg)
                    self.assertEqual(sorted(b['id'] for b, _ in placed.hidden),
                                     sorted(k for k, s in placed.slots.items() if s is None), msg)

    def test_a_shown_key_keeps_everything_but_its_place_and_width(self):
        for source in GRIDS:
            for target in GRIDS:
                for page in self.pages(source, 60):
                    by_id = {b['id']: b for b in page}
                    placed = grid.convert(page, source, target)
                    for stored, shown_id in placed.slots.items():
                        if shown_id is None:
                            continue
                        before = by_id[stored]
                        after = next(b for b in placed.buttons if b['id'] == shown_id)
                        rest = lambda b: {k: v for k, v in b.items() if k not in ('id', 'span')}  # noqa: E731
                        self.assertEqual(rest(after), rest(before))
                        self.assertLessEqual(after.get('span', 1), before.get('span', 1))
                        self.assertGreaterEqual(after.get('span', 1), grid.min_span(before))
                        row, col = grid.cell(stored, source)
                        new_row, new_col = grid.cell(shown_id, target)
                        self.assertEqual(new_row, row, 'a key never changes row')
                        self.assertLessEqual(new_col, col, 'a key only ever moves left')

    def test_a_key_that_fits_keeps_its_row_and_column(self):
        for source in GRIDS:
            for target in GRIDS:
                for page in self.pages(source, 60):
                    placed = grid.convert(page, source, target)
                    for b in page:
                        row, col = grid.cell(b['id'], source)
                        if row < target.rows and col + b.get('span', 1) <= target.cols:
                            self.assertEqual(placed.slots[b['id']], grid.slot_at(row, col, target))

    def test_only_keys_outside_the_panel_or_without_room_are_hidden(self):
        for source in GRIDS:
            for target in GRIDS:
                for page in self.pages(source, 60):
                    for b, why in grid.convert(page, source, target).hidden:
                        row, col = grid.cell(b['id'], source)
                        if why == grid.OUTSIDE:
                            self.assertTrue(row >= target.rows or col >= target.cols)
                        else:
                            self.assertEqual(why, grid.NO_ROOM)
                            self.assertTrue(b.get('live'), 'only a live key cannot shrink to fit')

    def test_on_a_panel_at_least_as_large_nothing_is_hidden_and_the_way_back_gives_the_same_page(self):
        for source in GRIDS + ODD_GRIDS:
            for target in GRIDS + ODD_GRIDS:
                if target.cols < source.cols or target.rows < source.rows:
                    continue
                for page in self.pages(source, 40):
                    there = grid.convert(page, source, target)
                    self.assertEqual(there.hidden, [], f'{source} -> {target}')
                    back = grid.convert(there.buttons, target, source)
                    self.assertEqual(back.buttons, sorted(page, key=lambda b: b['id']), f'{source} -> {target} -> {source}')

    def test_the_same_grid_changes_nothing(self):
        for g in GRIDS + ODD_GRIDS:
            for page in self.pages(g, 30):
                placed = grid.convert(page, g, g)
                self.assertEqual(placed.buttons, sorted(page, key=lambda b: b['id']))
                self.assertEqual(placed.slots, {b['id']: b['id'] for b in page})

    def test_the_stored_page_is_never_changed(self):
        for source in GRIDS:
            for target in GRIDS:
                for page in self.pages(source, 30):
                    before = copy.deepcopy(page)
                    placed = grid.convert(page, source, target)
                    for b in placed.buttons:  # changing what the panel got does not reach the stored page
                        b['label'] = 'changed'
                        for action in b.get('actions', []):
                            action['changed'] = True
                    self.assertEqual(page, before)

    def test_the_result_does_not_depend_on_the_order_keys_are_stored_in(self):
        rng = random.Random(7)
        for source in GRIDS:
            for target in GRIDS:
                for page in self.pages(source, 30):
                    shuffled = page[:]
                    rng.shuffle(shuffled)
                    self.assertEqual(grid.convert(page, source, target), grid.convert(shuffled, source, target))

    def test_a_panel_slot_leads_back_to_the_stored_key(self):
        for source in GRIDS:
            for target in GRIDS:
                for page in self.pages(source, 30):
                    placed = grid.convert(page, source, target)
                    for b in placed.buttons:
                        stored = next(k for k, s in placed.slots.items() if s == b['id'])
                        for covered in range(b['id'], b['id'] + b.get('span', 1)):
                            self.assertEqual(placed.stored(covered), stored)
                    used = {s for b in placed.buttons for s in range(b['id'], b['id'] + b.get('span', 1))}
                    for empty in set(range(1, target.keys + 1)) - used:
                        self.assertIsNone(placed.stored(empty))


class PlacePageTests(unittest.TestCase):
    def test_pinned_keys_and_a_page_never_overlap_on_the_panel(self):
        rng = random.Random(3)
        for page_grid in GRIDS:
            for pinned_grid in GRIDS:
                for panel in GRIDS:
                    for _ in range(25):
                        page = random_page(rng, page_grid, 0.8)
                        pinned = random_page(rng, pinned_grid, 0.15)
                        placed = grid.place_page(page, page_grid, pinned, pinned_grid, panel)
                        ConvertRuleTests.assert_on_panel(self, placed.buttons, panel, f'{page_grid}/{pinned_grid} on {panel}')
                        self.assertEqual(len(placed.buttons) + len(placed.hidden), len(page) + len(pinned))
                        self.assertEqual(placed.pinned, grid.convert(pinned, pinned_grid, panel), 'pinned keys go first')
                        for _, why in placed.page.hidden:
                            self.assertIn(why, (grid.OUTSIDE, grid.NO_ROOM, grid.COVERED))

    def test_a_panel_slot_says_whether_it_is_a_pinned_key(self):
        placed = grid.place_page([{'id': 1}, {'id': 2, 'span': 2}], grid.DEFAULT, [{'id': 7, 'span': 3}], grid.DEFAULT, grid.Grid(7, 4))
        self.assertEqual(placed.stored(1), ('page', 1))
        self.assertEqual(placed.stored(3), ('page', 2))
        self.assertEqual(placed.stored(10), ('pinned', 7))
        self.assertIsNone(placed.stored(7))

    def test_a_six_by_three_profile_shows_as_today_on_a_six_by_three_panel(self):
        """The pinned key wins its slot, as `_check_profile` and the panel have always merged them."""
        page = [{'id': 1}, {'id': 6, 'label': 'page'}, {'id': 13, 'span': 3}]
        pinned = [{'id': 6, 'label': 'pinned'}, {'id': 18}]
        placed = grid.place_page(page, grid.DEFAULT, pinned, grid.DEFAULT, grid.DEFAULT)
        merged = {b['id']: b for b in page} | {b['id']: b for b in pinned}
        self.assertEqual(placed.buttons, sorted(merged.values(), key=lambda b: b['id']))


class ShippedPagesTests(unittest.TestCase):
    """Default profiles (laid out for the 7 x 4 panel) and page templates (6 x 3) are reused as they are on every grid
    at least as large as their own (phase 0, decisions 30 and 31)."""

    def shipped_pages(self):
        for name in ('profiles.default.json', 'profiles.default.linux.json'):
            config = json.loads((ROOT / 'host' / name).read_text(encoding='utf-8'))
            for profile_name, profile in config['profiles'].items():
                pinned_grid = grid.grid_of_pinned(profile)
                yield f'{name} {profile_name} pinned', profile.get('pinned', []), pinned_grid, [], pinned_grid
                for page_name, page in profile['pages'].items():
                    yield (f'{name} {profile_name}/{page_name}', page, grid.grid_of_page(profile, page_name),
                           profile.get('pinned', []), pinned_grid)
        catalog = json.loads((ROOT / 'host/action_packs.json').read_text(encoding='utf-8'))
        for template in catalog['page_templates']:
            yield f'template {template["name"]}', template['page'], grid.DEFAULT, [], grid.DEFAULT

    def test_the_shipped_pages_show_whole_and_unmoved_on_every_larger_grid(self):
        pages = list(self.shipped_pages())
        self.assertGreater(len(pages), 10)
        for name, page, own, pinned, pinned_grid in pages:
            for panel in GRIDS:
                if panel.cols < own.cols or panel.rows < own.rows:
                    continue
                placed = grid.place_page(page, own, pinned, pinned_grid, panel)
                today = grid.place_page(page, own, pinned, pinned_grid, own)
                self.assertEqual(placed.hidden, today.hidden, f'{name} on {panel}')
                for b in today.buttons:
                    moved = grid.slot_at(*grid.cell(b['id'], own), panel)
                    self.assertIn(dict(b, id=moved), placed.buttons, f'{name} on {panel}')

    def test_the_default_profiles_are_laid_out_for_the_seven_by_four_panel(self):
        for name in ('profiles.default.json', 'profiles.default.linux.json'):
            config = json.loads((ROOT / 'host' / name).read_text(encoding='utf-8'))
            for profile_name, profile in config['profiles'].items():
                self.assertEqual(grid.grid_of_pinned(profile), grid.PANEL_DEFAULT, f'{name} {profile_name}')
                for page_name in profile['pages']:
                    self.assertEqual(grid.grid_of_page(profile, page_name), grid.PANEL_DEFAULT, f'{name} {profile_name}/{page_name}')
                    self.assertFalse(grid.place_profile_page(profile, page_name, grid.PANEL_DEFAULT).hidden,
                                     f'{name} {profile_name}/{page_name}')

if __name__ == '__main__':
    unittest.main()
