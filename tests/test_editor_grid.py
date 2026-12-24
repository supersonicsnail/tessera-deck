"""The editor's key grid (host/editor/core.js): the same rules as host/key_grid.py, checked against the same worked
examples, and the editor's way of editing a profile in one grid and saving every list back in its own."""
import json
from pathlib import Path
import unittest

from test_editor import run_editor

CASES = json.loads((Path(__file__).resolve().parent / 'fixtures/grid_cases.json').read_text(encoding='utf-8'))


def short(buttons):
    return [{'id': b['id'], **({'span': b['span']} if b.get('span', 1) > 1 else {})} for b in buttons]


class EditorGridRules(unittest.TestCase):
    """The worked examples in tests/fixtures/grid_cases.json, run by the editor's code."""

    @classmethod
    def setUpClass(cls):
        cls.found = run_editor(cls('test_slots'), 'const cases = ' + json.dumps(CASES) + r''';
const attempt = fn => { try { return {value: fn()}; } catch (error) { return {error: true}; } };
return {
  valid: cases.grids.valid.map(g => attempt(() => parseGrid(g))),
  invalid: cases.grids.invalid.map(g => attempt(() => parseGrid(g))),
  text: cases.text.map(c => attempt(() => parseGrid(c.text))),
  slots: cases.slots.map(c => attempt(() => gridCell(c.slot, c.grid))),
  convert: cases.convert.map(c => { const p = gridConvert(c.page, c.from, c.to);
    return {shown: p.buttons, hidden: p.hidden.map(([b, why]) => ({id: b.id, reason: why})), slots: p.slots}; }),
  place: cases.place.map(c => { const p = gridPlacePage(c.page, c.page_grid, c.pinned.map(b => ({...b, pinned: true})), c.pinned_grid, c.panel);
    return {shown: p.buttons, hidden: p.hidden.map(([b, why]) => ({id: b.id, reason: why})), page_slots: p.page.slots, pinned_slots: p.pinned.slots}; }),
};''')

    def test_grids_and_text(self):
        self.assertEqual([r['value'] for r in self.found['valid']], CASES['grids']['valid'])
        # JSON gives JavaScript the same number for 6.0 and 6, so the editor cannot tell [6.0, 3] from [6, 3]
        for grid, result in zip(CASES['grids']['invalid'], self.found['invalid'], strict=True):
            if grid != [6.0, 3] or type(grid[0]) is not float:
                self.assertTrue(result.get('error'), grid)
        for case, result in zip(CASES['text'], self.found['text'], strict=True):
            self.assertEqual(result.get('value'), case.get('grid'), case['text'])
            self.assertEqual(bool(result.get('error')), bool(case.get('error')), case['text'])

    def test_slots(self):
        for case, result in zip(CASES['slots'], self.found['slots'], strict=True):
            self.assertEqual(result.get('value'), case.get('cell'), case)

    def test_convert(self):
        for case, result in zip(CASES['convert'], self.found['convert'], strict=True):
            with self.subTest(case['name']):
                self.assertEqual(short(result['shown']), case['shown'])
                self.assertEqual(result['hidden'], case['hidden'])
                self.assertEqual(result['slots'], case['slots'])

    def test_place(self):
        for case, result in zip(CASES['place'], self.found['place'], strict=True):
            with self.subTest(case['name']):
                shown = [dict(s, **({'pinned': True} if b.get('pinned') else {}))
                         for s, b in zip(short(result['shown']), result['shown'], strict=True)]
                self.assertEqual(shown, case['shown'])
                self.assertEqual(result['hidden'], case['hidden'])
                self.assertEqual(result['page_slots'], case['page_slots'])
                self.assertEqual(result['pinned_slots'], case['pinned_slots'])


def key(number, label, **extra):
    return dict(id=number, label=label, icon='ok', actions=extra.pop('actions', []), **extra)


class EditorGridEditing(unittest.TestCase):
    def run_profile(self, item, panel, body):
        return run_editor(self, f'const item = {json.dumps(item)}; viewGrid = {json.dumps(panel)};\n' + body)

    def test_fixed_row_shares_wide_keys_and_preserves_legacy_conflicts(self):
        item = {'pages': {'main': [key(22, 'wide', span=2), key(25, 'a')], 'other': [key(25, 'b')]},
                'grids': {'main': [7, 4], 'other': [7, 4]}}
        result = self.run_profile(item, [7, 4], """
const editing = editProfile(item, viewGrid);
shareBottomRow(editing);
shareBottomRow(editing);
return storedProfile(editing, viewGrid);""")
        self.assertEqual(result['pinned'], [item['pages']['main'][0]])
        self.assertEqual(result['pinned_grid'], [7, 4])
        self.assertEqual(result['pages']['main'], [key(25, 'a')])
        self.assertEqual(result['pages']['other'], [key(25, 'b')])

    def test_a_6x3_page_on_a_7x4_panel_is_edited_in_7x4_and_saved_unchanged(self):
        item = {'match': [], 'pages': {'main': [key(7, 'row 2', actions=[{'type': 'press', 'id': 18}]), key(18, 'last')]},
                'pinned': [key(6, 'pin')]}
        found = self.run_profile(item, [7, 4], r'''
const editing = editProfile(structuredClone(item), viewGrid);
return {work: editing._grids.work, ids: editing.pages.main.map(b => b.id), press: editing.pages.main[0].actions[0].id,
        pinned: editing.pinned[0].id, back: storedProfile(editing, viewGrid)};''')
        self.assertEqual(found['work'], [7, 4])
        self.assertEqual(found['ids'], [8, 20])  # row 2 column 1, row 3 column 6
        self.assertEqual(found['press'], 20)  # the step follows its key
        self.assertEqual(found['pinned'], 6)
        self.assertEqual(found['back'], item)  # nothing moved: the file stays as it was (and 6 x 3, version 2)

    def test_the_steps_inside_a_timer_follow_their_keys_to_the_other_grid(self):
        def timer(*steps):
            return {'type': 'timer', 'name': 'tea', 'seconds': 60, 'actions': list(steps)}
        press, state = {'type': 'press', 'id': 18}, {'type': 'state', 'button': 7, 'state': 'next'}
        item = {'match': [], 'pages': {'main': [
            key(1, 'a', actions=[timer(press, state)], hold_actions=[timer(timer(press))],
                states=[{'label': 'x', 'actions': [timer(press)]}, {'label': 'y', 'actions': []}])]}}
        found = self.run_profile(item, [7, 4], r'''
const editing = editProfile(structuredClone(item), viewGrid), [b] = editing.pages.main;
const result = {press: b.actions[0].actions[0].id, state: b.actions[0].actions[1].button, nested: b.hold_actions[0].actions[0].actions[0].id,
  inState: b.states[0].actions[0].actions[0].id, back: storedProfile(editing, viewGrid)};
b.actions[0].actions[0].id = 28;  // a key only the larger grid has: the page is saved in that grid
result.grids = storedProfile(editing, viewGrid).grids;
return result;''')
        self.assertEqual((found['press'], found['state'], found['nested'], found['inState']), (20, 8, 20, 20))
        self.assertEqual(found['back'], item)
        self.assertEqual(found['grids'], {'main': [7, 4]})

    def test_old_timer_saved_with_panel_numbering_returns_to_the_same_cell(self):
        timer = {'type': 'timer', 'name': 'tea', 'seconds': 5, 'actions': [{'type': 'press', 'id': 20}]}
        item = {'match': [], 'pages': {'main': [key(1, 'start', actions=[timer])]}}
        saved = self.run_profile(item, [7, 4], 'return storedProfile(editProfile(item, viewGrid), viewGrid);')
        self.assertEqual(saved['pages']['main'][0]['actions'][0]['actions'][0]['id'], 18)

    def test_a_key_in_the_new_column_restamps_the_page_and_only_that_page(self):
        item = {'match': [], 'pages': {'main': [key(1, 'a')], 'other': [key(2, 'b')]}}
        found = self.run_profile(item, [7, 4], r'''
const editing = editProfile(structuredClone(item), viewGrid);
editing.pages.main.push({id: 7, label: 'column 7', icon: 'ok', actions: [{type: 'press', id: 1}]});
return storedProfile(editing, viewGrid);''')
        self.assertEqual(found['grids'], {'main': [7, 4]})
        self.assertEqual([b['id'] for b in found['pages']['main']], [1, 7])
        self.assertEqual(found['pages']['other'], item['pages']['other'])
        self.assertNotIn('pinned_grid', found)

    def test_a_new_page_gets_the_panel_grid(self):
        item = {'match': [], 'pages': {'main': []}}
        found = self.run_profile(item, [7, 4], r'''
const editing = editProfile(structuredClone(item), viewGrid);
editing.pages.fresh = [];
return storedProfile(editing, viewGrid);''')
        self.assertEqual(found['grids'], {'fresh': [7, 4]})

    def test_a_7x4_page_on_a_6x3_panel_keeps_its_hidden_keys(self):
        item = {'match': [], 'pages': {'main': [key(7, 'column 7'), key(8, 'row 2'), key(22, 'row 4')]},
                'grids': {'main': [7, 4]}}
        found = self.run_profile(item, [6, 3], r'''
config = {profiles: {p: editProfile(structuredClone(item), viewGrid)}}; profile = 'p'; page = 'main';
return {off: visibleButtons().filter(b => offPanel(b)).map(b => b.id), back: storedProfile(config.profiles.p, viewGrid)};''')
        self.assertEqual(found['off'], [7, 22])
        self.assertEqual(found['back'], item)

    def test_a_renamed_page_keeps_its_grid(self):
        item = {'match': [], 'pages': {'main': [key(1, 'a')], 'big': [key(28, 'z')]}, 'grids': {'big': [7, 4]}}
        found = self.run_profile(item, [6, 3], r'''
config = {profiles: {p: editProfile(structuredClone(item), viewGrid)}}; profile = 'p'; page = 'big';
changePage('huge');
return storedProfile(config.profiles.p, viewGrid);''')
        self.assertEqual(found['grids'], {'huge': [7, 4]})
        self.assertEqual(found['pages']['huge'], item['pages']['big'])

    def test_the_panel_grid_changing_keeps_the_page(self):
        item = {'match': [], 'pages': {'main': [key(7, 'row 2')]}}
        found = self.run_profile(item, [6, 3], r'''
config = {profiles: {p: editProfile(structuredClone(item), viewGrid)}}; profile = 'p'; page = 'main';
const before = buttons().map(b => b.id);
setViewGrid([8, 4]);
return {before, after: buttons().map(b => b.id), work: workGrid(), back: storedProfile(config.profiles.p, viewGrid)};''')
        self.assertEqual(found['before'], [7])
        self.assertEqual(found['after'], [9])
        self.assertEqual(found['work'], [8, 4])
        self.assertEqual(found['back'], item)

    def test_steps_count_up_to_the_grid(self):
        found = run_editor(self, r'''
config = {profiles: {p: editProfile({match: [], pages: {main: []}}, [7, 4])}}; profile = 'p'; page = 'main';
return [valueProblem({type: 'press', id: 28}, ['main']), valueProblem({type: 'press', id: 29}, ['main'])];''')
        self.assertEqual(found, ['', 'use a key number from 1 to 28'])


if __name__ == '__main__':
    unittest.main()
